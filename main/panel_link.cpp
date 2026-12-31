// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Two tasks meet here. The web server's changes the settings; the panels' own server has the connections and does all
// their work (frames come in there, and pump() runs there too). Events only leave a mark, on whatever task they come.
// s_mu guards the settings and the marks; no NVS or device call is made under it, and no socket call but the short one
// that asks for pump(). A token is a secret: it is shown once, only its hash is kept, and it is never in a log.
#include "panel_link.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "ArduinoJson.h"
#include "esp_attr.h"   // EXT_RAM_BSS_ATTR
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"
#include "lwip/tcp.h"
#include "nvs.h"
#include "psa/crypto.h"

#include "alarm.h"
#include "auth.h"
#include "device_cmd_json.h"
#include "device_shadow.h"
#include "devlist_page.h"   // kDeviceLabelCap
#include "event_bus.h"
#include "history.h"
#include "http_body.h"
#include "json_text.h"
#include "panel_core.h"
#include "psram_json.h"
#include "zhc_adapter.h"
#include "zigbee_pool.h"

namespace {

constexpr char     TAG[] = "panels";
constexpr char     kNs[] = "zhac_panels", kOn[] = "on";
constexpr size_t   kPanels = 4, kDevices = 64, kTokenLen = 32;
constexpr uint16_t kPort = 8090;
constexpr int64_t  kReadUs = 8 * 1000 * 1000;   // for a request, a frame, and a stranger's stay
constexpr int64_t  kSendUs = 10 * 1000 * 1000;  // for all that one frame or one round of news sends to a panel

struct Stored {   // a panel in NVS: up to its last device
    uint8_t  ver;       // 1; 0: none
    uint8_t  count;
    char     name[97];     // the page takes 32 characters
    uint8_t  token[32];   // its SHA-256
    uint64_t dev[kDevices];
};

struct Slot {
    Stored   p;
    uint32_t gen;       // another panel, or another token: the connection of the old one ends
    uint32_t rev;       // other devices, or something about them
    uint64_t dirty;     // a bit for each of dev[]
    bool     connected;
    char     firmware[24], model[48];
    uint16_t entities, left_out;
};

struct Conn {   // the panels' server only
    int             fd;      // 0: free
    httpd_handle_t  hd;
    int64_t         since;   // it came, or was asked to go
    Slot*           slot;    // null until the token was right
    uint32_t        gen, rev;
    panel::Session* s;       // null until the handshake is done
    bool            dead;
};

SemaphoreHandle_t s_mu = nullptr;
EXT_RAM_BSS_ATTR Slot s_slot[kPanels];
bool           s_on = false, s_started = false;
httpd_handle_t s_hd = nullptr;    // of the running server
bool           s_work = false;    // a mark waits for pump()
int64_t        s_queued = 0;      // when pump() was asked for; 0: it is done
EXT_RAM_BSS_ATTR Conn s_conn[kPanels + 1];   // one more: a panel that comes back before its old connection is found dead
int64_t        s_frame_until = 0, s_send_until = 0;
char           s_session[33];

struct Lock {
    Lock() { xSemaphoreTake(s_mu, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(s_mu); }
};

Conn* conn(int fd) {
    for (Conn& c : s_conn) if (c.fd == fd) return &c;
    return nullptr;
}

// The close is a message to the server itself. It names the place, not the socket: a second one could end the next connection.
void hang_up(Conn& c) {
    c.dead  = true;
    c.since = esp_timer_get_time();
    httpd_sess_trigger_close(c.hd, c.fd);   // pump() repeats it, if it was lost
}

// ── what the core asks of the hub, on the panels' server ──

void publish(void* ctx, const char* topic, const char* text, size_t n, bool retain) {
    Conn& c = *static_cast<Conn*>(ctx);
    if (c.dead) return;
    const size_t t = strlen(topic), size = panel::kHeader + t + n;
    auto* buf = static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM));
    bool sent = false;   // else it asks for everything when it is back
    if (buf) {
        panel::header(buf, panel::kPub, retain, t);
        memcpy(buf + panel::kHeader, topic, t);
        memcpy(buf + panel::kHeader + t, text, n);
        httpd_ws_frame_t f{};
        f.type    = HTTPD_WS_TYPE_BINARY;
        f.payload = buf;
        f.len     = size;
        sent = httpd_ws_send_frame_async(c.hd, c.fd, &f) == ESP_OK;
        heap_caps_free(buf);
    }
    if (!sent) hang_up(c);
}

size_t devices_of(const Conn& c, uint64_t out[kDevices]) {
    Lock l;
    if (c.slot->gen != c.gen) return 0;
    memcpy(out, c.slot->p.dev, sizeof c.slot->p.dev);
    return c.slot->p.count;
}

// Asked at every read and every command: the settings change at once, the panel's list only with the next pump().
bool theirs(void* ctx, uint64_t ieee) {
    uint64_t dev[kDevices];
    const size_t n = devices_of(*static_cast<Conn*>(ctx), dev);
    return std::find(dev, dev + n, ieee) != dev + n;
}

bool present(uint64_t ieee, ZapDevice* d) { return zigbee_pool_snapshot(ieee, d) && !zap_dev_is_removed(d); }

void devices(void* ctx, void (*each)(const panel::Device&, void*), void* user) {
    uint64_t dev[kDevices];
    const size_t n = devices_of(*static_cast<Conn*>(ctx), dev);
    for (size_t i = 0; i < n; i++) {
        ZapDevice d{};
        if (!present(dev[i], &d)) continue;
        char name[sizeof d.friendly_name + 1], vendor[kDeviceLabelCap] = "", model[kDeviceLabelCap] = "";
        snprintf(name, sizeof name, "%.*s", static_cast<int>(sizeof d.friendly_name), d.friendly_name);
        zhac_adapter_resolve_labels(d.model_id, d.manufacturer_name, vendor, sizeof vendor, model, sizeof model, dev[i]);
        char* exposes = zhac_adapter_exposes_json(dev[i], d.model_id, d.manufacturer_name, nullptr);
        if (!exposes) continue;
        each({dev[i], name[0] ? name : model, vendor, model, exposes, dev[i] == kAlarmIeee}, user);
        heap_caps_free(exposes);
    }
}

bool attrs(void* ctx, uint64_t ieee, JsonObject out) {
    if (!theirs(ctx, ieee)) return false;
    uint16_t n = 0;
    ShadowAttr* sa = device_shadow_copy_attrs(ieee, &n);
    shadow_attrs_json(out, ieee, sa, n);
    free(sa);
    ZapDevice d{};
    return present(ieee, &d) && !zhac_adapter_device_offline(ieee);
}

bool set(void* ctx, uint64_t ieee, JsonObjectConst message) {
    if (!theirs(ctx, ieee)) return false;
    const DevCmdResult r = device_cmd_set_json(ieee, message, -1);
    if (!device_cmd_accepted(r)) ESP_LOGW(TAG, "0x%016" PRIX64 ": a panel's command was refused: %s", ieee, device_cmd_result_str(r));
    return device_cmd_accepted(r);
}

bool history(void* ctx, uint64_t ieee, const char* key, float out[panel::kHistoryPoints]) { return theirs(ctx, ieee) && history_day(ieee, key, out); }

int64_t now(void*) {
    const time_t t = time(nullptr);
    return t > 1700000000 ? t : 0;   // before 2023: not set yet
}

// ── the connections, on the panels' server ──

void show(const Conn& c, bool connected) {   // for the settings page
    Lock l;
    if (!c.slot || c.slot->gen != c.gen) return;
    c.slot->connected = connected;
    if (!connected) return;
    c.slot->entities = static_cast<uint16_t>(c.s->entities());
    c.slot->left_out = static_cast<uint16_t>(c.s->left_out());
    snprintf(c.slot->model, sizeof c.slot->model, "%s", c.s->model());
}

void forget(Conn& c) {
    if (!c.s) return;
    show(c, false);
    c.s->~Session();
    heap_caps_free(c.s);
    c.s = nullptr;
}

void end(Conn& c, bool revoked) {
    forget(c);
    if (c.dead) return;
    if (revoked) {
        uint8_t why[2] = {1008 >> 8, 1008 & 0xff};   // the panel then says that its token is not valid
        httpd_ws_frame_t f{};
        f.type = HTTPD_WS_TYPE_CLOSE;
        f.payload = why;
        f.len = sizeof why;
        httpd_ws_send_frame_async(c.hd, c.fd, &f);
    }
    hang_up(c);
}

void pump(void*) {
    for (Conn& c : s_conn) {
        if (!c.fd) continue;
        const int64_t t = esp_timer_get_time();
        if (c.dead || !c.s) {
            if (t - c.since > kReadUs) hang_up(c);
            continue;
        }
        s_send_until = t + kSendUs;
        uint64_t dev[kDevices], dirty;
        size_t n;
        bool revoked, reload;
        {
            Lock l;
            Slot& s = *c.slot;
            revoked = s.gen != c.gen;
            reload  = s.rev != c.rev;
            dirty   = revoked ? 0 : s.dirty;
            n       = s.p.count;
            memcpy(dev, s.p.dev, sizeof dev);
            c.rev = s.rev;
            if (!revoked) s.dirty = 0;
        }
        if (revoked) {
            ESP_LOGI(TAG, "a panel was removed or has a new token: its connection ends");
            end(c, true);
            continue;
        }
        if (reload) c.s->reload();
        for (size_t i = 0; i < n; i++) if (dirty >> i & 1) c.s->changed(dev[i]);
        show(c, true);
    }
    Lock l;
    s_queued = 0;
}

void tick(void*) {
    static uint8_t n = 0;
    Lock l;
    const int64_t t = esp_timer_get_time();
    if (!s_hd || (!s_work && ++n % 8) || (s_queued && t - s_queued < 30 * 1000 * 1000)) return;   // every two seconds for strangers; again if the message was lost
    if (httpd_queue_work(s_hd, pump, nullptr) != ESP_OK) return;
    s_queued = t;
    s_work   = false;
}

int sock_err() {   // httpd's own (httpd_txrx.c)
    return errno == EAGAIN || errno == EINTR ? HTTPD_SOCK_ERR_TIMEOUT : HTTPD_SOCK_ERR_FAIL;
}

// One task serves every panel: a client that sends a byte now and then may not hold it.
int recv_in_time(httpd_handle_t, int fd, char* buf, size_t len, int flags) {
    const Conn* c = conn(fd);
    if (!buf || !c) return HTTPD_SOCK_ERR_INVALID;
    const int64_t until = c->s ? s_frame_until : c->since + kReadUs;
    if (until && esp_timer_get_time() > until) return HTTPD_SOCK_ERR_FAIL;
    const int r = recv(fd, buf, len, flags);
    return r < 0 ? sock_err() : r;
}

// Whole or not at all: half a frame would garble all that follows. send() may take its five seconds and send one byte.
int send_all(httpd_handle_t, int fd, const char* buf, size_t len, int flags) {
    const Conn* c = conn(fd);
    if (!buf || !c) return HTTPD_SOCK_ERR_INVALID;
    for (size_t done = 0; done < len;) {
        if (c->s && esp_timer_get_time() > s_send_until) return HTTPD_SOCK_ERR_FAIL;
        const int r = send(fd, buf + done, len - done, flags);
        if (r <= 0) return sock_err();
        done += r;
    }
    return static_cast<int>(len);
}

esp_err_t on_open(httpd_handle_t hd, int fd) {
    Conn* c = conn(0);
    if (!c) return ESP_FAIL;
    *c = {.fd = fd, .hd = hd, .since = esp_timer_get_time(), .slot = nullptr, .gen = 0, .rev = 0, .s = nullptr, .dead = false};
    const int on = 1;   // a frame is two writes
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    for (const Conn& o : s_conn) if (o.s) httpd_sess_update_lru_counter(hd, o.fd);   // without a free place a stranger goes, not a panel
    httpd_sess_set_recv_override(hd, fd, recv_in_time);
    httpd_sess_set_send_override(hd, fd, send_all);
    return ESP_OK;
}

void on_close(httpd_handle_t, int fd) {
    if (Conn* c = conn(fd)) {
        if (c->s) ESP_LOGI(TAG, "a panel is gone");
        forget(*c);
        *c = {};
    }
    close(fd);
}

bool hash_token(const char* token, uint8_t out[32]) {
    size_t n = 0;
    return psa_hash_compute(PSA_ALG_SHA_256, reinterpret_cast<const uint8_t*>(token), strlen(token), out, 32, &n) == PSA_SUCCESS && n == 32;
}

esp_err_t before_handshake(httpd_req_t* req) {
    Conn* c = conn(httpd_req_to_sockfd(req));
    char bearer[7 + kTokenLen + 2];   // httpd cuts a value that is one character too long and says ESP_OK
    uint8_t h[32];
    if (!c) return ESP_FAIL;
    if (httpd_req_get_hdr_value_str(req, "Authorization", bearer, sizeof bearer) == ESP_OK && !strncmp(bearer, "Bearer ", 7) &&
        hash_token(bearer + 7, h)) {
        char fw[sizeof Slot::firmware] = "";
        httpd_req_get_hdr_value_str(req, "X-HomeTiles-Firmware", fw, sizeof fw);
        Lock l;
        for (Slot& s : s_slot) {
            uint8_t diff = 0;
            for (size_t i = 0; i < sizeof h; i++) diff |= h[i] ^ s.p.token[i];
            if (!s.p.ver || diff) continue;
            c->slot = &s;
            c->gen  = s.gen;
            memcpy(s.firmware, fw, sizeof fw);
            return ESP_OK;
        }
    }
    static int64_t said = 0;   // it comes back every few seconds
    if (!said || esp_timer_get_time() - said > 60 * 1000 * 1000) {
        said = esp_timer_get_time();
        ESP_LOGW(TAG, "a panel was refused: its token is not one of this hub's");
    }
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_sendstr(req, "");
    return ESP_FAIL;
}

esp_err_t after_handshake(httpd_req_t* req) {
    Conn* c = conn(httpd_req_to_sockfd(req));
    if (!c || !c->slot || c->s) return ESP_FAIL;
    for (Conn& o : s_conn) if (&o != c && o.s && o.slot == c->slot) end(o, false);   // the same panel, back before the old one timed out
    void* mem = heap_caps_malloc(sizeof(panel::Session), MALLOC_CAP_SPIRAM);
    if (!mem) {
        ESP_LOGE(TAG, "no memory for a panel");
        return ESP_FAIL;
    }
    {
        Lock l;
        c->rev = c->slot->rev;
        if (c->slot->gen == c->gen) c->slot->dirty = 0;
    }
    c->s = new (mem) panel::Session({c, publish, devices, attrs, set, history, now}, psram_json(), s_session);
    show(*c, true);
    ESP_LOGI(TAG, "a panel is connected");
    return ESP_OK;
}

esp_err_t on_frame(httpd_req_t* req) {
    Conn* c = conn(httpd_req_to_sockfd(req));
    if (!c) return ESP_FAIL;
    if (req->method == HTTP_GET) {   // IDF 6.0 comes here after the handshake as well; 6.1 has its own callback
        if (c->slot && !c->s) return after_handshake(req);
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "This port is for HomeTiles panels.");
        return ESP_FAIL;   // hang up
    }
    struct Deadline {
        Deadline() { s_frame_until = esp_timer_get_time() + kReadUs; }
        ~Deadline() { s_frame_until = 0; }
    } deadline;
    httpd_ws_frame_t f{};
    esp_err_t e = httpd_ws_recv_frame(req, &f, 0);
    if (e != ESP_OK) return e;
    if (!c->s || c->dead || f.len > panel::kFrameMax) return ESP_FAIL;
    uint8_t* buf = nullptr;
    if (f.len) {
        buf = static_cast<uint8_t*>(heap_caps_malloc(f.len, MALLOC_CAP_SPIRAM));
        if (!buf) return ESP_ERR_NO_MEM;
        f.payload = buf;
        e = httpd_ws_recv_frame(req, &f, f.len);
    }
    s_send_until = esp_timer_get_time() + kSendUs;
    if (e == ESP_OK && f.type == HTTPD_WS_TYPE_BINARY && f.final) {
        c->s->rx(buf, f.len);
        show(*c, true);
    } else if (e == ESP_OK && (f.type == HTTPD_WS_TYPE_PING || f.type == HTTPD_WS_TYPE_CLOSE)) {   // httpd closes after a CLOSE
        if (f.type == HTTPD_WS_TYPE_CLOSE) f.len = 0;
        f.type = f.type == HTTPD_WS_TYPE_PING ? HTTPD_WS_TYPE_PONG : HTTPD_WS_TYPE_CLOSE;
        e = httpd_ws_send_frame_async(c->hd, c->fd, &f);
    }
    heap_caps_free(buf);
    return e;
}

// ── marks, on any task ──

bool touch(const Event& e) {   // a filter: it takes the event right here, so a burst cannot overflow a queue
    uint64_t ieee;
    memcpy(&ieee, e.data, sizeof ieee);   // the first field of all of them
    Lock l;
    if (!s_hd) return false;
    for (Slot& s : s_slot)
        for (size_t i = 0; i < s.p.count; i++) if (s.p.dev[i] == ieee) { s.dirty |= 1ull << i; s_work = true; }
    return false;
}

void on_pool(const Event& e) {
    uint64_t ieee;
    memcpy(&ieee, e.data, sizeof ieee);
    panel_link_device_changed(ieee);
}

// ── the server, on the web server's task (or app_main) ──

bool start_server() {
    static esp_timer_handle_t timer = nullptr;
    if (!timer) {
        const esp_timer_create_args_t a = {.callback = tick, .arg = nullptr, .dispatch_method = ESP_TIMER_TASK, .name = "panels",
                                           .skip_unhandled_events = true};
        bool ok = esp_timer_create(&a, &timer) == ESP_OK && esp_timer_start_periodic(timer, 250 * 1000) == ESP_OK;
        for (EventType t : {EventType::ZCL_ATTR, EventType::SHADOW_OPTIMISTIC, EventType::ATTR_REMOVED, EventType::DEVICE_SEEN, EventType::DEVICE_OFFLINE})
            ok = event_bus_subscribe(t, [](const Event&) {}, touch, 1) != EVENT_SUB_INVALID && ok;
        for (EventType t : {EventType::DEVICE_JOIN, EventType::DEVICE_LEAVE}) ok = event_bus_subscribe(t, on_pool, nullptr, 4) != EVENT_SUB_INVALID && ok;
        if (!ok) ESP_LOGE(TAG, "no timer or event subscription: the panels do not follow the devices");
    }
    auth_new_token(s_session);

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port       = kPort;
    cfg.ctrl_port         = ESP_HTTPD_DEF_CTRL_PORT + 1;
    cfg.max_open_sockets  = std::size(s_conn);
    cfg.max_uri_handlers  = 1;
    cfg.uri_match_fn      = httpd_uri_match_wildcard;
    cfg.stack_size        = 12288;   // a command goes as deep as one of the web page
#if defined(CONFIG_SPIRAM_XIP_FROM_PSRAM) && defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM)
    cfg.task_caps         = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;   // as ws_server.cpp
#endif
    cfg.lru_purge_enable  = true;    // on_open() keeps the panels
    cfg.keep_alive_enable = true;
    cfg.keep_alive_idle   = 10;
    cfg.keep_alive_interval = 5;
    cfg.keep_alive_count  = 3;
    cfg.recv_wait_timeout = 3;
    cfg.send_wait_timeout = 5;
    cfg.open_fn           = on_open;
    cfg.close_fn          = on_close;
    httpd_handle_t hd = nullptr;
    esp_err_t e = httpd_start(&hd, &cfg);
    if (e == ESP_OK) {
        httpd_uri_t u{};
        u.uri = "/*";
        u.method = HTTP_GET;
        u.handler = on_frame;
        u.is_websocket = true;
        u.handle_ws_control_frames = true;
        u.supported_subprotocol = "hometiles.v1";
        u.ws_pre_handshake_cb = before_handshake;
#ifdef CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT
        u.ws_post_handshake_cb = after_handshake;
#endif
        e = httpd_register_uri_handler(hd, &u);
        if (e != ESP_OK) httpd_stop(hd);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "the panels' server did not start: %s", esp_err_to_name(e));
        return false;
    }
    Lock l;
    s_hd = hd;
    s_queued = 0;
    ESP_LOGI(TAG, "panels connect to port %u", kPort);
    return true;
}

bool stop_server() {
    httpd_handle_t hd;
    {
        Lock l;
        hd = s_hd;
        s_hd = nullptr;   // tick() leaves it alone from here
    }
    if (!hd || httpd_stop(hd) == ESP_OK) return true;
    Lock l;
    s_hd = hd;
    return false;
}

bool run(bool on) {
    bool runs;
    {
        Lock l;
        runs = s_hd != nullptr;
    }
    return on == runs || (on ? start_server() : stop_server());
}

// ── settings and routes, on the web server's task ──

template <class F> bool nvs_write(F write) {
    nvs_handle_t h;
    esp_err_t e = nvs_open(kNs, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = write(h);
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;   // nothing there to erase
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e != ESP_OK) ESP_LOGE(TAG, "not saved: %s", esp_err_to_name(e));
    return e == ESP_OK;
}

void key_of(size_t i, char out[3]) { snprintf(out, 3, "p%u", static_cast<unsigned>(i % 10)); }

// First to NVS, then in use. `other`: another panel or token, whose connection ends.
bool store(size_t i, const Stored& p, bool other) {
    char key[3];
    key_of(i, key);
    if (!nvs_write([&](nvs_handle_t h) {
            return p.ver ? nvs_set_blob(h, key, &p, offsetof(Stored, dev) + p.count * sizeof p.dev[0]) : nvs_erase_key(h, key);
        })) return false;
    Lock l;
    Slot& s = s_slot[i];
    s.p = p;
    s.rev++;
    s.dirty = ~0ull;
    s_work = true;
    if (other) {
        s.gen++;
        s.connected = false;
        s.firmware[0] = s.model[0] = '\0';
        s.entities = s.left_out = 0;
    }
    return true;
}

esp_err_t reply(httpd_req_t* req, const char* status, const char* body) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

esp_err_t reply_error(httpd_req_t* req, const char* word) {   // a word the page translates
    char out[48];
    snprintf(out, sizeof out, "{\"error\":\"%s\"}", word);
    return reply(req, "400 Bad Request", out);
}

esp_err_t reply_safe_mode(httpd_req_t* req) { return reply(req, "503 Service Unavailable", "{\"error\":\"safe_mode\"}"); }

esp_err_t handle_get(httpd_req_t* req) {
    if (!s_started) return reply_safe_mode(req);
    JsonDocument d(psram_json());
    esp_netif_ip_info_t ip{};
    char addr[16] = "";
    if (esp_netif_t* n = esp_netif_get_default_netif(); n && esp_netif_get_ip_info(n, &ip) == ESP_OK && ip.ip.addr) esp_ip4addr_ntoa(&ip.ip, addr, sizeof addr);
    d["enabled"]     = s_on;
    d["ip"]          = static_cast<const char*>(addr);
    d["port"]        = kPort;
    d["max"]         = kPanels;
    d["max_devices"] = kDevices;
    JsonArray list = d["panels"].to<JsonArray>();
    {
        Lock l;
        d["running"] = s_hd != nullptr;
        for (size_t i = 0; i < kPanels; i++) {
            const Slot& s = s_slot[i];
            if (!s.p.ver) continue;
            JsonObject o = list.add<JsonObject>();
            o["id"]        = i + 1;
            o["name"]      = static_cast<const char*>(s.p.name);
            o["connected"] = s.connected;
            o["firmware"]  = static_cast<const char*>(s.firmware);
            o["model"]     = static_cast<const char*>(s.model);
            o["entities"]  = s.entities;
            o["left_out"]  = s.left_out;
            JsonArray dev = o["devices"].to<JsonArray>();
            for (size_t k = 0; k < s.p.count; k++) {
                char a[19];
                snprintf(a, sizeof a, "0x%016" PRIX64, s.p.dev[k]);
                dev.add(static_cast<const char*>(a));
            }
        }
    }
    const size_t n = measureJson(d) + 1;
    char* out = d.overflowed() ? nullptr : static_cast<char*>(heap_caps_malloc(n, MALLOC_CAP_SPIRAM));
    if (!out) return reply(req, "500 Internal Server Error", "{\"error\":\"oom\"}");
    serializeJson(d, out, n);
    const esp_err_t e = reply(req, HTTPD_200, out);
    heap_caps_free(out);
    return e;
}

// The name and the devices of a request into `p`; the word for what is wrong with them, or null.
const char* take(JsonObjectConst d, Stored* p) {
    const char* name = d["name"] | "";
    const size_t n = strlen(name);
    if (!n || n >= sizeof p->name || std::any_of(name, name + n, [](unsigned char c) { return c < 0x20 || c == 0x7f; })) return "bad_name";
    const JsonArrayConst dev = d["devices"];
    if (dev.isNull()) return "bad_request";
    if (dev.size() > kDevices) return "too_many_devices";
    memcpy(p->name, name, n + 1);
    p->count = 0;
    for (JsonVariantConst v : dev) {
        const uint64_t ieee = strtoull(v | "", nullptr, 16);
        if (!ieee) return "bad_request";
        if (std::find(p->dev, p->dev + p->count, ieee) == p->dev + p->count) p->dev[p->count++] = ieee;
    }
    return nullptr;
}

// {"op":"enable","on":true}, update (id, name, devices), remove (id): the answer is GET's.
// {"op":"add","name","devices"} and {"op":"token","id"}: {"id","token"}, shown this once.
esp_err_t handle_post(httpd_req_t* req) {
    if (!s_started) return reply_safe_mode(req);
    char body[2048];   // 64 addresses are 1.4 KB
    const int n = http_read_body(req, body, sizeof body);
    JsonDocument d;
    if (n <= 0 || deserializeJson(d, body, static_cast<size_t>(n))) return reply_error(req, "bad_request");
    const char* op = d["op"] | "";
    auto is = [&](const char* s) { return !strcmp(op, s); };
    if (is("enable")) {
        const uint8_t on = d["on"] | false;
        if (!nvs_write([&](nvs_handle_t h) { return nvs_set_u8(h, kOn, on); })) return reply_error(req, "not_saved");
        s_on = on;
        return run(on) ? handle_get(req) : reply_error(req, "failed");
    }
    const bool add = is("add"), token = add || is("token");
    if (!token && !is("update") && !is("remove")) return reply_error(req, "bad_request");
    size_t i = add ? 0 : (d["id"] | 0u) - 1;   // only this task changes the panels
    while (add && i < kPanels && s_slot[i].p.ver) i++;
    if (i >= kPanels) return reply_error(req, add ? "full" : "not_found");
    if (!add && !s_slot[i].p.ver) return reply_error(req, "not_found");
    Stored p = s_slot[i].p;
    if (is("remove")) p = {};
    if (add || is("update")) {
        if (const char* wrong = take(d.as<JsonObjectConst>(), &p)) return reply_error(req, wrong);
        p.ver = 1;
    }
    char secret[kTokenLen + 1] = "";
    if (token) {
        auth_new_token(secret);
        if (!hash_token(secret, p.token)) return reply_error(req, "failed");
    }
    if (!store(i, p, token || is("remove"))) return reply_error(req, "not_saved");
    if (!token) return handle_get(req);
    char out[80];
    snprintf(out, sizeof out, "{\"id\":%u,\"token\":\"%s\"}", static_cast<unsigned>(i + 1), secret);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return reply(req, HTTPD_200, out);
}

}  // namespace

void panel_link_init() {
    s_mu = xSemaphoreCreateMutex();
    if (!s_mu) abort();   // as hub_link_init
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READONLY, &h) != ESP_OK) return;
    uint8_t on = 0;
    nvs_get_u8(h, kOn, &on);
    s_on = on == 1;
    for (size_t i = 0; i < kPanels; i++) {
        char key[3];
        key_of(i, key);
        Stored& p = s_slot[i].p;
        size_t n = sizeof p;
        if (nvs_get_blob(h, key, &p, &n) != ESP_OK || p.ver != 1 || p.count > kDevices || n != offsetof(Stored, dev) + p.count * sizeof p.dev[0]) p = {};
        p.name[sizeof p.name - 1] = '\0';
    }
    nvs_close(h);
}

void panel_link_start() {
    s_started = true;
    if (s_on) run(true);
}

void panel_link_register(httpd_handle_t hd) {
    httpd_uri_t u{};
    u.uri = "/api/panels"; u.method = HTTP_GET; u.handler = handle_get;
    auth_register_uri(hd, &u);
    u.method = HTTP_POST; u.handler = handle_post;
    auth_register_uri(hd, &u);
}

void panel_link_device_changed(uint64_t ieee) {
    Lock l;
    if (!s_hd) return;
    for (Slot& s : s_slot)
        for (size_t i = 0; i < s.p.count; i++) if (s.p.dev[i] == ieee) { s.rev++; s_work = true; }
}
