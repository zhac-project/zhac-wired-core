// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Update check for Zigbee devices from the makers' public lists (R10, ota_feed.h). The rules and the list readers are
// pure (ota_feed_core.h); this is the table of what each device runs, the one worker task, and the HTTPS client.
//
// One job at a time, on one task, one TLS session at a time (the S31's internal RAM has room for one): a job holds the
// hub's idle update slot (ota_update_slot_claim, shared with the hub's own update and a backup restore) from the
// request to its end. Everything fetched is untrusted: an index is read up to 64 KiB, an image up to 1 MiB, both
// into PSRAM, never followed to another host (a redirect is a failure), and nothing reaches a device before the image
// passed every check (check_image: the OTA header says what the list said, and the list's SHA-256 when it gave one).
// Logs carry short ids only (feed id, device IEEE, our own codes), never text a server sent.
#include "ota_feed.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sys/socket.h>

#include "backup_crypto.h"
#include "device_ota.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_zigbee_backend.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "ota_update.h"
#include "psram_json.h"
#include "zap_clock.h"
#include "zap_common.h"
#include "zap_tls.h"
#include "zhc_adapter.h"
#include "zigbee_pool.h"

using namespace otafeed;

namespace {

const char* TAG = "ota_feed";

constexpr size_t kTableCap = ZAP_MAX_DEVICES;               // one entry per device (PSRAM, ~60 KB)
constexpr int64_t kIndexBudgetUs = 30LL * 1000 * 1000;      // the whole index download
constexpr int64_t kImageBudgetUs = 180LL * 1000 * 1000;     // the whole image download
constexpr uint32_t kIndexReuseS = 3600;                     // a manual check reuses a list fetched this recently
constexpr int64_t kLedvanceGapUs = 3LL * 1000 * 1000;       // between two LEDVANCE queries (30 a minute is the limit)
constexpr int kIdentWaitMs = 6000;                          // for the device's answer to an Image Notify
constexpr size_t kReadChunk = 4096;
constexpr char kNvsNs[] = "sys_cfg";
constexpr char kNvsExtra[] = "ota_extra";

// s_mu guards the table and the pending job. It is a leaf lock: never held across I/O, a call into the stack or into
// device_ota (the stack task calls ota_info_on_query from inside its callback).
SemaphoreHandle_t s_mu;
Info* s_tab;   // PSRAM (heap_caps_calloc at init: no PSRAM .bss)
struct Pending { bool on; Job job; uint64_t ieee; } s_pending;
TaskHandle_t s_task;
std::atomic<bool> s_extra{false};

// The last index fetched, kept for s_reuse seconds so a second device of the same maker does not fetch it again.
// Only the worker touches it.
struct Cache { uint8_t* body; size_t n; const Feed* feed; uint32_t at_s; } s_cache;
int64_t s_ledvance_end_us;   // when the last LEDVANCE query ended (worker only)

struct Lock {
    Lock() { xSemaphoreTake(s_mu, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(s_mu); }
};

uint32_t uptime_s() { return (uint32_t)(esp_timer_get_time() / 1000000); }

// ── HTTPS ─────────────────────────────────────────────────────────────────

enum class Net : uint8_t { Ok, Failed, TooLarge, NoMem };
struct Body { uint8_t* p = nullptr; size_t n = 0; };

// The time budget of one request. IDF's HTTP client ends a wait after timeout_ms, but every byte that arrives starts it
// again, and one read call loops until all it asked for came: a peer that sends a byte every few seconds would hold
// the call, this worker, the hub's update slot, a TLS session and the PSRAM buffer for hours. So a one-shot esp_timer,
// armed before the request and due at the budget, shuts the request's socket down, and the blocked call returns with an
// error. (Connecting and the TLS handshake are already bounded: esp_tls_conn_new_sync checks the elapsed time.)
//
// Why the callback cannot touch a dead client or socket:
//  - It never sees the client handle, only this static state (the timer is made once and never deleted).
//  - The socket number is published by the worker itself, from the client's ON_CONNECTED event, and withdrawn by
//    wd_disarm() before esp_http_client_cleanup() closes it, both under `mu`; the callback shuts down under `mu` too.
//    wd_disarm() thus waits out a callback in flight, and after it no callback can reach the number, so it is never
//    shut down closed or reused. When the client closes the socket itself (a failing call, or a redirect's next hop) it
//    sends HTTP_EVENT_DISCONNECTED first, and the number is withdrawn then, under `mu`, before the transport closes.
//  - A callback that fired for an earlier request but ran late finds `now < deadline_us` of the new one and does nothing.
//  - Only the worker runs requests, one at a time: one set of state is enough.
struct Watchdog {
    SemaphoreHandle_t mu = nullptr;
    esp_timer_handle_t timer = nullptr;
    int fd = -1;               // the request's socket once connected, else -1
    bool armed = false;
    bool fired = false;        // the deadline passed while armed
    int64_t deadline_us = 0;
} s_wd;

void wd_fire(void*) {
    xSemaphoreTake(s_wd.mu, portMAX_DELAY);
    if (s_wd.armed && esp_timer_get_time() >= s_wd.deadline_us) {
        s_wd.fired = true;
        if (s_wd.fd >= 0) shutdown(s_wd.fd, SHUT_RDWR);
    }
    xSemaphoreGive(s_wd.mu);
}

bool wd_init() {
    s_wd.mu = xSemaphoreCreateMutex();
    esp_timer_create_args_t a{};
    a.callback = wd_fire;
    a.name = "ota_feed_budget";
    return s_wd.mu && esp_timer_create(&a, &s_wd.timer) == ESP_OK;
}

bool wd_arm(int64_t budget_us) {
    xSemaphoreTake(s_wd.mu, portMAX_DELAY);
    s_wd.armed = true;
    s_wd.fired = false;
    s_wd.fd = -1;
    s_wd.deadline_us = esp_timer_get_time() + budget_us;
    xSemaphoreGive(s_wd.mu);
    return esp_timer_start_once(s_wd.timer, (uint64_t)budget_us) == ESP_OK;
}

// True when the budget ended the request. Safe to call again.
bool wd_disarm() {
    xSemaphoreTake(s_wd.mu, portMAX_DELAY);
    s_wd.armed = false;
    s_wd.fd = -1;
    const bool fired = s_wd.fired;
    xSemaphoreGive(s_wd.mu);
    esp_timer_stop(s_wd.timer);   // already fired or stopped: an error we do not need
    return fired;
}

// The worker thread, inside esp_http_client_open(): the connection is up (a budget that ended on the way shuts it now);
// and the client is about to close it (it sends DISCONNECTED before the transport closes, so the number is gone by then).
esp_err_t on_http_event(esp_http_client_event_t* e) {
    if (e->event_id == HTTP_EVENT_ON_CONNECTED) {
        const int fd = esp_http_client_get_socket(e->client);
        xSemaphoreTake(s_wd.mu, portMAX_DELAY);
        if (s_wd.armed) {
            s_wd.fd = fd;
            if (s_wd.fired && fd >= 0) shutdown(fd, SHUT_RDWR);
        }
        xSemaphoreGive(s_wd.mu);
    } else if (e->event_id == HTTP_EVENT_DISCONNECTED) {
        xSemaphoreTake(s_wd.mu, portMAX_DELAY);
        s_wd.fd = -1;
        xSemaphoreGive(s_wd.mu);
    }
    return ESP_OK;
}

// The body of `url` (status 200) into a new PSRAM buffer the caller frees, at most `max` bytes, ending at `budget_us`
// whatever the peer does (the timer above). Checked before the buffer is made: the Content-Length against `max`
// (body_begin). A body of unknown length is read to max + 1 to see it goes past, then the buffer is cut to what came.
// With `digest` the SHA-256 of what was read. No redirect is followed; http:// only when plain_ok.
Net http_get(const char* url, bool plain_ok, size_t max, int64_t budget_us, uint8_t* digest, Body* out) {
    if (strncmp(url, "https://", 8) != 0 && !(plain_ok && strncmp(url, "http://", 7) == 0)) return Net::Failed;
    esp_http_client_config_t cfg{};
    cfg.url = url;
    cfg.user_agent = "ZHAC-hub";
    if (url[4] == 's') cfg.crt_bundle_attach = zap_tls_attach;   // https: verify the server (zap_tls.h)
    cfg.disable_auto_redirect = true;
    cfg.timeout_ms = 10000;
    cfg.buffer_size = 1024;
    cfg.event_handler = on_http_event;
    esp_http_client_handle_t cl = esp_http_client_init(&cfg);
    if (!cl) return Net::NoMem;
    Net r = Net::Failed;
    uint8_t* buf = nullptr;
    backup::Sha256 sha;
    const int64_t t0 = esp_timer_get_time();
    if (wd_arm(budget_us)) {
        do {
            if (esp_http_client_open(cl, 0) != ESP_OK) break;
            const int64_t clen = esp_http_client_fetch_headers(cl);
            const int status = esp_http_client_get_status_code(cl);
            if (clen < 0 || status != 200) {
                ESP_LOGW(TAG, "HTTP status %d", status);
                break;
            }
            BodyCount bc;
            const Begin bg = body_begin(&bc, max, clen);
            if (bg != Begin::Ok) {
                r = bg == Begin::TooLarge ? Net::TooLarge : Net::Failed;
                break;
            }
            if (digest && !(backup::crypto_init() && sha.begin())) {
                r = Net::NoMem;
                break;
            }
            buf = static_cast<uint8_t*>(heap_caps_malloc(bc.room, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!buf) {
                r = Net::NoMem;
                break;
            }
            bool ok = false;
            for (;;) {
                size_t ask = 0;
                const Step st = body_step(bc, kReadChunk, &ask);
                if (st == Step::Whole) {
                    ok = true;
                    break;
                }
                if (st == Step::TooLarge) {
                    r = Net::TooLarge;
                    break;
                }
                if (esp_timer_get_time() - t0 > budget_us) break;
                const int n = esp_http_client_read(cl, reinterpret_cast<char*>(buf) + bc.got, (int)ask);
                if (n == -ESP_ERR_HTTP_EAGAIN) continue;   // the budget ends a stalled one
                if (n < 0 || (size_t)n > ask) break;
                if (n == 0) {   // no more: right only for a body of unknown length that ended
                    ok = body_ended_ok(bc, esp_http_client_is_complete_data_received(cl));
                    break;
                }
                if (digest && !sha.update(buf + bc.got, (size_t)n)) break;
                body_add(&bc, (size_t)n);
            }
            if (wd_disarm()) ok = false;   // the budget ended it; the socket is out of the timer's reach from here on
            if (!ok) break;
            if (digest && !sha.finish(digest)) break;
            if (body_shrinks(bc)) {   // a failed shrink keeps the buffer as it was
                if (void* cut = heap_caps_realloc(buf, bc.got, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))
                    buf = static_cast<uint8_t*>(cut);
            }
            out->p = buf;
            out->n = bc.got;
            buf = nullptr;
            r = Net::Ok;
        } while (false);
    }
    if (wd_disarm()) ESP_LOGW(TAG, "the request ran out of its %d s budget", (int)(budget_us / 1000000));
    if (buf) heap_caps_free(buf);
    esp_http_client_cleanup(cl);
    return r;
}

// ── The table ─────────────────────────────────────────────────────────────

bool snapshot(uint64_t ieee, Info* out) {
    Lock l;
    const Info* e = info_find(s_tab, kTableCap, ieee);
    if (e) *out = *e;
    return e != nullptr;
}

// ── Check ─────────────────────────────────────────────────────────────────

// The device's identity, fresh: the table's, or the answer to an Image Notify (a sleepy device answers when it wakes,
// which can be after the wait: then the check fails with no_identity and the page says to try again).
bool fresh_identity(uint64_t ieee, uint16_t* manuf, uint16_t* type, uint32_t* cur) {
    for (int waited = -1; waited < kIdentWaitMs; waited += 200) {
        {
            Lock l;
            const Info* e = info_find(s_tab, kTableCap, ieee);
            if (e && ident_fresh(*e, uptime_s())) {
                *manuf = e->manuf;
                *type = e->type;
                *cur = e->cur_ver;
                return true;
            }
        }
        if (waited < 0) {   // the first look: nothing fresh, so ask
            ZapDevice dev{};
            if (!zigbee_pool_snapshot(ieee, &dev) || zap_dev_is_removed(&dev) || !dev.nwk_addr ||
                !esp_zb_ota_notify(dev.nwk_addr))
                return false;
        } else {
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
    return false;
}

// Parses `body` for the wanted pair: nullptr, or the reason code.
const char* parse_for(const Feed& f, const uint8_t* body, size_t n, const Want& w, Cand* found, size_t* skipped) {
    JsonDocument doc(psram_json());
    switch (parse_index(f, reinterpret_cast<const char*>(body), n, &w, 1, found, 1, skipped, &doc)) {
    case Parse::Ok: return nullptr;
    case Parse::TooLarge: return "index_too_large";
    default: return "index_bad";
    }
}

const char* net_reason(Net n) { return n == Net::TooLarge ? "index_too_large" : n == Net::NoMem ? "no_memory" : "unreachable"; }

// The list for `f` (or LEDVANCE's answer for this model) read for `w`: nullptr and `found` (!has() when there is no
// update), or the reason code.
const char* look_up(const Feed& f, const Want& w, Cand* found) {
    size_t skipped = 0;
    Body b;
    if (f.per_device) {
        char url[160];
        if (!ledvance_query_url(w.manuf, w.type, w.cur, url, sizeof url)) return "index_bad";
        while (s_ledvance_end_us && esp_timer_get_time() - s_ledvance_end_us < kLedvanceGapUs)
            vTaskDelay(pdMS_TO_TICKS(250));
        const Net n = http_get(url, false, kIndexMax, kIndexBudgetUs, nullptr, &b);
        s_ledvance_end_us = esp_timer_get_time();
        if (n != Net::Ok) return net_reason(n);
        const char* why = parse_for(f, b.p, b.n, w, found, &skipped);
        heap_caps_free(b.p);
        return why;
    }
    if (s_cache.body && s_cache.feed == &f && uptime_s() - s_cache.at_s < kIndexReuseS) {
        const char* why = parse_for(f, s_cache.body, s_cache.n, w, found, &skipped);
        if (skipped) ESP_LOGW(TAG, "%s: %u entries skipped", f.id, (unsigned)skipped);
        return why;
    }
    const Net n = http_get(f.index_url, f.plain_index, kIndexMax, kIndexBudgetUs, nullptr, &b);
    if (n != Net::Ok) return net_reason(n);
    const char* why = parse_for(f, b.p, b.n, w, found, &skipped);
    if (skipped) ESP_LOGW(TAG, "%s: %u entries skipped", f.id, (unsigned)skipped);
    if (why) {
        heap_caps_free(b.p);
        return why;
    }
    if (s_cache.body) heap_caps_free(s_cache.body);
    s_cache = {b.p, b.n, &f, uptime_s()};
    return nullptr;
}

void run_check(uint64_t ieee) {
    uint16_t manuf = 0, type = 0;
    uint32_t cur = 0;
    Cand found;
    const char* why = nullptr;
    if (!fresh_identity(ieee, &manuf, &type, &cur)) {
        why = "no_identity";
    } else if (const Feed* f = feed_for(manuf); !f || !feed_enabled(*f, s_extra.load())) {
        why = "no_source";
    } else {
        why = look_up(*f, Want{manuf, type, cur}, &found);
        ESP_LOGI(TAG, "0x%016llX %s: %s", (unsigned long long)ieee, f->id,
                 why ? why : has(found) ? "update found" : "up to date");
    }
    Lock l;
    Info* e = info_find(s_tab, kTableCap, ieee);
    if (!e) return;
    e->check = why ? Check::Failed : Check::Ok;
    e->reason = why ? why : "";
    e->checked_s = uptime_s();
    if (!why) {   // the device may have asked again meanwhile: the find counts only if it still is an update for it
        e->has_avail = has(found) && found.manuf == e->manuf && found.type == e->type && newer(found, e->cur_ver);
        if (e->has_avail) e->avail = found;
    }
}

// ── Start ─────────────────────────────────────────────────────────────────

// The transfer an automatic start began (worker only); `job`: its start is queued and has not run yet.
struct Auto { bool on; uint64_t ieee; uint32_t version; bool job; } s_auto;

// The hub's local minute of the day; false while the clock is not set.
bool local_minute(uint16_t* now_min) {
    const time_t wall = time(nullptr);
    struct tm lt{};
    if (!zap_clock_is_set(wall) || !localtime_r(&wall, &lt)) return false;   // the hub's time zone
    *now_min = (uint16_t)(lt.tm_hour * 60 + lt.tm_min);
    return true;
}

// An automatic start's window, looked at again once the image is in (otapol::start_window_closed).
bool window_closed_now(uint64_t ieee) {
    otapol::Policy pol;
    {
        Lock l;
        if (const Info* e = info_find(s_tab, kTableCap, ieee)) pol = e->pol;
    }
    uint16_t now_min = 0;
    const bool clock_set = local_minute(&now_min);
    return otapol::start_window_closed(pol, clock_set, now_min);
}

// Downloads the image `c` named for the device and hands it to the engine (device_ota_start_image). nullptr: the
// update began (the device was told). Else the reason code. The engine's reservation is held by the caller.
const char* download_and_begin(uint64_t ieee, const Cand& c, bool automatic) {
    Body b;
    uint8_t digest[32] = {};
    const Net n = http_get(c.url, false, kFeedImageMax, kImageBudgetUs, c.has_sha ? digest : nullptr, &b);
    if (n != Net::Ok) return n == Net::TooLarge ? "image_too_large" : n == Net::NoMem ? "no_memory" : "download_failed";
    devota::Header hd;
    if (devota::parse(b.p, b.n, &hd) != devota::FileErr::None) {
        heap_caps_free(b.p);
        return "not_an_ota_file";
    }
    switch (check_image(c, hd, digest)) {
    case Img::Mismatch:
        heap_caps_free(b.p);
        return "mismatch";
    case Img::BadSum:
        heap_caps_free(b.p);
        return "bad_sum";
    case Img::Ok:
        break;
    }
    if (automatic && window_closed_now(ieee)) {   // the download took minutes: the window may have closed meanwhile
        heap_caps_free(b.p);
        return "window_closed";
    }
    return device_ota_start_image(ieee, b.p, b.n, &c);   // takes the image, whatever it answers
}

// One transfer at a time (the engine's single session): the download takes it before the first byte, so an upload, a
// second start or the scheduler cannot begin meanwhile, and a failed download frees it with the reason.
const char* start_update(uint64_t ieee, bool automatic) {
    Cand c;
    {
        Lock l;
        const Info* e = info_find(s_tab, kTableCap, ieee);
        if (!e || !e->has_avail || !newer(e->avail, e->cur_ver)) return "no_update";
        c = e->avail;
    }
    if (const char* busy = device_ota_reserve(ieee, c)) return busy;   // too_many: nothing was downloaded
    const char* why = download_and_begin(ieee, c, automatic);
    if (why) device_ota_release(ieee, why);   // no-op when the update began, or the user cancelled meanwhile
    return why;
}

void run_start(uint64_t ieee) {
    const bool automatic = s_auto.on && s_auto.job && s_auto.ieee == ieee;   // else the user's
    s_auto.job = false;
    const char* why = start_update(ieee, automatic);
    ESP_LOGI(TAG, "0x%016llX start: %s", (unsigned long long)ieee, why ? why : "began");
    Lock l;
    if (Info* e = info_find(s_tab, kTableCap, ieee)) e->start_reason = why ? why : "";
}

// ── The scheduler ─────────────────────────────────────────────────────────

// Once a minute, on the worker between jobs, for the devices with an automatic policy (otapol::auto_due): the first one
// that is due gets a job through ota_feed_request (the same checks as a user's request), and the worker runs it next.
// One transfer at a time, so one device at a time: while an automatic transfer runs, only checks are due for others.
// The window gates starts (and every contact with a list); a transfer that is sending runs to its end.

// What a pass needs of one entry, copied under the lock.
struct Row {
    uint64_t ieee;
    otapol::Policy pol;
    uint32_t version;
    bool have_identity, fresh_check, avail_newer, backoff_ok;
};

bool row_at(size_t i, uint32_t now_s, Row* r) {
    Lock l;
    const Info& e = s_tab[i];
    if (!e.ieee || !e.has_policy || e.has_job) return false;
    r->ieee = e.ieee;
    r->pol = e.pol;
    r->version = e.avail.version;
    r->have_identity = ident_fresh(e, now_s);
    r->fresh_check = e.checked_s != 0 && now_s - e.checked_s < otapol::kCheckMaxAge;
    r->avail_newer = e.has_avail && newer(e.avail, e.cur_ver);
    r->backoff_ok = !r->avail_newer || otapol::tries_ok(e.tries, now_s, e.avail.version);
    return true;
}

bool device_online(uint64_t ieee) {
    ZapDevice dev{};
    return zigbee_pool_snapshot(ieee, &dev) && !zap_dev_is_removed(&dev) && !zhac_adapter_device_offline(ieee);
}

// No list for this device (or its list is off): not asked again before the next look is due.
void mark_no_source(uint64_t ieee, uint32_t now_s) {
    Lock l;
    if (Info* e = info_find(s_tab, kTableCap, ieee)) {
        e->check = Check::Failed;
        e->reason = "no_source";
        e->checked_s = now_s;
        e->has_avail = false;
    }
}

// The transfer an automatic start began: ends it when its window closed or the device never asked, and once it is over
// counts it (a try that failed, or done). A refusal because the engine or the hub was busy is no failure of the device.
void watch_auto(bool clock_set, uint16_t now_min, uint32_t now_s) {
    if (!s_auto.on) return;
    const devota::Session ses = device_ota_session();
    otapol::Policy pol;
    const char* start_reason = "";
    {
        Lock l;
        if (const Info* e = info_find(s_tab, kTableCap, s_auto.ieee)) {
            pol = e->pol;
            start_reason = e->start_reason;
        }
    }
    const bool mine = ses.ieee == s_auto.ieee;
    if (mine && devota::active(ses)) {
        const otapol::End end = otapol::end_waiting(ses.state, pol, clock_set, now_min, now_s - ses.since);
        if (end != otapol::End::No) device_ota_end_waiting(s_auto.ieee, end == otapol::End::WindowClosed ? "window_closed" : "not_asked");
        return;
    }
    s_auto.on = false;
    // Done needs nothing: the device reported its version, so nothing is offered for it (ota_info_on_done).
    const bool done = mine && ses.state == devota::State::Done;
    const bool failed = !done && (start_reason[0] ? otapol::counts_as_failure(start_reason) : mine);   // else unknown
    if (!failed) return;
    Lock l;
    if (Info* e = info_find(s_tab, kTableCap, s_auto.ieee)) otapol::tries_fail(e->tries, now_s, s_auto.version);
}

void policy_pass() {
    uint16_t now_min = 0;
    const bool clock_set = local_minute(&now_min);
    const uint32_t now_s = uptime_s();
    watch_auto(clock_set, now_min, now_s);
    if (!clock_set) return;   // no start, and no list is contacted, without the hub's own time
    const bool cap_free = !device_ota_busy();
    for (size_t i = 0; i < kTableCap; i++) {
        Row r;
        if (!row_at(i, now_s, &r)) continue;
        otapol::AutoCtx c;
        c.p = r.pol;
        c.now_min = now_min;
        c.clock_set = true;
        c.online = device_online(r.ieee);
        c.have_identity = r.have_identity;
        c.avail_newer = r.avail_newer;
        c.fresh_check = r.fresh_check;
        c.cap_free = cap_free;
        c.backoff_ok = r.backoff_ok;
        const otapol::Due due = otapol::auto_due(c);
        if (due == otapol::Due::No) continue;
        const Job job = due == otapol::Due::Check ? Job::Check : Job::Start;
        const char* why = ota_feed_request(job, r.ieee);
        if (!why) {
            if (job == Job::Start) s_auto = {true, r.ieee, r.version, true};
            ESP_LOGI(TAG, "0x%016llX auto %s", (unsigned long long)r.ieee, job == Job::Start ? "start" : "check");
            return;   // one job per pass
        }
        if (strcmp(why, "no_source") == 0 || strcmp(why, "no_update") == 0) {
            mark_no_source(r.ieee, now_s);   // about this device only: go on with the next
            continue;
        }
        return;   // busy, too_many, hub_busy, radio_down: the next pass tries again
    }
}

// ── The worker ────────────────────────────────────────────────────────────

void worker(void*) {
    bool logged[2] = {false, false};   // per job type: the deepest paths differ
    for (;;) {
        // Woken by a request. The 60 s timeout is the scheduler's tick (a pass may queue a job for itself: it is next).
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(60 * 1000)) == 0) {
            policy_pass();
            continue;
        }
        Pending p;
        {
            Lock l;
            p = s_pending;
        }
        if (!p.on) continue;
        if (p.job == Job::Check) run_check(p.ieee);
        else run_start(p.ieee);
        // The hub's slot first, then the job: a request in between is told busy, not that the hub is updating itself.
        ota_update_slot_release();
        {
            Lock l;
            if (Info* e = info_find(s_tab, kTableCap, p.ieee)) e->has_job = false;
            s_pending.on = false;
        }
        bool& seen = logged[p.job == Job::Check ? 0 : 1];
        if (!seen) {   // for the hardware check, once per job type (house pattern: ota_update.cpp)
            seen = true;
            ESP_LOGI(TAG, "%s job: %u B of stack never used", p.job == Job::Check ? "check" : "start",
                     (unsigned)uxTaskGetStackHighWaterMark(nullptr));
        }
    }
}

}  // namespace

// ── The API ───────────────────────────────────────────────────────────────

void ota_feed_init() {
    if (s_tab) return;
    SemaphoreHandle_t mu = xSemaphoreCreateMutex();
    Info* tab = static_cast<Info*>(heap_caps_calloc(kTableCap, sizeof(Info), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!mu || !tab) {
        if (mu) vSemaphoreDelete(mu);
        heap_caps_free(tab);
        ESP_LOGE(TAG, "no memory: update check off");
        return;
    }
    s_mu = mu;
    s_tab = tab;   // last: the stack task's callback looks at it
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 0;
        if (nvs_get_u8(h, kNvsExtra, &v) == ESP_OK) s_extra = v != 0;
        nvs_close(h);
    }
    if (!wd_init()) {
        ESP_LOGE(TAG, "no timer: update check off");
        return;
    }
    if (xTaskCreate(worker, "TaskOtaFeed", 8192, nullptr, 2, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the task: update check off");
        s_task = nullptr;
    }
}

bool ota_policy_apply(uint64_t ieee, const otapol::Policy& p) {
    if (!s_tab) return !p.automatic;   // not up: manual is the default and needs no entry
    Lock l;
    return info_set_policy(s_tab, kTableCap, ieee, p);
}

bool ota_info_get(uint64_t ieee, OtaInfo* out) {
    if (!s_tab || !out) return false;
    return snapshot(ieee, out);
}

void ota_info_on_query(uint64_t ieee, const devota::Query& q) {
    if (!s_tab) return;
    Lock l;
    info_on_query(s_tab, kTableCap, ieee, q, uptime_s());
}

void ota_info_on_done(uint64_t ieee, const devota::Header& h) {
    if (!s_tab) return;
    Lock l;
    info_on_done(s_tab, kTableCap, ieee, h.manuf, h.image_type, h.file_version);
}

const char* ota_feed_request(Job job, uint64_t ieee) {
    if (!s_task) return "no_source";
    ZapDevice dev{};
    if (!ieee || !zigbee_pool_snapshot(ieee, &dev) || zap_dev_is_removed(&dev)) return "no_source";
    if (!zap_clock_is_set(time(nullptr))) return "clock_not_set";   // TLS dates cannot be judged without a clock
    if (!esp_zigbee_backend_network_up()) return "radio_down";
    if (job == Job::Start && device_ota_busy()) return "too_many";   // a transfer runs, or one is downloading
    Lock l;
    const Info* known = info_find(s_tab, kTableCap, ieee);
    const Feed* f = feed_for(known && known->ident ? known->manuf : dev.manufacturer_code);
    if (!f || !feed_enabled(*f, s_extra.load())) return "no_source";
    if (job == Job::Start && !(known && known->has_avail && newer(known->avail, known->cur_ver))) return "no_update";
    if (s_pending.on) return job == Job::Start && s_pending.job == Job::Start ? "too_many" : "busy";
    Info* e = info_add(s_tab, kTableCap, ieee);
    if (!e) return "busy";   // every entry is held by a policy or a job
    if (!ota_update_slot_claim()) return "hub_busy";
    s_pending = {true, job, ieee};
    e->has_job = true;
    e->job_start = job == Job::Start;
    if (job == Job::Check) {
        e->check = Check::Checking;
        e->reason = "";
    } else {
        e->start_reason = "";
    }
    xTaskNotifyGive(s_task);
    return nullptr;
}

bool ota_feed_extra_sources() { return s_extra.load(); }

bool ota_feed_set_extra_sources(bool on) {
    nvs_handle_t h;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = nvs_set_u8(h, kNvsExtra, on ? 1 : 0);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) return false;
    s_extra = on;
    return true;
}
