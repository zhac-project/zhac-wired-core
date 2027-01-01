// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Network import and export (R2) on the web server. The pure parts are in zb_import_core.h (parse, preview, records,
// the apply's order, the export); the boot side is esp_zigbee_backend.cpp's network_import_if_marked().
//
//   POST /api/network/import/preview    import JSON v1 -> the preview (never the key)
//   POST /api/network/import/apply      {"confirm":"IMPORT","import":<import JSON v1>} -> 202 {"ok":true,"devices":N},
//                                       then the hub restarts and forms the imported network
//   GET  /api/network/backup?confirm=1  this hub's network as a zigpy open coordinator backup: THE KEY IN CLEAR
//
// Refusals: 400 {"error":"<err_text>"} (a rotated key: "key_seq_unsupported"); 503 {"error":"no_memory"} when PSRAM
// runs out (the body, the devices, the parsed document); 409 {"error":"take a full backup first"}
// unless a full backup went out in the last 30 minutes or the hub has no Zigbee devices (plan ruling 3); 409
// {"error":"on_trial"} while a firmware update is on trial (a restart could boot the previous image), "restarting" while
// an import is staged, "zigbee_not_running" while the stack holds no network. Both bodies carry the network key's hex:
// read into PSRAM and wiped once parsed, as is every copy of the key here. They run on the web server's task, the apply
// for seconds (it rewrites every device record, a tick off the CPU every 16), as the full backup does.
#include "zb_import.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <strings.h>

#include "ArduinoJson.h"
#include "auth.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_zigbee_backend.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_body.h"
#include "log_cloud.h"
#include "nvs.h"
#include "ota_update.h"
#ifdef CONFIG_IDF_TARGET_LINUX
#include "storage.h"
#endif
#include "zap_store.h"
#include "zb_import_core.h"
#include "zb_import_stage.h"
#include "zigbee_pool.h"

namespace {

const char* TAG = "zb_import";

// Both on the web server's task: the backup that sets it and the apply that reads it.
int64_t s_full_backup_s = -1;   // esp_timer seconds of the last full backup sent whole; -1 = none this boot
bool s_restarting = false;      // an import is staged and the restart on its way: no second one over it

uint32_t uptime_s() { return static_cast<uint32_t>(esp_timer_get_time() / 1000000); }

// psram_json()'s allocator, wiping what it gives back: the document holds the key's hex while it parses, and a
// reallocation would leave a copy in the block it moves out of.
struct WipingPsram : ArduinoJson::Allocator {
    void* allocate(size_t n) override { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }
    void deallocate(void* p) override {
        if (!p) return;
        zbstage::wipe(p, heap_caps_get_allocated_size(p));
        heap_caps_free(p);
    }
    void* reallocate(void* p, size_t n) override {
        // A shrink stays in place and never fails: ArduinoJson 7.4.3 uses a shrink's result unchecked
        // (StringBuilder::save, MemoryPoolList::shrinkToFit). The block is wiped whole when it is freed.
        if (p && n <= heap_caps_get_allocated_size(p)) return p;
        void* q = allocate(n);
        if (q && p) {
            memcpy(q, p, heap_caps_get_allocated_size(p));   // a growth: all of the old block fits
            deallocate(p);
        }
        return q;   // nullptr: `p` stays as it was, as realloc leaves it
    }
};

esp_err_t reply(httpd_req_t* req, const char* status, const char* body) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

// True once it answered 409 (zbimport::refusal): the firmware is on trial or rolling back (a restart may boot the
// previous image, which leaves the mark and the stage for a later update), an import is staged already, or the Zigbee
// stack holds no network (as the export refuses). On Linux also a card that became read-only: the restart would forget
// the import.
bool refused_now(httpd_req_t* req) {
    const char* why = zbimport::refusal(ota_update_state(), s_restarting, esp_zigbee_backend_network_up());
#ifdef CONFIG_IDF_TARGET_LINUX
    if (!storage_save()) why = "the data folder cannot be written";
#endif
    if (!why) return false;
    char b[64];
    snprintf(b, sizeof b, "{\"error\":\"%s\"}", why);
    reply(req, "409 Conflict", b);
    return true;
}

esp_err_t reply_err(httpd_req_t* req, zbimport::Err e) {
    char b[160];   // the longest err_text is under 120
    // Out of PSRAM while parsing is the hub's state, not the file's: 503 no_memory, as read_request's.
    const char* status = e == zbimport::Err::NoMemory ? "503 Service Unavailable" : "400 Bad Request";
    return zbimport::error_json(e, b, sizeof b) ? reply(req, status, b)
                                                : reply(req, "400 Bad Request", "{\"error\":\"invalid request\"}");
}

// A request's body and the devices it lists, in PSRAM. The body holds the key's hex: wiped before it is freed.
struct Scratch {
    char* body = nullptr;
    size_t cap = 0;
    int len = -1;
    zbimport::Device* devs = nullptr;
    void drop_body() {
        if (body) zbstage::wipe(body, cap);
        heap_caps_free(body);
        body = nullptr;
    }
    ~Scratch() {
        drop_body();
        heap_caps_free(devs);
    }
};

// The JSON body, at most `max` bytes, into `s`; false once it answered (not JSON, too large, cut off, no memory).
bool read_request(httpd_req_t* req, size_t max, Scratch* s) {
    char ct[48] = {};
    // A page of another site cannot send this type without a CORS preflight the hub never grants (as backup.cpp).
    if (httpd_req_get_hdr_value_str(req, "Content-Type", ct, sizeof ct) != ESP_OK || strncasecmp(ct, "application/json", 16) != 0) {
        reply(req, "415 Unsupported Media Type", "{\"error\":\"json_required\"}");
        return false;
    }
    if (req->content_len > max) {
        reply_err(req, zbimport::Err::TooLarge);
        return false;
    }
    s->cap = req->content_len + 1;   // http_read_body's NUL
    s->body = static_cast<char*>(heap_caps_malloc(s->cap, MALLOC_CAP_SPIRAM));
    s->devs = static_cast<zbimport::Device*>(heap_caps_calloc(ZAP_MAX_DEVICES, sizeof(zbimport::Device), MALLOC_CAP_SPIRAM));
    if (!s->body || !s->devs) {
        reply(req, "503 Service Unavailable", "{\"error\":\"no_memory\"}");
        return false;
    }
    s->len = http_read_body(req, s->body, s->cap);
    if (s->len < 0) {   // empty, or the client stopped sending
        reply_err(req, zbimport::Err::Json);
        return false;
    }
    return true;
}

// What the import replaces (Zigbee devices, removed ones aside) and the pool slots the hub's own local devices keep
// through it: the import's room is ZAP_MAX_DEVICES - local, checked by the parse, before anything changes.
struct Counts { size_t zigbee = 0, local = 0; };
Counts pool_counts() {
    Counts c;
    zigbee_pool_lock();
    for (uint16_t i = 0; i < pool_count(); i++) {
        const ZapDevice& d = pool_all()[i];
        if (d.protocol == PROTO_LOCAL) c.local++;
        else if (!zap_dev_is_removed(&d)) c.zigbee++;
    }
    zigbee_pool_unlock();
    return c;
}

// The write's result committed, the handle closed either way.
bool commit(nvs_handle_t h, esp_err_t e) {
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

// The hub's side of zbimport::apply.
struct PoolIo : zbimport::ApplyIo {
    void forget_all() override {
        ESP_LOGW(TAG, "network import: %u device(s) forgotten", (unsigned)esp_zigbee_backend_forget_all_devices());
    }
    // Saved at once, not through the device store's 64-slot dirty table, which 200 records would overflow. A device
    // the radio brought back since the forget is overwritten; the hub's own local devices never are (no Zigbee
    // device has their locally administered address).
    bool add(const ZapDevice& rec) override {
        zigbee_pool_lock();
        ZapDevice* d = pool_find_by_ieee(rec.ieee_addr);
        if (d && d->protocol == PROTO_LOCAL) d = nullptr;
        else if (!d) d = pool_add();
        if (d) *d = rec;
        zigbee_pool_unlock();
        return d && zap_store_save_device(&rec);
    }
    void breathe() override { vTaskDelay(1); }   // IDLE runs: 200 flash writes would starve it into the task watchdog
    bool flush() override {
        zigbee_pool_mark_dirty();   // the NWK index, for any frame before the restart
        zap_store_flush_now();      // anything else waiting goes to flash before the mark
        return true;
    }
    bool put_stage(const uint8_t* blob, size_t n) override {
        nvs_handle_t h;
        return nvs_open(zbstage::kNs, NVS_READWRITE, &h) == ESP_OK && commit(h, nvs_set_blob(h, zbstage::kStageKey, blob, n));
    }
    bool put_mark() override {
        nvs_handle_t h;
        return nvs_open(zbstage::kNs, NVS_READWRITE, &h) == ESP_OK && commit(h, nvs_set_u8(h, zbstage::kMarkKey, 1));
    }
    void drop_stage() override {
        nvs_handle_t h;
        if (nvs_open(zbstage::kNs, NVS_READWRITE, &h) == ESP_OK) commit(h, nvs_erase_key(h, zbstage::kStageKey));
    }
};

// As backup.cpp's: off the web server's task once the reply is out; 6 KB because esp_restart() runs the store
// flushes on this stack.
void restart_task(void*) {
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

esp_err_t handle_preview(httpd_req_t* req) {
    if (refused_now(req)) return ESP_OK;
    Scratch s;
    if (!read_request(req, zbimport::kMaxJson, &s)) return ESP_OK;
    const Counts c = pool_counts();
    WipingPsram mem;
    zbimport::Plan plan;
    const zbimport::Err e = zbimport::parse(s.body, static_cast<size_t>(s.len), &plan, s.devs, ZAP_MAX_DEVICES - c.local, &mem);
    s.drop_body();
    if (e != zbimport::Err::None) return reply_err(req, e);
    char out[512];   // the widest preview is under 400 bytes (host check)
    const size_t n = zbimport::preview_json(plan, c.zigbee, esp_zigbee_backend_pan_id(), out, sizeof out);
    zbstage::wipe(&plan, sizeof plan);
    return n ? reply(req, "200 OK", out) : reply(req, "500 Internal Server Error", "{\"error\":\"preview\"}");
}

esp_err_t handle_apply(httpd_req_t* req) {
    if (refused_now(req)) return ESP_OK;
    Scratch s;
    if (!read_request(req, zbimport::kMaxApply, &s)) return ESP_OK;
    const Counts c = pool_counts();
    WipingPsram mem;
    zbimport::Plan plan;
    const zbimport::Err e = zbimport::parse_apply(s.body, static_cast<size_t>(s.len), &plan, s.devs, ZAP_MAX_DEVICES - c.local, &mem);
    s.drop_body();
    if (e != zbimport::Err::None) return reply_err(req, e);
    if (c.zigbee && !zb_import_full_backup_recent(uptime_s())) {
        zbstage::wipe(&plan, sizeof plan);
        return reply(req, "409 Conflict", "{\"error\":\"take a full backup first\"}");
    }
    const time_t now = time(nullptr);
    const uint32_t min_fc = zbimport::frame_counter_target(plan.net, static_cast<uint32_t>(now), esp_zigbee_backend_nwk_frame_counter());
    PoolIo io;
    const zbimport::Stop stop = zbimport::apply(plan, min_fc, zbimport::clock_s(now), io);
    const unsigned n = static_cast<unsigned>(plan.n_devices), pan = plan.net.pan_id, channel = plan.net.channel;
    zbstage::wipe(&plan, sizeof plan);
    if (stop == zbimport::Stop::Records) {
        ESP_LOGE(TAG, "network import: the device records could not all be saved -- nothing staged");
        return reply(req, "500 Internal Server Error",
                     "{\"error\":\"the device records could not be saved; the network is still the old one: import again, or "
                     "restore the full backup\"}");
    }
    if (stop != zbimport::Stop::Done) {
        ESP_LOGE(TAG, "network import: the network could not be staged (%s)", stop == zbimport::Stop::Stage ? "stage" : "mark");
        return reply(req, "500 Internal Server Error",
                     "{\"error\":\"the network could not be staged; the device list is the import's, the network still the "
                     "old one: import again, or restore the full backup\"}");
    }
    s_restarting = true;
    ESP_LOGW(TAG, "network import staged: %u device(s), pan 0x%04x, channel %u -- restarting to form it", n, pan, channel);
    log_cloud_planned_restart(logcloud::Planned::Restart);
    char body[48];
    snprintf(body, sizeof body, "{\"ok\":true,\"devices\":%u}", n);
    reply(req, "202 Accepted", body);
    if (xTaskCreate(restart_task, "restart", 6144, nullptr, 2, nullptr) != pdPASS) {
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    }
    return ESP_OK;
}

esp_err_t handle_export(httpd_req_t* req) {
    char q[32] = {}, v[4] = {};
    // Asked for on purpose: a stray GET (a prefetch, a link) does not put the key on the wire.
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK || httpd_query_key_value(q, "confirm", v, sizeof v) != ESP_OK ||
        strcmp(v, "1") != 0)
        return reply(req, "400 Bad Request", "{\"error\":\"confirm_required\"}");
    auto* rows = static_cast<zbimport::ExportRow*>(heap_caps_malloc(ZAP_MAX_DEVICES * sizeof(zbimport::ExportRow), MALLOC_CAP_SPIRAM));
    if (!rows) return reply(req, "503 Service Unavailable", "{\"error\":\"no_memory\"}");
    zbstage::Stage st{};
    uint32_t fc = 0;
    uint8_t key_seq = 0;
    if (!esp_zigbee_backend_network_params(&st, &fc, &key_seq)) {
        heap_caps_free(rows);
        return reply(req, "503 Service Unavailable", "{\"error\":\"zigbee_not_running\"}");
    }
    size_t n = 0;
    zigbee_pool_lock();
    for (uint16_t i = 0; i < pool_count() && n < ZAP_MAX_DEVICES; i++)
        if (zbimport::export_row(pool_all()[i], st.coordinator_ieee, &rows[n])) n++;
    zigbee_pool_unlock();
    zbimport::Network net{};
    net.coordinator_ieee = st.coordinator_ieee;
    net.pan_id = st.pan_id;
    net.ext_pan = st.ext_pan;
    net.channel = st.channel;
    net.update_id = st.update_id;
    memcpy(net.key, st.key, sizeof net.key);
    net.key_seq = key_seq;
    net.nwk_fc = zbimport::export_frame_counter(fc);
    zbstage::wipe(&st, sizeof st);
    const size_t cap = zbimport::kExportBase + zbimport::kExportPerDevice * n;
    char* out = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM));
    const size_t len = out ? zbimport::open_backup_json(net, rows, n, esp_app_get_description()->version,
                                                        zbimport::clock_s(time(nullptr)), out, cap)
                           : 0;
    zbstage::wipe(&net, sizeof net);
    heap_caps_free(rows);
    esp_err_t r;
    if (!len) {
        r = out ? reply(req, "500 Internal Server Error", "{\"error\":\"export\"}")
                : reply(req, "503 Service Unavailable", "{\"error\":\"no_memory\"}");
    } else {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");   // the key never lands in the browser's cache
        r = httpd_resp_send(req, out, static_cast<ssize_t>(len));
        ESP_LOGW(TAG, "network backup exported: %u device(s) -- the file holds the network key", (unsigned)n);
    }
    if (out) {
        zbstage::wipe(out, cap);
        heap_caps_free(out);
    }
    return r;
}

}  // namespace

bool zb_import_full_backup_recent(uint32_t now_s) { return zbimport::backup_fresh(s_full_backup_s, now_s); }

void zb_import_note_full_backup(void) { s_full_backup_s = esp_timer_get_time() / 1000000; }

esp_err_t zb_import_register(httpd_handle_t hd) {
    if (!hd) return ESP_ERR_INVALID_ARG;
    httpd_uri_t u{};
    u.method = HTTP_POST;
    u.uri = "/api/network/import/preview";
    u.handler = handle_preview;
    esp_err_t e = auth_register_uri(hd, &u);
    u.uri = "/api/network/import/apply";
    u.handler = handle_apply;
    const esp_err_t e2 = auth_register_uri(hd, &u);
    u.method = HTTP_GET;
    u.uri = "/api/network/backup";
    u.handler = handle_export;
    const esp_err_t e3 = auth_register_uri(hd, &u);
    if (e == ESP_OK) e = e2 != ESP_OK ? e2 : e3;
    if (e != ESP_OK) ESP_LOGE(TAG, "network import routes not registered (no free web server handler slot?)");
    return e;
}
