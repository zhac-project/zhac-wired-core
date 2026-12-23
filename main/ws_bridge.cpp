// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// ws_bridge.cpp — WebSocket inbound dispatcher + outbound event push.
//
// Inbound protocol (SPA → firmware):
//   {"id":<seq>, "cmd":"<verb>", "args":{...}}
// Reply (firmware → originating SPA fd):
//   {"id":<seq>, "ok":<bool>, ...result fields...}
//
// Push protocol (firmware → all SPA clients on event_bus):
//   {"type":"zcl_attr",   ieee, ep, cluster, attr_id, key, value}
//   {"type":"device_join", ieee, friendly}
//   {"type":"device_leave", ieee}
//
// Phase 6 minimum verbs: `ping`, `status`. Extend by adding cases in
// dispatch() — the same shape is used by net-core's full WS bridge,
// so SPA code that targets net-core sees identical wire formats.

#include "alarm.h"
#include "api_version.h"
#include "device_timer.h"
#include "hub_identify.h"
#include "local_dev.h"
#include "ws_bridge.h"
#include "edit_lock.h"
#include "ws_server.h"
#include "sys_state.h"
#include "event_bus.h"
#include "esp_log.h"
#include "device_cmd.h"
#include "device_cmd_json.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "sys_tasks.h"
#include "zigbee_mgr.h"
#include "zigbee_diagnostics.h"   // zb_diag_device_snapshot: device.get's unhandled frames
#include "device_backend.h"
#include "zap_clock.h"
#include "esp_zigbee_backend.h"   // esp_zigbee_backend_wall_clock_s
#include "zb_install_code.h"
#include "esp_zb_netmap.h"
#include "esp_zb_linkstat.h"   // R8: link statistics (device.get link, the list's weak flags)
#include "link_settings.h"      // R8: the weak array, the settings object
#include "sys_diag.h"
#include "dgm_store.h"
#include "api_devices.h"
#include "zigbee_pool.h"
#include "zhc_adapter.h"
#include "zap_common.h"
#include "zap_store.h"
#include "device_shadow.h"
#include "json_text.h"
#include "mqtt_gw.h"
#include "ArduinoJson.h"
#include "sdkconfig.h"
#include "device_options.h"
#include "transition_arg.h"
#include "api_system.h"
#include "api_groups.h"
#include "groups_store.h"
#include "psram_json.h"
#include "api_status.h"
#include "auth.h"
#include "ota_update.h"
#include "device_ota.h"      // R10: device_ota_session
#include "ota_feed.h"        // R10: the update check, the table of what each device runs
#include "ota_json.h"        // R10: the `ota` object
#include "eth.h"
#ifdef CONFIG_ZHAC_WIFI_HOSTED
#include "wifi_hosted.h"
#endif
#include "net_discovery.h"
#include "radio_state.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_heap_caps.h"
#include "log_ring.h"
#include "log_cloud.h"
#include "api_remote.h"
#include "remote_client.h"
#include "remote_allow.h"
#include "devlist_page.h"
#include "simple_rules.h"
#include "rule_store.h"
#include "zap_common.h"
#include "lua_engine.h"
#include "lua_engine_scripts.h"
#include "lua_engine_err.h"
#include "nvs.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <new>
#include <sys/time.h>
#include <cinttypes>
#include <algorithm>
#include "json_buf.h"       // JsonWriter: escaped, UTF-8-safe replies
#include "psa/crypto.h"     // fingerprints, hashed with PSA as auth.cpp does
#include "remote_xfer.h"    // kRemotePageBudget

static const char* TAG = "ws_bridge";

// ── Inbound dispatch ────────────────────────────────────────────────────
// Error replies {id, ok:false, err} (spec 2026-10-05 §3.3: shape unchanged). The text goes through
// JsonWriter: escaped and UTF-8-safe. It was spliced with %s, and the rule parser's messages quote what
// the user typed, so one `"` made the reply invalid JSON and the page and the cloud saw no answer.
static void send_err(int fd, uint32_t id, const char* err) {
    char buf[1100];   // 160 bytes of message, escaped as \u00XX at worst
    JsonWriter w(buf, sizeof(buf));
    w.fmt("{\"id\":%" PRIu32 ",\"ok\":false,\"err\":\"", id).str(err ? err : "", 160).raw("\"}");
    size_t n = w.finish();
    if (!n) n = (size_t)snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":false,\"err\":\"error\"}", id);
    ws_server_reply(fd, buf, n);
}

// The `fp` of a rule's text or a script (§3.3): lowercase hex SHA-256 of the bytes, 64 characters.
// psa_crypto_init ran at boot (auth.cpp). False, and "", on a PSA failure.
static bool sha256_hex(const void* data, size_t len, char out[65]) {
    static constexpr char kHex[] = "0123456789abcdef";
    uint8_t h[32];
    size_t olen = 0;
    if (psa_hash_compute(PSA_ALG_SHA_256, static_cast<const uint8_t*>(data), len, h, sizeof(h), &olen) != PSA_SUCCESS ||
        olen != sizeof(h)) {
        out[0] = '\0';
        return false;
    }
    for (size_t i = 0; i < sizeof(h); i++) {
        out[2 * i]     = kHex[h[i] >> 4];
        out[2 * i + 1] = kHex[h[i] & 0x0F];
    }
    out[64] = '\0';
    return true;
}

// Forward declarations — defined lower in the file, but used by the
// settings / group command handlers placed above them.
static void     reply_ok_or_err(int fd, uint32_t id, bool ok, const char* err);
static uint64_t parse_ieee(const char* s);

// time.set {epoch}: the browser's clock for a hub that has none -- no RTC, and
// SNTP needs the internet. It fills an unset clock only (zap_clock.h), so a
// browser can start the schedules of an offline hub but never moves a clock
// SNTP has set. Reply data {"set":false} means the clock was already set.
static void cmd_time_set(int fd, uint32_t id, JsonDocument& doc) {
    const int64_t epoch = doc["args"]["epoch"] | static_cast<int64_t>(0);
    if (!zap_clock_epoch_ok(epoch)) { send_err(fd, id, "bad epoch"); return; }
    bool set = false;
    if (!zap_clock_is_set(time(nullptr))) {
        const timeval tv{static_cast<time_t>(epoch), 0};
        set = settimeofday(&tv, nullptr) == 0;
        if (set) ESP_LOGI(TAG, "clock set from the web UI");
    }
    char buf[64];
    const int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"set\":%s}}",
                           id, set ? "true" : "false");
    ws_server_reply(fd, buf, n);
}

static void cmd_ping(int fd, uint32_t id) {
    char buf[96];
    int n = snprintf(buf, sizeof(buf),
                     "{\"id\":%" PRIu32 ",\"ok\":true,\"pong\":true,"
                     "\"uptime_s\":%" PRIu32 "}",
                     id, (uint32_t)(esp_timer_get_time() / 1000000));
    ws_server_reply(fd, buf, n);
}

// ── hub.identify (R7) ────────────────────────────
// "Find my hub": the speaker beeps and the status LED blinks white, both for 10 s, on a board that has either. The
// reply says which. A board with neither, or a muted speaker and no LED, answers with the reason. Not inlined: its two
// buffers would otherwise grow every command's frame in dispatch_envelope (see cmd_device_list_page).
__attribute__((noinline)) static void cmd_hub_identify(int fd, uint32_t id) {
    bool sound = false, led = false;
    char why[96];
    if (hub_identify(&sound, &led, why, sizeof(why))) { send_err(fd, id, why); return; }
    char buf[96];
    const int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"sound\":%s,\"led\":%s}}",
                           id, sound ? "true" : "false", led ? "true" : "false");
    ws_server_reply(fd, buf, n);
}

// ── diag.tasks ───────────────────────────────────
// Every task with its CPU share since the previous call, core, priority and
// stack headroom -- the Diag page's answer to "what is core 0 doing".
static void cmd_diag_tasks(int fd, uint32_t id) {
    constexpr size_t kRows = 48;
    auto* rows = static_cast<SysTaskRow*>(heap_caps_malloc(sizeof(SysTaskRow) * kRows, MALLOC_CAP_SPIRAM));
    if (!rows) { send_err(fd, id, "oom"); return; }
    const size_t n = sys_tasks_snapshot(rows, kRows);
    JsonDocument doc;
    doc["id"] = id;
    doc["ok"] = true;
    JsonObject d = doc["data"].to<JsonObject>();
    d["cores"] = portNUM_PROCESSORS;
    JsonArray arr = d["tasks"].to<JsonArray>();
    for (size_t i = 0; i < n; i++) {
        JsonObject t = arr.add<JsonObject>();
        t["name"] = rows[i].name;   // char[]: copied
        t["core"] = rows[i].core;
        t["cpu"]  = rows[i].cpu_pct;
        t["prio"] = rows[i].prio;
        t["stack_free"] = rows[i].stack_free;
    }
    heap_caps_free(rows);
    constexpr size_t CAP = 4096;
    char* buf = (char*)heap_caps_malloc(CAP, MALLOC_CAP_SPIRAM);
    if (!buf) { send_err(fd, id, "oom"); return; }
    const size_t len = serializeJson(doc, buf, CAP);
    if (len == 0 || len >= CAP) { heap_caps_free(buf); send_err(fd, id, "too large"); return; }
    ws_server_reply(fd, buf, len);
    heap_caps_free(buf);
}

// ── net.map.* ─────────────────────────────────────
// Network map (spec 2026-10-12 §4): start a scan; read the scan state and the
// last map. The map can be ~15 KB, so get's reply is sized to it, no fixed cap.
static void cmd_net_map_scan(int fd, uint32_t id) {
    if (const char* err = esp_zb_netmap_start()) { send_err(fd, id, err); return; }
    char buf[80];
    const int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"started\":true}}", id);
    ws_server_reply(fd, buf, n);
}

// {"id":..,"ok":true,"data":<data>} around `data`, a PSRAM buffer of `n` bytes that this frees.
static void reply_map(int fd, uint32_t id, char* data, size_t n) {
    const size_t cap = n + 48;
    char* env = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM));
    if (!env) { heap_caps_free(data); send_err(fd, id, "oom"); return; }
    const int h = snprintf(env, cap, "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":", id);
    std::memcpy(env + h, data, n);
    env[h + n] = '}';
    ws_server_reply(fd, env, h + n + 1);
    heap_caps_free(env);
    heap_caps_free(data);
}

static void cmd_net_map_get(int fd, uint32_t id) {
    size_t n = 0;
    char* data = esp_zb_netmap_get_json(&n);
    if (!data) { send_err(fd, id, "oom"); return; }
    reply_map(fd, id, data, n);
}

// net.map.passive (R8): the map drawn from what the hub already holds -- its neighbour and routing tables, route records
// and the frames it heard -- with nothing sent on the air; the reply is the `map` object alone (links may carry rssi and
// age_s). Not inlined, like cmd_device_list_page: its locals would otherwise grow every command's frame in
// dispatch_envelope (see the note there). No stack yet answers not_ready; a stack whose lock is not free in time, busy.
__attribute__((noinline)) static void cmd_net_map_passive(int fd, uint32_t id) {
    size_t n = 0;
    bool busy = false;
    char* data = esp_zb_netmap_passive_json(&n, &busy);
    if (!data) {
        send_err(fd, id, busy ? "the Zigbee stack is busy; try again"
                         : esp_zigbee_backend_network_up() ? "oom" : "not_ready");
        return;
    }
    reply_map(fd, id, data, n);
}

// Map events reach local browsers only: push_event() would also feed the cloud
// relay, and v1 keeps the map off the cloud (spec §4.3). Runs on the scan task.
static void on_netmap_event(const char* event, const char* data, size_t len) {
    if (ws_server_client_count() == 0) return;
    const size_t cap = len + std::strlen(event) + 32;   // {"event":"","data":} + NUL
    char* env = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!env) return;
    const size_t n = ws_event_envelope_build(env, cap, event, data, len);
    if (n) ws_server_broadcast(env, n);
    heap_caps_free(env);
}

static void cmd_status(int fd, uint32_t id) {
    JsonDocument doc;
    doc["id"] = id;
    doc["ok"] = true;
    JsonObject d = doc["data"].to<JsonObject>();
    // Same builder as REST /api/status (full sys_diag set + network, MQTT,
    // auth and `sku`). This used to emit the diagnostics only, so the
    // Settings page showed every toggle off and the MQTT fields blank.
    api_status_fill(d);
    // Same size as the REST reply (api_status.cpp). serializeJson truncates
    // rather than failing, and a truncated reply is invalid JSON that the
    // page silently drops -- so refuse loudly instead.
    constexpr size_t CAP = 4096;   // as GET /api/status (api_status.cpp)
    char* buf = (char*)heap_caps_malloc(CAP, MALLOC_CAP_SPIRAM);
    if (!buf) { send_err(fd, id, "oom"); return; }
    size_t n = serializeJson(doc, buf, CAP);
    if (n == 0 || n >= CAP) {
        ESP_LOGE(TAG, "status.get overflow: %u B needed", (unsigned)measureJson(doc));
        heap_caps_free(buf);
        send_err(fd, id, "status too large");
        return;
    }
    ws_server_reply(fd, buf, n);
    heap_caps_free(buf);
}

// ── settings.set / token.rotate / diagnostics.unhandled ───────────────
// Thin WS wrappers over the shared api_system logic (same as the REST path).
static void cmd_settings_set(int fd, uint32_t id, JsonDocument& doc) {
    // Switching on the lists that are not confirmed yet (IKEA, LEDVANCE; R10) is for the hub's own page: the cloud link is told local_only.
    if (fd == REMOTE_VIRTUAL_FD && !doc["args"]["ota_extra_feeds"].isNull()) { send_err(fd, id, "local_only"); return; }
    char args[512];
    size_t n = serializeJson(doc["args"], args, sizeof(args));
    bool ok = (n > 0 && n < sizeof(args)) && system_apply_settings(args, n);
    reply_ok_or_err(fd, id, ok, "bad settings");
}

static void cmd_token_rotate(int fd, uint32_t id) {
    char tok[33];
    if (!system_rotate_token(tok, sizeof(tok))) { send_err(fd, id, "nvs"); return; }
    JsonDocument d;
    d["id"] = id; d["ok"] = true; d["data"]["token"] = tok;
    char buf[96];
    size_t n = serializeJson(d, buf, sizeof(buf));
    ws_server_reply(fd, buf, n);
}

static void reply_data(int fd, uint32_t id, JsonVariantConst data);

static void cmd_diagnostics_unhandled(int fd, uint32_t id) {
    JsonDocument data;
    system_diagnostics_fill(data.to<JsonObject>());
    reply_data(fd, id, data);
}

// ── group.* ───────────────────────────────────────────────────────────
// Payloads nest under "group"/"groups" so they don't collide with the
// envelope's own "id"/"ok" keys (group records carry their own "id").
// Envelope + data, sized to fit (review F10, F30: fixed reply buffers cut a
// 16-member group and the diagnostics list off mid-JSON).
static void reply_data(int fd, uint32_t id, JsonVariantConst data) {
    // PSRAM pools: `data` is copied in, and the largest (alarm.get with the largest config) runs to tens of KB.
    JsonDocument env(psram_json()); env["id"] = id; env["ok"] = true; env["data"] = data;
    if (env.overflowed()) { send_err(fd, id, "oom"); return; }   // a cut copy is not the answer
    const size_t cap = measureJson(env) + 1;
    char* buf = (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (buf) ws_server_reply(fd, buf, serializeJson(env, buf, cap));
    else send_err(fd, id, "oom");
    heap_caps_free(buf);
}

static void cmd_group_list(int fd, uint32_t id) {
    char* tmp = (char*)heap_caps_malloc(GRP_LIST_JSON_MAX, MALLOC_CAP_SPIRAM);   // PSRAM, not internal BSS
    const size_t tn = tmp ? group_list_json(tmp, GRP_LIST_JSON_MAX) : 0;
    JsonDocument inner;
    if (!tn || deserializeJson(inner, tmp, tn)) { heap_caps_free(tmp); send_err(fd, id, "group list unavailable"); return; }
    heap_caps_free(tmp);
    reply_data(fd, id, inner);
}

static void cmd_group_create(int fd, uint32_t id, JsonDocument& doc) {
    char args[1024]; size_t an = serializeJson(doc["args"], args, sizeof(args));
    char rsp[GRP_JSON_MAX]; size_t rn = 0;
    if (!group_create(args, an, rsp, sizeof(rsp), &rn)) { send_err(fd, id, "create failed"); return; }
    JsonDocument inner; deserializeJson(inner, rsp, rn);
    reply_data(fd, id, inner);
    ws_push("group.added", inner);
}
static void cmd_group_get(int fd, uint32_t id, JsonDocument& doc) {
    char args[256]; size_t an = serializeJson(doc["args"], args, sizeof(args));
    char rsp[GRP_JSON_MAX]; size_t rn = 0;
    if (!group_get(args, an, rsp, sizeof(rsp), &rn)) { send_err(fd, id, "no such group"); return; }
    JsonDocument inner; deserializeJson(inner, rsp, rn);
    reply_data(fd, id, inner);
}
static void cmd_group_update(int fd, uint32_t id, JsonDocument& doc) {
    char args[1024]; size_t an = serializeJson(doc["args"], args, sizeof(args));
    char rsp[GRP_JSON_MAX]; size_t rn = 0;
    if (!group_update(args, an, rsp, sizeof(rsp), &rn)) { send_err(fd, id, "no such group"); return; }
    JsonDocument inner; deserializeJson(inner, rsp, rn);
    reply_data(fd, id, inner);
    ws_push("group.updated", inner);
}
static void cmd_group_delete(int fd, uint32_t id, JsonDocument& doc) {
    char args[256]; size_t an = serializeJson(doc["args"], args, sizeof(args));
    bool ok = group_delete_req(args, an);
    reply_ok_or_err(fd, id, ok, "delete failed");
    if (ok) { JsonDocument p; p["id"] = doc["args"]["id"] | (int)0; ws_push("group.deleted", p); }
}
static void cmd_group_cmd(int fd, uint32_t id, JsonDocument& doc) {
    char args[512]; size_t an = serializeJson(doc["args"], args, sizeof(args));
    char rsp[128]; size_t rn = group_cmd(args, an, rsp, sizeof(rsp));
    JsonDocument inner; deserializeJson(inner, rsp, rn);
    if (const char* err = inner["err"]) { send_err(fd, id, err); return; }   // refused, nothing sent
    JsonDocument env; env["id"] = id; env["ok"] = inner["ok"];
    env["sent"] = inner["sent"]; env["failed"] = inner["failed"];
    char buf[192]; size_t n = serializeJson(env, buf, sizeof(buf)); ws_server_reply(fd, buf, n);
}

// ── net.* (and the wifi.* compatibility aliases) ──────────────────────
// This build is Ethernet-only. `net.status` is the wired-native command;
// `wifi.status` and `wifi.scan` stay registered and answer honestly so the
// shared www-spa keeps working unmodified, and the two write commands are
// refused rather than silently ignored. See api_net.cpp for the REST twins
// of exactly these payloads -- keep the two in step.
static void cmd_net_status(int fd, uint32_t id) {
    NetStatus st{}; eth_get_status(&st);
    JsonDocument d; d["id"] = id; d["ok"] = true;
    JsonObject da = d["data"].to<JsonObject>();
    da["transport"]  = "ethernet";
    da["link_up"]    = st.link_up;
    da["has_ip"]     = st.has_ip;
    da["ip"]         = st.ip;
    da["netmask"]    = st.netmask;
    da["gateway"]    = st.gw;
    da["mac"]        = st.mac;
    da["speed_mbps"] = st.speed_mbps;
    da["duplex"]     = st.duplex_full ? "full" : "half";
    da["hostname"]   = net_discovery_hostname();
    char buf[448]; size_t n = serializeJson(d, buf, sizeof(buf)); ws_server_reply(fd, buf, n);
}
#ifdef CONFIG_ZHAC_WIFI_HOSTED
// Wi-Fi test variant: the four commands the shared SPA's WiFi card already
// sends, answered by the ESP-Hosted station (components/wifi_hosted). mode is
// "sta" when joined, "off" otherwise -- never "ap", there is no AP here. SSIDs
// go through JsonWriter: a neighbour's network name is arbitrary bytes, and one
// invalid UTF-8 sequence in a text frame makes the browser drop the socket.
static void cmd_wifi_status(int fd, uint32_t id) {
    WifiStatus w{}; wifi_hosted_status(&w);
    char buf[384];
    JsonWriter j(buf, sizeof(buf));
    j.fmt("{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"mode\":\"%s\",\"ready\":%s,\"ssid\":\"",
          id, w.connected ? "sta" : "off", w.ready ? "true" : "false")
     .str(w.ssid, sizeof(w.ssid))
     .fmt("\",\"ip\":\"%s\",\"rssi\":%d,\"sta_configured\":%s,\"sta_connected\":%s,\"sta_ssid\":\"",
          w.ip, w.rssi, w.configured ? "true" : "false", w.connected ? "true" : "false")
     .str(w.ssid, sizeof(w.ssid))
     .fmt("\",\"sta_ip\":\"%s\",\"sta_rssi\":%d,\"ap_ssid\":\"\"}}", w.ip, w.rssi);
    const size_t n = j.finish();
    if (n) ws_server_reply(fd, buf, n); else send_err(fd, id, "reply too large");
}
static void cmd_wifi_scan(int fd, uint32_t id) {
    constexpr size_t kMax = 20;
    WifiAp aps[kMax];
    const int n = wifi_hosted_scan(aps, kMax);
    if (n < 0) { send_err(fd, id, "wifi not ready: the co-processor did not answer"); return; }
    char* buf = static_cast<char*>(heap_caps_malloc(2048, MALLOC_CAP_SPIRAM));
    if (!buf) { send_err(fd, id, "out of memory"); return; }
    JsonWriter j(buf, 2048);
    j.fmt("{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"networks\":[", id);
    for (int i = 0; i < n; i++) {
        j.raw(i ? ",{\"ssid\":\"" : "{\"ssid\":\"").str(aps[i].ssid, sizeof(aps[i].ssid))
         .fmt("\",\"rssi\":%d,\"auth\":\"%s\"}", aps[i].rssi, aps[i].open ? "open" : "wpa");
    }
    j.raw("]}}");
    const size_t len = j.finish();
    if (len) ws_server_reply(fd, buf, len); else send_err(fd, id, "reply too large");
    heap_caps_free(buf);
}
static void cmd_wifi_connect(int fd, uint32_t id, JsonDocument& doc) {
    const char* ssid = doc["args"]["ssid"] | (const char*)"";
    const char* pass = doc["args"]["pass"] | (const char*)"";
    if (!ssid[0]) { send_err(fd, id, "ssid required"); return; }
    if (!wifi_hosted_connect(ssid, pass)) {
        send_err(fd, id, "not saved: SSID is 1-32 bytes, password at most 64");
        return;
    }
    char buf[48]; int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true}", id);
    ws_server_reply(fd, buf, (size_t)n);
}
static void cmd_wifi_disconnect(int fd, uint32_t id) {
    wifi_hosted_connect("", "");   // forget; no reboot, Ethernet carries on
    char buf[48]; int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true}", id);
    ws_server_reply(fd, buf, (size_t)n);
}
#else
static void cmd_wifi_status(int fd, uint32_t id) {
    NetStatus st{}; eth_get_status(&st);
    JsonDocument d; d["id"] = id; d["ok"] = true;
    JsonObject da = d["data"].to<JsonObject>();
    da["mode"] = "eth";
    da["ssid"] = "";
    da["ip"] = st.ip; da["rssi"] = 0;
    da["sta_configured"] = st.link_up; da["sta_connected"] = st.has_ip;
    da["sta_ssid"] = ""; da["ap_ssid"] = "";
    char buf[384]; size_t n = serializeJson(d, buf, sizeof(buf)); ws_server_reply(fd, buf, n);
}
static void cmd_wifi_scan(int fd, uint32_t id) {
    // Always empty rather than an error: a SPA that scans on page load should
    // render "no networks", not an error toast, on a box with no radio.
    JsonDocument d; d["id"] = id; d["ok"] = true;
    d["data"]["networks"].to<JsonArray>();
    char buf[128]; size_t n = serializeJson(d, buf, sizeof(buf)); ws_server_reply(fd, buf, n);
}
static void cmd_wifi_unsupported(int fd, uint32_t id) {
    send_err(fd, id, "wifi unsupported: zhac-wired-core is Ethernet-only");
}
#endif

// ── logs.get ──────────────────────────────────────────────────────────
// Envelope built by splicing log_ring_to_json's {"logs":[...]} after the
// {id,ok} prefix — avoids a multi-KB JsonDocument on the internal heap.
static void cmd_logs_get(int fd, uint32_t id) {
    constexpr size_t CAP = 32768;
    char* tmp = (char*)heap_caps_malloc(CAP,      MALLOC_CAP_SPIRAM);
    char* buf = (char*)heap_caps_malloc(CAP + 64, MALLOC_CAP_SPIRAM);
    if (!tmp || !buf) { heap_caps_free(tmp); heap_caps_free(buf); send_err(fd, id, "oom"); return; }
    size_t tn = log_ring_to_json(tmp, CAP);          // {"logs":[...]}
    int n;
    if (tn >= 2)
        n = snprintf(buf, CAP + 64, "{\"id\":%u,\"ok\":true,\"data\":%.*s}",
                     (unsigned)id, (int)tn, tmp);
    else
        n = snprintf(buf, CAP + 64, "{\"id\":%u,\"ok\":true,\"data\":{\"logs\":[]}}", (unsigned)id);
    ws_server_reply(fd, buf, (size_t)n);
    heap_caps_free(tmp); heap_caps_free(buf);
}

// Parse "0x001234567890ABCD" or bare hex → uint64_t. 0 on bad input.
static uint64_t parse_ieee(const char* s) {
    if (!s) return 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    return (uint64_t)strtoull(s, nullptr, 16);
}

// Send a `{id,ok,...}` reply with a single boolean status; on
// failure, attach an `err` string for the SPA toast.
static void reply_ok_or_err(int fd, uint32_t id, bool ok, const char* err) {
    if (!ok) { send_err(fd, id, err ? err : "failed"); return; }
    char buf[64];
    const int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true}", id);
    ws_server_reply(fd, buf, n);
}

// A set taken but not done (DEVCMD_QUEUED: a Shelly RPC setting the hub sends in the background; W6-B fix round 4).
static void reply_queued(int fd, uint32_t id) {
    char buf[80];
    const int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"status\":\"queued\"}}", id);
    ws_server_reply(fd, buf, n);
}

// The reply to `auth`, at both auth sites: the API version in `data` (R5). A hub from before this reply sends a bare
// ok; a client that gets no version assumes 1.0.
static void reply_auth_ok(int fd, uint32_t id) {
    char buf[96];
    const int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"api_version\":\"" ZHAC_API_VERSION "\"}}", id);
    ws_server_reply(fd, buf, n);
}

// ── device.reinterview ────────────────────────────────────────────────
//
// SPA action: the interview again, then the device is configured again by
// the definition it has now, and the values it no longer has are forgotten
// (esp_zb_interview.cpp zb_interview_trigger). Use when a definition
// changed after the device was paired.
static void cmd_device_reinterview(int fd, uint32_t id, JsonDocument& doc) {
    const char* ieee_s = doc["args"]["ieee"] | (const char*)nullptr;
    if (!ieee_s || !ieee_s[0]) { send_err(fd, id, "missing ieee"); return; }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }
    const bool ok = zigbee_interview_trigger(ieee);
    reply_ok_or_err(fd, id, ok, "unknown or sleepy");
}

// ── device.configure ──────────────────────────────────────────────────
//
// Skips the interview and re-runs ONLY the configure pipeline (bindings
// + reports + config_steps). Faster than reinterview when the device's
// (model_id, manufacturer_name) are already cached. Useful right after
// a firmware update that added new `config_steps` for an existing
// paired device. Queued to the configure worker, never run on this task
// (api_devices.cpp device_configure_request): the reply means "started",
// and the outcome shows in the device's configure state.
static void cmd_device_configure(int fd, uint32_t id, JsonDocument& doc) {
    const char* ieee_s = doc["args"]["ieee"] | (const char*)nullptr;
    if (!ieee_s) { send_err(fd, id, "missing ieee"); return; }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }
    reply_ok_or_err(fd, id, device_configure_request(ieee), "device unknown or never interviewed");
}

// ── device.list ──────────────────────────────────────────────────────
//
// Device summaries — metadata only; the SPA pulls attrs via device.get
// when the user opens a row. Two reply shapes, identical rows:
//   * local SPA: the whole list as one bare array in pool order, built as
//     a document in PSRAM and sent in one buffer sized to it: the old fixed
//     8 KB buffer silently dropped every device past ~22 (the pool holds
//     200), and strings from the radio pasted in with %s let one quote or
//     control byte break the whole list (review F30).
//   * cloud (REMOTE_VIRTUAL_FD), or any caller that passes `cursor`: one
//     page {"items":[...],"next_cursor":"0x…"} of at most 8 KB, in IEEE
//     order (devlist_page.h). The cloud link carries 8 KB per frame
//     (remote_client) and the cloud's reconcile follows next_cursor,
//     which is left out on the last page.

// One row. Friendly labels come from the matched definition ("Tuya" /
// "TS0203"), falling back to the device's own Basic strings when no def
// matches. The SPA's device table reads `vendor`, NOT `manufacturer` —
// omitting it left the Manufacturer column showing "—" for every device
// even though the raw string was right there in the row. `manufacturer`
// stays as the raw Basic 0x0004 value, which the detail tab reads. Same
// contract as hap_json's device_list encoder. Strings are JSON-escaped
// (devlist_row): one `"` in a device name used to make the whole list
// invalid, and the cloud's reconcile then stored no device at all.
// Returns snprintf's length: <= 0 or >= cap means the row did not fit.
static int format_device_row(const ZapDevice& d, bool first, char* row, size_t cap) {
    char vendor_buf[kDeviceLabelCap] = {};
    char model_buf[kDeviceLabelCap]  = {};
    zhac_adapter_resolve_labels(d.model_id, d.manufacturer_name,
                                vendor_buf, sizeof(vendor_buf),
                                model_buf,  sizeof(model_buf), d.ieee_addr);
    const char* vendor_out = vendor_buf[0] ? vendor_buf : d.manufacturer_name;
    const char* model_out   = model_buf[0]  ? model_buf  : d.model_id;
    return devlist_row({d.ieee_addr, d.nwk_addr, d.friendly_name, model_out,
                        d.manufacturer_name, vendor_out, d.model_id, model_buf[0] != 0,
                        (int64_t)d.last_seen, d.link_quality, d.battery_pct,
                        d.endpoint_count},
                       first, row, cap);
}

// One cloud page: the devices after IEEE `after` (0 = the first page). Not inlined: once the compiler pulled this 1.3 KB
// frame into dispatch_envelope (R4 grew cmd_device_get and tipped its inlining budget), every command's stack grew by
// 576 B (-fstack-usage: 864 -> 1440).
__attribute__((noinline)) static void cmd_device_list_page(int fd, uint32_t id, uint64_t after) {
    constexpr size_t kCap  = 8 * 1024;   // remote_client's per-frame cap
    constexpr size_t kTail = 48;         // `],"next_cursor":"0x0123456789ABCDEF"}}`
    char* buf = (char*)heap_caps_malloc(kCap, MALLOC_CAP_SPIRAM);
    if (!buf) { send_err(fd, id, "oom"); return; }
    int pos = snprintf(buf, kCap,
                       "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"items\":[", id);
    bool first = true, more = false;
    uint64_t last = after;
    int skipped = 0;

    zigbee_pool_lock();
    ZapDevice* pool = pool_all();
    const uint16_t cnt = pool_count();
    for (;;) {
        const int i = devlist_next(cnt, last,
            [pool](size_t k) { return pool[k].ieee_addr; },
            [pool](size_t k) { return !zap_dev_is_removed(&pool[k]); });
        if (i < 0) break;
        char row[kDevlistRowCap];
        const int rn = format_device_row(pool[i], first, row, sizeof(row));
        if (rn <= 0 || rn >= (int)sizeof(row)) {   // bounded fields make this unreachable;
            skipped++;                             // step past it rather than re-send the
            last = pool[i].ieee_addr;              // same cursor forever
            continue;
        }
        if ((size_t)(pos + rn) + kTail >= kCap) { more = true; break; }
        std::memcpy(buf + pos, row, rn);
        pos += rn;
        first = false;
        last = pool[i].ieee_addr;
    }
    zigbee_pool_unlock();
    if (skipped) ESP_LOGW(TAG, "device.list: %d row(s) did not fit and were skipped", skipped);

    pos += more ? snprintf(buf + pos, kCap - pos,
                           "],\"next_cursor\":\"0x%016" PRIX64 "\"}}", last)
                : snprintf(buf + pos, kCap - pos, "]}}");
    ws_server_reply(fd, buf, pos);
    heap_caps_free(buf);
}

static void cmd_device_list(int fd, uint32_t id, JsonDocument& doc) {
    const char* cursor = doc["args"]["cursor"] | (const char*)nullptr;
    if (fd == REMOTE_VIRTUAL_FD || cursor) {
        cmd_device_list_page(fd, id, cursor ? parse_ieee(cursor) : 0);
        return;
    }

    // char* (not const char*) makes ArduinoJson copy a string; the pool rows
    // and the label buffers below do not outlive this loop.
    auto copy = [](const char* s) { return const_cast<char*>(s); };
    JsonDocument env(psram_json());
    env["id"] = id;
    env["ok"] = true;
    JsonArray rows = env["data"].to<JsonArray>();

    zigbee_pool_lock();
    ZapDevice* pool = pool_all();
    const uint16_t cnt = pool_count();
    for (uint16_t i = 0; i < cnt; i++) {
        const ZapDevice& d = pool[i];
        if (zap_dev_is_removed(&d)) continue;
        // Friendly labels from the matched definition ("Tuya" / "TS0203"),
        // falling back to the device's own Basic strings when no def matches.
        // The SPA's device table reads `vendor`, NOT `manufacturer`;
        // `manufacturer` stays the raw Basic 0x0004 value, which the detail
        // tab reads. Same contract as hap_json's device_list encoder.
        char vendor_buf[kDeviceLabelCap] = {};
        char model_buf[kDeviceLabelCap]  = {};
        zhac_adapter_resolve_labels(d.model_id, d.manufacturer_name,
                                    vendor_buf, sizeof(vendor_buf),
                                    model_buf,  sizeof(model_buf), d.ieee_addr);
        char ieee[24];
        snprintf(ieee, sizeof(ieee), "0x%016" PRIX64, d.ieee_addr);
        JsonObject o = rows.add<JsonObject>();
        o["ieee"]         = copy(ieee);
        o["nwk"]          = d.nwk_addr;
        o["friendly"]     = copy(d.friendly_name);
        o["name"]         = copy(d.friendly_name);
        o["model"]        = copy(model_buf[0] ? model_buf : d.model_id);
        o["manufacturer"] = copy(d.manufacturer_name);
        o["vendor"]       = copy(vendor_buf[0] ? vendor_buf : d.manufacturer_name);
        o["model_id"]     = copy(d.model_id);
        o["known"]        = model_buf[0] != '\0';
        o["last_seen"]    = (int64_t)d.last_seen;
        if (zhac_adapter_device_offline(d.ieee_addr)) o["offline"] = true;   // meter lock is a leaf: safe here
        o["lqi"]          = d.link_quality;
        o["battery"]      = d.battery_pct;
        o["ep_count"]     = d.endpoint_count;
        if (d.protocol == PROTO_LOCAL) o["local"] = true;   // Hub I/O, Alarm, Hub Sound: UIs hide the Zigbee buttons
        else if (const uint8_t weak = esp_zb_linkstat_flags(d.ieee_addr)) link_add_weak(o, weak);   // R8: only when there is one
    }
    zigbee_pool_unlock();

    const size_t cap = measureJson(env) + 1;
    char* buf = env.overflowed() ? nullptr : (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!buf) { send_err(fd, id, "oom"); return; }
    ws_server_reply(fd, buf, serializeJson(env, buf, cap));
    heap_caps_free(buf);
}

// ── device.get ───────────────────────────────────────────────────────
//
// How well the hub supports the device (R4): `support` (zhac_support_name), `support_gaps`, `interview` and
// `app_version`, worked out now from `snap`, a copy of the pool record, and kept nowhere. `dps` is a bitmap of the
// Tuya datapoints the shadow holds as dp_<n> (bit n of byte n / 8). Call it with the pool lock RELEASED: the
// classifier's synth may refill from the pool. The caller leaves hub-local devices out (no definition, so they
// would read "Not supported yet"). The gap and log arrays are ~600 B of the 12 KB the httpd and relay tasks have.
static void support_fields(JsonObject D, const ZapDevice& snap, const uint8_t* dps) {
    zhac_support_gap_t gaps[ZHAC_SUPPORT_GAPS_MAX];
    size_t ng = 0;
    D["support"] = zhac_support_name(zhac_adapter_support(&snap, gaps, &ng));
    JsonArray G = D["support_gaps"].to<JsonArray>();
    for (size_t i = 0; i < ng; i++) {
        const zhac_support_gap_t& g = gaps[i];
        JsonObject o = G.add<JsonObject>();
        o["reason"] = zhac_gap_reason_name(g.reason);
        switch (g.reason) {
            case ZHAC_GAP_UNMAPPED_CLUSTER:
            case ZHAC_GAP_MFR_CLUSTER:
            case ZHAC_GAP_SYNTH_LIMIT:
                o["ep"] = g.ep;
                o["cluster"] = g.cluster;
                break;
            case ZHAC_GAP_OUTPUT_CLUSTERS: {
                o["ep"] = g.ep;
                JsonArray c = o["clusters"].to<JsonArray>();
                for (uint16_t k = 0; k < g.count && k < ZAP_CLUSTERS_PER_EP; k++) c.add(g.clusters[k]);
                break;
            }
            case ZHAC_GAP_MORE: o["count"] = g.count; break;
            default: break;   // interview_incomplete: the reason alone
        }
    }
    // The Tuya datapoints no definition decodes (the shadow's dp_<n> keys), ascending.
    // ponytail: an unmapped DP inside a frame that also carries mapped DPs is still not seen; the upgrade path is
    // per-DP consumption tracking in the dispatch.
    JsonArray ids;
    for (int n = 0; n < 256; n++) {
        if (!(dps[n >> 3] & (1u << (n & 7)))) continue;
        if (ids.isNull()) {
            JsonObject o = G.add<JsonObject>();
            o["reason"] = zhac_gap_reason_name(ZHAC_GAP_TUYA_DP);
            ids = o["dps"].to<JsonArray>();
        }
        ids.add(n);
    }
    // Frames no converter took, first seen first. `id` and `mfr` only when the frame held them.
    ZbDevUnhandled log[ZB_DIAG_DEVICE_MAX];
    const uint16_t nl = zb_diag_device_snapshot(snap.ieee_addr, log, ZB_DIAG_DEVICE_MAX);
    for (uint16_t i = 0; i < nl; i++) {
        JsonObject o = G.add<JsonObject>();
        o["reason"]  = zhac_gap_reason_name(ZHAC_GAP_UNHANDLED);
        o["cluster"] = log[i].cluster_id;
        o["kind"]    = log[i].f.is_cmd ? "cmd" : "attr";
        if (log[i].f.has_id)  o["id"]  = log[i].f.id;
        if (log[i].f.has_mfr) o["mfr"] = log[i].f.mfr;
        o["count"]   = log[i].count;
    }
    static const char* const kInterview[] = {"none", "topology_ready", "identity_pending", "identity_ready", "failed"};
    if (snap.interview_state < sizeof(kInterview) / sizeof(kInterview[0])) D["interview"] = kInterview[snap.interview_state];
    const int app_version = zhac_adapter_app_version(snap.ieee_addr);
    if (app_version >= 0) D["app_version"] = app_version;
}

// What the hub knows of a Zigbee device's link (R8): `link`, left out when it holds nothing for the device. The signal keys
// (rssi, rssi_avg, lqi, heard_s) only once a frame came in since boot -- and a frame's RSSI is the last radio hop's, so for
// a device that is not `direct` it describes its relay's link. `direct` is there once a poll of the stack's tables ran (true:
// a neighbour of the hub; false: no table says so); last_hop (the short address of the last relay, 0 = the hub) only when a
// table gave it: a neighbour, or a route record. The counters are the sums of the last 24 hours:
// `deliveries` = every send the stack confirmed or gave up on, `failed` the ones it gave up on, so failed / deliveries is
// the share the weak-link flag tests. `weak` is always there, empty when nothing is. Not inlined: its LinkView would grow
// cmd_device_get's frame, and that function is the one whose inlining into dispatch_envelope cost every command 576 B (see
// cmd_device_list_page).
__attribute__((noinline))
static void link_fields(JsonObject D, uint64_t ieee) {
    LinkView v;
    if (!esp_zb_linkstat_get(ieee, &v)) return;
    JsonObject L = D["link"].to<JsonObject>();
    if (v.have_rx) {
        L["rssi"]     = v.rssi;
        L["rssi_avg"] = v.rssi_avg;
        L["lqi"]      = v.lqi;
        L["heard_s"]  = v.heard_s;
    }
    if (v.polled)    L["direct"]   = v.direct;
    if (v.hop_known) L["last_hop"] = v.last_hop;
    L["route_changes"] = v.s.route;
    L["deliveries"]    = v.s.ok + v.s.fail;
    L["failed"]        = v.s.fail;
    L["rejoins"]       = v.s.rejoin;
    link_add_weak(L, v.flags);
}

// What the hub knows of a device's firmware (R10, ota_json.h): device.get's `ota`, and device.ota.get's answer (the same,
// with the engine's session). LAN only: remote_allow.cpp lists none of the device.ota.* commands. Not inlined: the table
// entry (about 330 B) and the session would otherwise grow every command's frame in dispatch_envelope (see
// cmd_device_list_page).
__attribute__((noinline))
static void ota_fields(JsonObject D, uint64_t ieee, bool with_session) {
    OtaInfo info;
    const bool known = ota_info_get(ieee, &info);
    const devota::Session ses = device_ota_session();
    otajson::fill(D, known ? &info : nullptr, ses, static_cast<uint32_t>(esp_timer_get_time() / 1000000), with_session);
}

// Full per-device snapshot for the DeviceDetail page. Includes
// endpoints, clusters, shadow attrs, and (when a def matches) exposes
// — same shape the SPA expects from net-core's `device.get` so the
// existing UI components render unchanged. R4 adds `clusters_out`, `secret_keys` and, for a Zigbee device,
// the support fields (support_fields above), `link` when the hub holds statistics for it (link_fields) and, for a Zigbee
// device, `ota` (ota_fields).
static void cmd_device_get(int fd, uint32_t id, JsonDocument& doc) {
    const char* ieee_s = doc["args"]["ieee"] | (const char*)nullptr;
    if (!ieee_s) { send_err(fd, id, "missing ieee"); return; }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }

    zigbee_pool_lock();
    ZapDevice* dev = pool_find_by_ieee(ieee);
    if (!dev) {
        zigbee_pool_unlock();
        send_err(fd, id, "device not found");
        return;
    }

    // PSRAM pools: a device may hold 255 keys with texts of up to 95 bytes, ~40 KB of JSON.
    JsonDocument out(psram_json());
    out["id"]          = id;
    out["ok"]          = true;
    JsonObject D       = out["data"].to<JsonObject>();
    char ieee_buf[20];
    snprintf(ieee_buf, sizeof(ieee_buf), "0x%016" PRIX64, dev->ieee_addr);
    D["ieee"]        = ieee_buf;
    D["nwk"]         = dev->nwk_addr;
    D["friendly"]    = dev->friendly_name;
    D["name"]        = dev->friendly_name;    // net-core SPA prefers `name`
    // `manufacturer` / `model_id` are the device's raw Basic strings;
    // `vendor` / `model` are the matched definition's friendly labels with the
    // raw values as fallback. The SPA reads different ones in different views
    // (list: vendor, detail: manufacturer), so both must be present.
    char vendor_buf[kDeviceLabelCap] = {};
    char model_buf[kDeviceLabelCap]  = {};
    zhac_adapter_resolve_labels(dev->model_id, dev->manufacturer_name,
                                vendor_buf, sizeof(vendor_buf),
                                model_buf,  sizeof(model_buf), dev->ieee_addr);
    D["model"]       = model_buf[0] ? (const char*)model_buf
                                    : (const char*)dev->model_id;
    D["vendor"]      = vendor_buf[0] ? (const char*)vendor_buf
                                     : (const char*)dev->manufacturer_name;
    D["manufacturer"]= dev->manufacturer_name;
    D["model_id"]    = dev->model_id;
    D["mfr"]         = dev->manufacturer_code;
    D["power_source"]= dev->power_source;
    D["type"]        = dev->device_type;
    D["last_seen"]   = (int64_t)dev->last_seen;
    if (zhac_adapter_device_offline(dev->ieee_addr)) D["offline"] = true;
    D["lqi"]         = dev->link_quality;
    D["bat_pct"]     = dev->battery_pct;
    D["ep_count"]    = dev->endpoint_count;
    if (dev->protocol == PROTO_LOCAL) D["local"] = true;

    JsonArray eps = D["eps"].to<JsonArray>();
    for (uint8_t i = 0; i < dev->endpoint_count && i < 8; i++) {
        eps.add(dev->endpoints[i]);
    }
    JsonArray cls = D["clusters"].to<JsonArray>();
    JsonArray cls_out = D["clusters_out"].to<JsonArray>();   // rows parallel to eps / clusters: what the endpoint sends
    for (uint8_t i = 0; i < dev->endpoint_count && i < 8; i++) {
        JsonArray row = cls.add<JsonArray>();
        JsonArray row_out = cls_out.add<JsonArray>();
        for (uint8_t j = 0; j < ZAP_CLUSTERS_PER_EP; j++) {
            if (dev->clusters[i][j] != 0) row.add(dev->clusters[i][j]);
            if (dev->clusters_out[i][j] != 0) row_out.add(dev->clusters_out[i][j]);
        }
    }
    const ZapDevice snap = *dev;   // the support fields below are worked out after the unlock

    // Every key the shadow holds (up to 320, 152 B each): a PSRAM copy, not a stack array.
    uint16_t nsa = 0;
    ShadowAttr* sa = device_shadow_copy_attrs(dev->ieee_addr, &nsa);
    shadow_attrs_json(D["attrs"].to<JsonObject>(), dev->ieee_addr, sa, nsa);   // as the REST list (json_text.h)
    // From the same copy: the keys that hold a secret (the page hides their values), and the Tuya datapoints. A key is
    // added as char* so ArduinoJson copies it: `sa` is freed right after (a const char* would be kept by pointer).
    uint8_t dps[32] = {};
    JsonArray secret_keys = D["secret_keys"].to<JsonArray>();
    for (uint16_t j = 0; sa && j < nsa; j++) {
        char* key = sa[j].key;
        const int dp = zhac_adapter_raw_dp_id(key);
        if (zcl_attr_key_is_secret(key)) secret_keys.add(key);
        else if (dp >= 0) dps[dp >> 3] |= static_cast<uint8_t>(1u << (dp & 7));
    }
    free(sa);

    // Snapshot model/manuf strings — exposes builder reads them outside the lock.
    // Sized to exceed ZapDevice::{model_id, manufacturer_name} (~34 B
    // each); 32-byte dest trips -Werror=format-truncation.
    char model_cp[64], manu_cp[64];
    snprintf(model_cp, sizeof(model_cp), "%s", dev->model_id);
    snprintf(manu_cp,  sizeof(manu_cp),  "%s", dev->manufacturer_name);
    const uint64_t ieee_cp = dev->ieee_addr;
    zigbee_pool_unlock();

    if (snap.protocol != PROTO_LOCAL) {   // outside the lock: the synth may refill from the pool
        support_fields(D, snap, dps);
        link_fields(D, snap.ieee_addr);   // R8
        ota_fields(D["ota"].to<JsonObject>(), snap.ieee_addr, false);   // R10
    }

    // "No motion" interval (z2m option occupancy_timeout), only for sensors
    // whose def offers one: the def's default and the interval in force (the
    // user's choice once made via device.options.set, else that default).
    if (const uint16_t occ_def = zhac_adapter_occupancy_timeout_default(model_cp, manu_cp)) {
        DeviceConfig cfg{};
        device_shadow_get_config(ieee_cp, &cfg);   // no entry yet: nothing chosen
        D["occupancy_timeout"]         = device_shadow_occupancy_effective(cfg, occ_def);
        D["occupancy_timeout_default"] = occ_def;
    }
    // "No motion since" (z2m option no_occupancy_since), any motion sensor;
    // 0 = off. The web UI shows it for devices that report occupancy.
    D["no_occupancy_since"] = device_shadow_get_no_occupancy_since(ieee_cp);
    // A light's default fade (z2m option transition): seconds, null = none.
    transition_to_json(D, device_shadow_get_transition_ds(ieee_cp));
    // The on/off gangs that take the hub's timers (on_for / on_in / off_in), for the Timer card.
    if (auto* gangs = static_cast<char(*)[ATTR_KEY_MAX]>(
            heap_caps_malloc(kDeviceTimerMaxGangs * ATTR_KEY_MAX, MALLOC_CAP_SPIRAM))) {
        const size_t ng = device_timer_gangs(ieee_cp, gangs, kDeviceTimerMaxGangs);
        if (ng) {
            JsonArray t = D["timers"].to<JsonArray>();
            for (size_t i = 0; i < ng; i++) t.add(gangs[i]);   // a non-const char[]: copied
        }
        heap_caps_free(gangs);
    }

    // The whole list from PSRAM (round 2026-12-07 C4): a 2 KB stack buffer
    // here dropped any longer one, and the page showed no exposes at all.
    size_t exp_n = 0;
    if (char* exposes_json = zhac_adapter_exposes_json(ieee_cp, model_cp, manu_cp, &exp_n)) {
        // Parse the array string back so ArduinoJson includes it as a
        // JsonArray rather than a quoted string.
        JsonDocument exp_doc(psram_json());
        if (deserializeJson(exp_doc, exposes_json, exp_n) ==
            DeserializationError::Ok) {
            D["exposes"] = exp_doc.as<JsonArray>();
        }
        heap_caps_free(exposes_json);
    }

    // Sized to the document, never a fixed buffer that cuts it (review C2 I2).
    const size_t cap = measureJson(out) + 1;
    char* buf = out.overflowed() ? nullptr : (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!buf) {
        ESP_LOGW(TAG, "device.get 0x%016" PRIX64 ": no memory for %u B", ieee, (unsigned)cap);
        send_err(fd, id, "oom");
        return;
    }
    ws_server_reply(fd, buf, serializeJson(out, buf, cap));
    heap_caps_free(buf);
}

// ── device.rename ────────────────────────────────────────────────────
//
// Sets `friendly_name` in the pool, marks NVS dirty so the next flush
// persists. Empty name is rejected — the SPA enforces a non-empty
// trim, but defend at the boundary too.
static void cmd_device_rename(int fd, uint32_t id, JsonDocument& doc) {
    const char* ieee_s = doc["args"]["ieee"] | (const char*)nullptr;
    const char* name   = doc["args"]["name"] | (const char*)nullptr;
    if (!ieee_s) { send_err(fd, id, "missing ieee"); return; }
    if (!name || !name[0]) { send_err(fd, id, "missing name"); return; }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }
    const DevCmdResult r = device_cmd_rename(ieee, name);   // validates, persists, reloads rules
    reply_ok_or_err(fd, id, r == DEVCMD_OK, device_cmd_result_str(r));
}

// ── device.delete ────────────────────────────────
//
// One contract for every core, owned by device_cmd_remove: soft asks the
// device to leave and tombstones it (hidden from lists, name kept for a
// rejoin); `args.hard = true` also wipes the pool slot, shadow, converter
// caches and the stored row.
static void cmd_device_delete(int fd, uint32_t id, JsonDocument& doc) {
    const char* ieee_s = doc["args"]["ieee"] | (const char*)nullptr;
    const bool  hard   = doc["args"]["hard"] | false;
    if (!ieee_s) { send_err(fd, id, "missing ieee"); return; }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }
    const DevCmdResult r = device_cmd_remove(ieee, hard);
    reply_ok_or_err(fd, id, r == DEVCMD_OK, device_cmd_result_str(r));
}

// ── device.attr.set ──────────────────────────────────────────────────
//
// Values by JSON type, through device_cmd (one message, zhac_adapter_send_message):
//   bool / number / string as such
//   object / array → its JSON text, as a string (z2m composite writes; C10)
// An optional args.transition (seconds, 0..6553.4) is the command's fade (z2m
// `transition`); without it the device's own `transition` option applies.
//
// Mirrors net-core's `api_device_attr_set`. Keys live in the
// PreparedDefinition's `to_zigbee[]` table; unknown keys return
// "no zhc converter".
// Write one attribute through the device's converter. Shared by the WS
// command below and Home Assistant commands arriving over MQTT (ha_glue.cpp).
// On failure `*err` names the reason in the same words the WS reply uses.
bool ws_bridge_attr_set(uint64_t ieee, const char* key, JsonVariantConst v,
                        const char** err, int32_t transition_ds, bool* queued) {
    if (queued) *queued = false;
    const char* e = nullptr;
    const char** err_out = err ? err : &e;
    DevCmdValue val;
    DevCmdText  text;   // an object or array value goes to the converter as its JSON text (C10)
    if (!device_cmd_value_from_json(v, &val, &text)) {
        *err_out = device_cmd_result_str(DEVCMD_BAD_VALUE);
        return false;
    }
    const DevCmdResult r = device_cmd_set_attr_ex(ieee, 0, key, &val, transition_ds);
    if (!device_cmd_accepted(r)) *err_out = device_cmd_result_str(r);
    if (queued) *queued = r == DEVCMD_QUEUED;
    return device_cmd_accepted(r);
}

// args.values {key: value, ...} instead of key / value: ONE set message of several keys (z2m's
// {"gradient": [...], "gradient_style": "linear"}, W6-T2), device_cmd_set_json; the reply is the first failure, naming
// the keys queued all the same (m-g). A queued set (a Shelly RPC setting, W6-B fix round 4) replies
// {"ok":true,"data":{"status":"queued"}}: sent, shown once the device confirms.
static void cmd_device_attr_set(int fd, uint32_t id, JsonDocument& doc) {
    const char* ieee_s = doc["args"]["ieee"] | (const char*)nullptr;
    const char* key    = doc["args"]["key"]  | (const char*)nullptr;
    const JsonVariantConst values = doc["args"]["values"];
    if (!ieee_s || (!key && !values.is<JsonObjectConst>())) { send_err(fd, id, "missing ieee or key"); return; }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }
    int32_t transition_ds;   // args.transition, seconds 0..6553.4; absent or null: the device's option
    if (!transition_arg(doc["args"]["transition"], &transition_ds)) {
        send_err(fd, id, device_cmd_result_str(DEVCMD_BAD_VALUE));
        return;
    }
    if (!key) {
        char queued[96];
        const DevCmdResult r = device_cmd_set_json(ieee, values, transition_ds, queued, sizeof(queued));
        if (r == DEVCMD_QUEUED) { reply_queued(fd, id); return; }
        char err[192];
        std::snprintf(err, sizeof(err), "%s%s%s", device_cmd_result_str(r), queued[0] ? "; queued, will still apply: " : "",
                      queued);
        reply_ok_or_err(fd, id, r == DEVCMD_OK, err);
        return;
    }
    const char* err = nullptr;
    bool queued = false;
    if (ws_bridge_attr_set(ieee, key, doc["args"]["value"], &err, transition_ds, &queued)) {
        if (queued) reply_queued(fd, id);
        else reply_ok_or_err(fd, id, true, nullptr);
    } else {
        send_err(fd, id, err ? err : "failed");
    }
}
// ── device.options.set ────────────────────────────────────────────────
//
// args {ieee, occupancy_timeout?, debounce_ms?, flood_protection?,
// throttle_ms?, no_occupancy_since?, transition?, ota_policy? + ota_start? + ota_end? (LAN only)}. Applied directly to device_shadow +
// merged into the device's stored options (NVS).
// Mirrors net-core's `api_device_options_set` minus the HAP hop.
static void cmd_device_options_set(int fd, uint32_t id, JsonDocument& doc) {
    // The update policy (ota_policy, ota_start, ota_end) lets the hub change a device's firmware by itself, so only the
    // hub's own page sets it: the cloud link, which may set the other options, is told local_only (R10).
    if (fd == REMOTE_VIRTUAL_FD && otapol::policy_keys_present(doc["args"])) { send_err(fd, id, "local_only"); return; }
    const char* ieee_s = doc["args"]["ieee"] | (const char*)nullptr;
    if (!ieee_s) { send_err(fd, id, "missing ieee"); return; }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }

    char args[192];
    size_t n = serializeJson(doc["args"], args, sizeof(args));
    bool ok = (n > 0 && n < sizeof(args)) &&
              device_options_set(ieee, args, n);
    reply_ok_or_err(fd, id, ok, "options apply failed");
}

// ── device.ota.* (R10): update check and policy ──────────────────────
//
// device.ota.get {ieee}: what the hub knows of the device's firmware, the last check, the policy and the engine's
// session (ota_json.h). device.ota.check / device.ota.start {ieee} queue a job for the update worker (ota_feed.cpp) and
// answer ok when it is queued: the page then polls device.ota.get. Errors: no_source, busy, clock_not_set, hub_busy,
// radio_down; for start also no_update and too_many (one transfer at a time). device.ota.policy.set {ieee, policy,
// start?, end?} ("manual" | "auto" with "HH:MM" strings; the hub converts) answers bad_policy or bad_window.
// LAN only: remote_allow.cpp does not list them. Not inlined, like ota_fields: the engine's request has a 522 B device
// record in its frame and these must not add to dispatch_envelope's.
__attribute__((noinline)) static void cmd_device_ota_get(int fd, uint32_t id, JsonDocument& doc) {
    const uint64_t ieee = parse_ieee(doc["args"]["ieee"] | "");
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }
    JsonDocument data(psram_json());
    ota_fields(data.to<JsonObject>(), ieee, true);
    if (data.overflowed()) { send_err(fd, id, "oom"); return; }   // a cut object is not the answer
    reply_data(fd, id, data);
}

__attribute__((noinline)) static void ota_job(int fd, uint32_t id, JsonDocument& doc, Job job) {
    const uint64_t ieee = parse_ieee(doc["args"]["ieee"] | "");
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }
    const char* why = ota_feed_request(job, ieee);
    reply_ok_or_err(fd, id, why == nullptr, why);
}
__attribute__((noinline)) static void cmd_device_ota_check(int fd, uint32_t id, JsonDocument& doc) {
    ota_job(fd, id, doc, Job::Check);
}
__attribute__((noinline)) static void cmd_device_ota_start(int fd, uint32_t id, JsonDocument& doc) {
    ota_job(fd, id, doc, Job::Start);
}

__attribute__((noinline)) static void cmd_device_ota_policy_set(int fd, uint32_t id, JsonDocument& doc) {
    const uint64_t ieee = parse_ieee(doc["args"]["ieee"] | "");
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }
    char opts[96];
    switch (otapol::policy_request(doc["args"], opts, sizeof(opts))) {
    case otapol::PolicyReq::Ok: break;
    case otapol::PolicyReq::BadPolicy: send_err(fd, id, "bad_policy"); return;
    default: send_err(fd, id, "bad_window"); return;
    }
    reply_ok_or_err(fd, id, device_options_set(ieee, opts, strlen(opts)), "options apply failed");
}

// ── Radio jobs: the commands that wait for a device (research 2026-11-18 B2) ──
//
// device.bind and device.groups.add / remove / refresh wait for the device's
// answer: up to 10 s for a bind or a group command, 20 s behind another radio
// operation. On the web server's one task that froze every page and every other
// WebSocket client meanwhile. The web server now checks the request and queues
// it; this worker sends it, one at a time as before, and answers when the device
// did. The worker starts with the first job and ends after a minute without one
// (internal stack, freed when it ends). A full queue answers "busy" at once.
// The cloud relay's commands run where they arrive, as before: its replies go
// out through the link's handle, which the relay's own task tears down on a
// disconnect, so no other task may use it.
// radio-jobs begin (cut out by test/host/radio_jobs)
enum class RadioOp : uint8_t { Bind, Unbind, GroupAdd, GroupRemove, GroupRefresh };
struct RadioJob {
    int      fd;
    uint32_t id;
    RadioOp  op;
    uint8_t  ep;      // bind: the device's source endpoint
    uint16_t nwk;
    uint16_t arg;     // bind: the cluster; group add / remove: the group id
    uint64_t ieee;
    uint64_t coord;   // bind: the coordinator, the binding's destination
};
namespace {
constexpr UBaseType_t kRadioJobDepth = 4;
constexpr uint32_t    kRadioJobStack = 6144;
constexpr TickType_t  kRadioJobIdle  = pdMS_TO_TICKS(60 * 1000);
QueueHandle_t     s_radio_q    = nullptr;
SemaphoreHandle_t s_radio_mtx  = nullptr;
TaskHandle_t      s_radio_task = nullptr;   // under s_radio_mtx
}  // namespace

static void dgm_reply_list(int fd, uint32_t id, uint64_t ieee);

static void radio_job_run(const RadioJob& j) {
    bool ok = false;
    const char* err = "command failed";
    switch (j.op) {
    case RadioOp::Bind:
        ok = zigbee_zdo_bind(j.nwk, j.ieee, j.ep, j.arg, j.coord, /*dst_ep=*/1);
        err = "bind failed";
        break;
    case RadioOp::Unbind:
        ok = zigbee_zdo_unbind(j.nwk, j.ieee, j.ep, j.arg, j.coord, /*dst_ep=*/1);
        err = "unbind failed";
        break;
    case RadioOp::GroupAdd:
    case RadioOp::GroupRemove: {
        const bool remove = j.op == RadioOp::GroupRemove;
        ok = remove ? zigbee_zcl_group_remove(j.nwk, j.ep, j.arg) : zigbee_zcl_group_add(j.nwk, j.ep, j.arg);
        // Mirror only after the radio accepted it, so a failed send cannot leave
        // the UI claiming a membership the device never got.
        if (ok && remove) dgm_remove(j.ieee, j.ep, j.arg);
        if (ok && !remove) dgm_add(j.ieee, j.ep, j.arg);
        break;
    }
    case RadioOp::GroupRefresh: {
        // Read the device's ACTUAL table and reconcile the mirror to it. No
        // answer is NOT "device is in no groups": reconciling to empty would wipe
        // a working configuration because a sleepy device missed its window, so
        // the mirror is left exactly as it was.
        uint16_t gids[DGM_MAX_GIDS];
        uint8_t  count = 0;
        ok = zigbee_zcl_get_group_membership(j.nwk, j.ep, gids, DGM_MAX_GIDS, &count);
        if (ok) dgm_set(j.ieee, j.ep, gids, count);   // that endpoint only: the others keep theirs (review F18)
        err = "device did not answer";
        break;
    }
    }
    // The answer comes seconds after the request: the page may have gone, and
    // its socket's number may now carry another connection (a reload's page
    // request), which must not get a WebSocket frame. The cloud relay (fd < 0)
    // has no socket here.
    if (j.fd >= 0 && !ws_server_fd_is_authed(j.fd)) return;
    if (!ok) send_err(j.fd, j.id, err);
    else if (j.op == RadioOp::Bind || j.op == RadioOp::Unbind) reply_ok_or_err(j.fd, j.id, true, nullptr);
    else dgm_reply_list(j.fd, j.id, j.ieee);
}

static void radio_job_task(void*) {
    RadioJob j;
    for (;;) {
        if (xQueueReceive(s_radio_q, &j, kRadioJobIdle) == pdTRUE) {
            radio_job_run(j);
            continue;
        }
        // A minute without a job: end, unless one came meanwhile. radio_job_post
        // queues under the same lock, so no job is left without a worker.
        xSemaphoreTake(s_radio_mtx, portMAX_DELAY);
        const bool idle = uxQueueMessagesWaiting(s_radio_q) == 0;
        if (idle) s_radio_task = nullptr;
        xSemaphoreGive(s_radio_mtx);
        if (idle) vTaskDelete(nullptr);   // xTaskCreate: the idle task frees the stack
    }
}

// On the web server's task (or the cloud relay's): queue the job, starting the
// worker when it is not running. Answers here only when the job cannot wait.
static void radio_job_post(const RadioJob& j) {
    if (j.fd < 0) {   // the cloud relay (REMOTE_VIRTUAL_FD), on its own task
        radio_job_run(j);
        return;
    }
    static const bool ready = [] {
        s_radio_q   = xQueueCreate(kRadioJobDepth, sizeof(RadioJob));
        s_radio_mtx = xSemaphoreCreateMutex();
        return s_radio_q && s_radio_mtx;
    }();
    bool queued = false;
    if (ready) {
        xSemaphoreTake(s_radio_mtx, portMAX_DELAY);
        if (!s_radio_task &&
            xTaskCreate(radio_job_task, "radio_job", kRadioJobStack, nullptr, 4, &s_radio_task) != pdPASS) {
            s_radio_task = nullptr;
        }
        queued = s_radio_task && xQueueSend(s_radio_q, &j, 0) == pdTRUE;
        xSemaphoreGive(s_radio_mtx);
    }
    if (!queued) send_err(j.fd, j.id, "busy -- another radio command is still running, try again");
}
// radio-jobs end

// ── device.bind ──────────────────────────────────────────────────────
//
// SPA's BindTab calls this with `{ ieee, src_ep, cluster, unbind?:bool }`.
// Destination defaults to the coordinator (`zigbee_mgr_coordinator_ieee()`
// on EP 1). Unbind variant sends ZDO Unbind_req (cmd 0x22) instead of
// Bind_req (cmd 0x21).
static void cmd_device_bind(int fd, uint32_t id, JsonDocument& doc) {
    const char* ieee_s = doc["args"]["ieee"]    | (const char*)nullptr;
    const int   src_ep = doc["args"]["src_ep"]  | -1;
    const int   cl     = doc["args"]["cluster"] | -1;
    const bool  unbind = doc["args"]["unbind"]  | false;
    if (!ieee_s || src_ep < 0 || cl < 0) {
        send_err(fd, id, "missing ieee / src_ep / cluster"); return;
    }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) { send_err(fd, id, "bad ieee"); return; }
    const uint64_t coord = zigbee_mgr_coordinator_ieee();
    if (coord == 0) { send_err(fd, id, "coordinator ieee unknown"); return; }

    zigbee_pool_lock();
    ZapDevice* dev = pool_find_by_ieee(ieee);
    if (!dev) {
        zigbee_pool_unlock();
        send_err(fd, id, "device not found");
        return;
    }
    const uint16_t nwk_cp = dev->nwk_addr;
    zigbee_pool_unlock();

    radio_job_post({.fd = fd, .id = id, .op = unbind ? RadioOp::Unbind : RadioOp::Bind, .ep = (uint8_t)src_ep,
                    .nwk = nwk_cp, .arg = (uint16_t)cl, .ieee = ieee, .coord = coord});
}

#ifdef CONFIG_ZHAC_REMOTE_CLIENT_ENABLE
static void cmd_remote_status(int fd, uint32_t id) {
    char tmp[256]; size_t tn = remote_status_json(tmp, sizeof(tmp));
    char buf[320];
    int n = (tn >= 2)
        ? snprintf(buf, sizeof(buf), "{\"id\":%u,\"ok\":true,\"data\":%.*s}", (unsigned)id, (int)tn, tmp)
        : snprintf(buf, sizeof(buf), "{\"id\":%u,\"ok\":true,\"data\":{}}", (unsigned)id);
    ws_server_reply(fd, buf, (size_t)n);
}
static void cmd_remote_connect(int fd, uint32_t id, JsonDocument& doc) {
    char args[512]; size_t an = serializeJson(doc["args"], args, sizeof(args));
    const char* err = remote_connect_req(args, an);
    reply_ok_or_err(fd, id, err == nullptr, err);
}
static void cmd_remote_disconnect(int fd, uint32_t id, JsonDocument& doc) {
    char args[64]; size_t an = serializeJson(doc["args"], args, sizeof(args));
    bool forget = false; remote_disconnect_req(args, an, &forget);
    reply_ok_or_err(fd, id, true, nullptr);
}
#endif

// ── device.groups.* / groups.all — native ZCL group membership ────────
//
// NOT the Collections feature above. A device in ZCL group N obeys commands
// addressed to N, including groupcasts a hardware zone-remote sends directly —
// so the remote keeps driving the bulbs while the gateway is rebooting.
// Collections are gateway fan-out; these are the device's own group table.
//
// dgm_store is a MIRROR of what we provisioned, kept so the UI can list
// membership without waking every device. The device's table is authoritative,
// which is what `refresh` reconciles against.
//
// Unlike net-core, which reaches the radio over a HAP roundtrip to the P4,
// this SKU calls the backend in-process.
static uint64_t dgm_arg_ieee(JsonDocument& doc) {
    const char* s = doc["args"]["ieee"] | (const char*)nullptr;
    return s ? parse_ieee(s) : 0;
}

// Reply shape the SPA expects: {"groups":[101,102]}.
static void dgm_reply_list(int fd, uint32_t id, uint64_t ieee) {
    uint16_t gids[DGM_MAX_GIDS];
    const uint8_t n = dgm_list(ieee, gids, DGM_MAX_GIDS);
    char buf[256];
    int p = snprintf(buf, sizeof(buf),
                     "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"groups\":[", id);
    for (uint8_t i = 0; i < n && p > 0 && (size_t)p < sizeof(buf); i++)
        p += snprintf(buf + p, sizeof(buf) - (size_t)p, "%s%u", i ? "," : "", gids[i]);
    if (p > 0 && (size_t)p < sizeof(buf))
        p += snprintf(buf + p, sizeof(buf) - (size_t)p, "]}}");
    ws_server_reply(fd, buf, p);
}

static void cmd_device_groups_list(int fd, uint32_t id, JsonDocument& doc) {
    const uint64_t ieee = dgm_arg_ieee(doc);
    if (ieee == 0) { send_err(fd, id, "missing or bad ieee"); return; }
    dgm_reply_list(fd, id, ieee);
}

static void cmd_device_groups_add_remove(int fd, uint32_t id, JsonDocument& doc,
                                         bool remove) {
    const uint64_t ieee = dgm_arg_ieee(doc);
    if (ieee == 0) { send_err(fd, id, "missing or bad ieee"); return; }
    uint16_t gid = doc["args"]["gid"] | (uint16_t)0;
    if (gid == 0) gid = doc["args"]["group"] | (uint16_t)0;
    const uint8_t ep = doc["args"]["ep"] | (uint8_t)1;
    if (gid == 0) { send_err(fd, id, "gid 1-65535"); return; }

    ZapDevice snap{};
    if (!zigbee_pool_snapshot(ieee, &snap) || snap.nwk_addr == 0) {
        send_err(fd, id, "device not found");
        return;
    }
    radio_job_post({.fd = fd, .id = id, .op = remove ? RadioOp::GroupRemove : RadioOp::GroupAdd, .ep = ep,
                    .nwk = snap.nwk_addr, .arg = gid, .ieee = ieee, .coord = 0});
}

// Read the device's ACTUAL table and reconcile the mirror to it (radio_job_run).
static void cmd_device_groups_refresh(int fd, uint32_t id, JsonDocument& doc) {
    const uint64_t ieee = dgm_arg_ieee(doc);
    if (ieee == 0) { send_err(fd, id, "missing or bad ieee"); return; }
    const uint8_t ep = doc["args"]["ep"] | (uint8_t)1;

    ZapDevice snap{};
    if (!zigbee_pool_snapshot(ieee, &snap) || snap.nwk_addr == 0) {
        send_err(fd, id, "device not found");
        return;
    }
    radio_job_post({.fd = fd, .id = id, .op = RadioOp::GroupRefresh, .ep = ep, .nwk = snap.nwk_addr, .arg = 0,
                    .ieee = ieee, .coord = 0});
}

// Whole-store view, inverted by gid — backs the SPA's global Groups tab.
// PSRAM buffer: the response scales with every device * every group, well past
// what belongs on the httpd task's stack.
static void cmd_groups_all(int fd, uint32_t id) {
    constexpr size_t CAP = 8192;
    char* tmp = (char*)heap_caps_malloc(CAP, MALLOC_CAP_SPIRAM);
    char* buf = (char*)heap_caps_malloc(CAP, MALLOC_CAP_SPIRAM);
    if (!tmp || !buf) { heap_caps_free(tmp); heap_caps_free(buf); send_err(fd, id, "oom"); return; }
    const size_t tn = dgm_all_json_live(tmp, CAP);
    JsonDocument inner;
    // n == 0 means the serializer overflowed or the store is unreadable; send a
    // well-formed empty result rather than a truncated body the SPA cannot parse.
    if (tn == 0 || deserializeJson(inner, tmp, tn)) {
        inner.clear();
        inner["groups"].to<JsonArray>();
    }
    JsonDocument env; env["id"] = id; env["ok"] = true; env["data"] = inner;
    const size_t n = serializeJson(env, buf, CAP);
    ws_server_reply(fd, buf, n);
    heap_caps_free(tmp); heap_caps_free(buf);
}

// ── uplink.get ────────────────────────────────────────────────────────
//
// The SPA asks this before rendering a device's Options tab. Without it the
// call rejects and the tab shows "Couldn't load RainMaker status" with a Retry
// button -- on every device, forever, on a SKU that has no RainMaker by design
// (tools/check_sku_invariants.sh makes that a build failure, not a convention).
//
// Answering "none" is the truthful answer and makes the SPA render its correct
// "RainMaker bridging is off" copy instead of an error. There is deliberately
// no uplink.set: there is nothing here to switch to.
// ota.update {url, allow_older?} — see ota_update.h. Replies at once; progress
// follows as ota.start / ota.progress / ota.complete events (target "self").
static void cmd_ota_update(int fd, uint32_t id, JsonDocument& doc) {
    const char* url = doc["args"]["url"] | (const char*)nullptr;
    const bool allow_older = doc["args"]["allow_older"] | false;
    const char* err = nullptr;
    if (ota_update_start(url, allow_older, &err)) reply_ok_or_err(fd, id, true, nullptr);
    else                             send_err(fd, id, err ? err : "failed");
}

static void cmd_uplink_get(int fd, uint32_t id) {
    char buf[96];
    int n = snprintf(buf, sizeof(buf),
                     "{\"id\":%" PRIu32 ",\"ok\":true,"
                     "\"data\":{\"uplink\":\"none\"}}", id);
    ws_server_reply(fd, buf, n);
}

// ── zigbee.permit_join / .status ──────────────────────────────────────
//
// The SPA drives pairing over WS, not REST: its Devices toolbar calls
// `zigbee.permit_join` and then polls `zigbee.permit_join.status` for the
// countdown badge. Both were missing here, so the button failed with
// "unknown cmd" while the REST endpoint it never calls worked fine.
//
// Duration is range-checked against the Zigbee spec (0-254); 0 closes the
// window. device_cmd owns the deadline so REST and WS agree.
static void cmd_zigbee_permit_join(int fd, uint32_t id, JsonDocument& doc) {
    const int duration = doc["args"]["duration"] | -1;
    if (duration < 0 || duration > 254) { send_err(fd, id, "duration 0-254"); return; }
    const DevCmdResult r = device_cmd_permit_join((uint8_t)duration);
    reply_ok_or_err(fd, id, r == DEVCMD_OK, "permit_join failed");
}

static void cmd_zigbee_permit_join_status(int fd, uint32_t id) {
    bool open = false;
    int  remaining = 0;
    device_cmd_permit_join_status(&open, &remaining);
    char buf[128];
    int n = snprintf(buf, sizeof(buf),
                     "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{"
                     "\"open\":%s,\"remaining_sec\":%d}}",
                     id, open ? "true" : "false", remaining);
    ws_server_reply(fd, buf, n);
}

// ── zigbee.install_code.add (R7) ──────────────────────────────────────
//
// The code of a device that is about to join, as printed on it (hex with its CRC) or as the text of its QR code.
// zbic::parse judges it (CRC-16/X-25, lengths 8/10/14/18, the IEEE from the text or from `ieee`; a label with a wrong
// CRC only with fix_crc) and the trust centre gets it. This does not open pairing. THE CODE IS A SECRET: it is never
// logged, only the IEEE and the length, and the parsed copy is wiped once the stack has it.
static void cmd_zigbee_install_code_add(int fd, uint32_t id, JsonDocument& doc) {
    const char* code = doc["args"]["code"] | "";
    if (std::strlen(code) > 160) { send_err(fd, id, "install code: the text is longer than 160 characters"); return; }
    const char* ieee_arg = doc["args"]["ieee"] | "";
    const bool fix_crc = doc["args"]["fix_crc"] | false;
    zbic::Parsed p;
    const zbic::Err pe = zbic::parse(code, ieee_arg, fix_crc, &p);
    if (pe != zbic::Err::OK) { send_err(fd, id, zbic::text(pe)); return; }
    const InstallCodeAdd added = esp_zb_add_install_code(p.ieee, p.code, p.len);
    const uint64_t ieee = p.ieee;
    const unsigned len = p.len;
    const bool fixed = p.crc_fixed;
    zbic::wipe(&p);
    if (added != InstallCodeAdd::OK) {
        send_err(fd, id, added == InstallCodeAdd::BUSY ? "the Zigbee stack is busy; try again"
                         : radio_ok() ? "the Zigbee stack refused the install code" : "radio not running");
        return;
    }
    ESP_LOGI(TAG, "install code added for 0x%016" PRIX64 " (%u bytes)", ieee, len);
    char buf[160];
    const int n = snprintf(buf, sizeof(buf),
                           "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"ieee\":\"0x%016" PRIX64 "\",\"bytes\":%u,\"crc_fixed\":%s}}",
                           id, ieee, len, fixed ? "true" : "false");
    ws_server_reply(fd, buf, n);
}

// ── push helpers: {event, data} to the local clients + the cloud relay ──
//
// The relay is a listener too: the cloud keeps its device shadow from these
// pushes, so returning early whenever no browser tab was open starved it.
static bool push_listeners() {
    return ws_server_client_count() > 0 || remote_client_is_running();
}

// One event out to both sides. Local clients get the full envelope; the relay
// gets the bare payload, because remote_client_publish_event() builds its own
// envelope. Handing it the local one nested every event inside another
// ({"event":..,"data":{"event":..,"data":{..}}}) and the cloud, finding no
// ieee in `data`, dropped them all.
static void push_event(const char* event, const char* payload, size_t len, bool to_cloud = true) {
    if (ws_server_client_count() > 0) {
        const size_t cap = len + std::strlen(event) + 32;   // {"event":"","data":} + NUL
        char* env = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (env) {
            const size_t n = ws_event_envelope_build(env, cap, event, payload, len);
            if (n) ws_server_broadcast(env, n);
            heap_caps_free(env);
        }
    }
    if (to_cloud) remote_client_publish_event(event, payload, len);
}

void ws_push(const char* event, JsonDocument& data) {
    if (!push_listeners()) return;
    // 1024, not 512: the status.tick payload alone serialises to ~500 bytes.
    // serializeJson TRUNCATES rather than failing, so an undersized buffer
    // sends malformed JSON that every client silently drops -- a push that
    // looks sent and never arrives.
    char buf[1024];
    const size_t cap = sizeof(buf);
    const size_t n = serializeJson(data, buf, cap);
    if (n == 0 || n >= cap) {
        // More than the stack buffer takes (alarm.changed with eight profiles runs to kilobytes):
        // sized to fit, from PSRAM.
        const size_t need = measureJson(data) + 1;
        char* big = need > cap ? static_cast<char*>(heap_caps_malloc(need, MALLOC_CAP_SPIRAM)) : nullptr;
        if (!big) {
            ESP_LOGW(TAG, "ws_push('%s') dropped: payload %u B, no buffer for it", event, (unsigned)(need - 1));
            return;
        }
        push_event(event, big, serializeJson(data, big, need));
        heap_caps_free(big);
        return;
    }
    push_event(event, buf, n);
}

// What this firmware supports for remote editing (spec 2026-10-05 §3.6): rules.v1 = paged rule.list,
// rule.create answers its id, rule.update takes base, rule.check; scripts.v1 = the script ops and events
// and the switch. Sent in remote.auth and in hub.caps.
// logs.v1: this firmware sends log.batch / log.tail and reports its "Log to cloud" level (spec 2026-10-06).
// rules.v2 (with rules.v1): rule.create takes `enabled` and echoes it, so the cloud can create a rule Off in
// one step, and refuse that before sending to a hub without it (review 2026-10-28 R-08).
static constexpr char kRemoteCapsJson[] = "[\"rules.v1\",\"rules.v2\",\"scripts.v1\",\"logs.v1\"]";

static const char* log_level_now() { return logcloud::level_name(logcloud::level_from_u8(sys_log_cloud())); }

// Worst cases (longest log level "everything", remote_scripts false, longest cloud-control level "devices",
// remote_alarm false), checked at build time (spec §8): the hub.caps payload must fit ws_push_hub_caps' buffer,
// the remote.auth extra remote_client.cpp's extra[160]. remote.auth carries no level: the cloud reads it with
// status.get (a view-level read) and from hub.caps (review 2026-11-26 HL-03).
static_assert(sizeof("{\"caps\":[\"rules.v1\",\"rules.v2\",\"scripts.v1\",\"logs.v1\"],\"remote_scripts\":false,"
                     "\"log_to_cloud\":\"everything\",\"remote_level\":\"devices\",\"remote_alarm\":false}") <= 160,
              "hub.caps payload outgrew its 160 B buffer");
static_assert(sizeof(",\"caps\":[\"rules.v1\",\"rules.v2\",\"scripts.v1\",\"logs.v1\"],\"remote_scripts\":false,"
                     "\"log_to_cloud\":\"everything\",\"lan_ip\":\"255.255.255.255\"") <= 160,
              "remote_hello_extra outgrew remote_client's extra[160]");
static_assert(sizeof(NetStatus::ip) <= sizeof("255.255.255.255"), "lan_ip above assumes a dotted quad");
#ifdef CONFIG_ZHAC_WIFI_HOSTED
static_assert(sizeof(WifiStatus::ip) <= sizeof("255.255.255.255"), "lan_ip above assumes a dotted quad");
#endif

void ws_push_hub_caps() {
    if (!push_listeners()) return;
    char buf[160];   // 152 bytes at the longest levels (static_assert above); a payload that does not fit is not sent
    const int n = snprintf(buf, sizeof(buf),
                           "{\"caps\":%s,\"remote_scripts\":%s,\"log_to_cloud\":\"%s\",\"remote_level\":\"%s\","
                           "\"remote_alarm\":%s}",
                           kRemoteCapsJson, sys_remote_scripts() ? "true" : "false", log_level_now(),
                           sys_remote_level_name(sys_remote_level()), sys_remote_alarm() ? "true" : "false");
    if (n > 0 && (size_t)n < sizeof(buf)) push_event("hub.caps", buf, (size_t)n);
}

void ws_push_script_saved(const char* name, const char* src, size_t len, bool existed) {
    if (!push_listeners()) return;
    char fp[65] = "";
    sha256_hex(src, len, fp);
    JsonDocument p;
    p["name"] = name;
    p["size"] = len;
    p["fp"]   = fp;   // char[]: copied
    LuaScriptEntry list[LUA_SCRIPT_MAX];
    const uint16_t n = lua_script_cache_list(list, LUA_SCRIPT_MAX);
    for (uint16_t i = 0; i < n; i++) {
        if (std::strcmp(list[i].name, name) == 0 && list[i].mtime >= 1600000000u) p["mtime"] = list[i].mtime;
    }
    ws_push(existed ? "script.updated" : "script.added", p);
}

// ── rule.* (SPA drives rules over WS; calls simple_rules + rule_store) ──
// One rule as rule.list, rule.added and rule.updated carry it: {id, enabled, trigger_type, rule_type, name,
// dsl}, escaped and UTF-8-safe (a name strncpy-cut mid-character on the hub page would otherwise close every
// WebSocket that lists it). 0 when it does not fit `cap`.
static constexpr size_t kRuleRowCap = 3400;   // a 23-byte name and a 499-byte text, all escaped as \u00XX
static size_t rule_row_json(const RuleSlot& s, char* out, size_t cap) {
    JsonWriter w(out, cap);
    const size_t dn = s.src_len < sizeof(s.src) ? s.src_len : sizeof(s.src);
    w.fmt("{\"id\":%u,\"enabled\":%s,\"trigger_type\":%u,\"rule_type\":%u,\"name\":\"",
          (unsigned)s.rule_id, s.enabled ? "true" : "false", (unsigned)s.trigger_type, (unsigned)s.rule_type)
     .str(s.name, sizeof(s.name))
     .raw("\",\"dsl\":\"")
     .str(reinterpret_cast<const char*>(s.src), dn)
     .raw("\"}");
    return w.finish();
}

// rule.list. With `cursor` (spec 2026-10-05 §3.4; "0" = from the start): {"items":[rows by id, after the
// cursor, at most 6,144 bytes of rows], "next_cursor":"<last id>"}, no next_cursor on the last page. Rows
// are sorted by id, so a deleted rule never shifts the next page. Without a cursor: the bare array. The hub
// page gets every rule in it, because its backup saves that list; an older cloud gets it cut near 16 KB.
static void cmd_rule_list(int fd, uint32_t id, JsonDocument& doc) {
    constexpr size_t kRowCap  = kRuleRowCap;
    size_t cap = 16 * 1024;
    auto* slots = (RuleSlot*)heap_caps_malloc(sizeof(RuleSlot) * ZAP_MAX_RULES, MALLOC_CAP_SPIRAM);
    char* row   = (char*)heap_caps_malloc(kRowCap, MALLOC_CAP_SPIRAM);
    if (!slots || !row) {
        heap_caps_free(slots); heap_caps_free(row);
        send_err(fd, id, "oom");
        return;
    }
    const uint16_t cnt = rule_store_load_all(slots, ZAP_MAX_RULES);
    std::sort(slots, slots + cnt, [](const RuleSlot& a, const RuleSlot& b) { return a.rule_id < b.rule_id; });
    JsonVariantConst cur = doc["args"]["cursor"];
    if (cur.isNull() && fd != REMOTE_VIRTUAL_FD) {   // sized first, so nothing is left out
        cap = 64;
        for (uint16_t i = 0; i < cnt; i++) cap += rule_row_json(slots[i], row, kRowCap) + 1;
    }
    char* buf = (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!buf) {
        heap_caps_free(slots); heap_caps_free(row);
        send_err(fd, id, "oom");
        return;
    }
    JsonWriter w(buf, cap);
    if (cur.isNull()) {
        w.fmt("{\"id\":%" PRIu32 ",\"ok\":true,\"data\":[", id);
        uint16_t rows = 0;
        for (uint16_t i = 0; i < cnt; i++) {
            const size_t rn = rule_row_json(slots[i], row, kRowCap);
            if (!rn) continue;
            if (w.len() + rn + 4 >= cap) break;
            if (rows++) w.ch(',');
            w.raw(row, rn);
        }
        w.raw("]}");
    } else {
        const unsigned long after = cur.is<const char*>()
            ? strtoul(cur.as<const char*>(), nullptr, 10) : cur.as<unsigned long>();
        w.fmt("{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"items\":[", id);
        size_t used = 0;
        unsigned last = 0;
        uint16_t rows = 0;
        bool more = false;
        for (uint16_t i = 0; i < cnt; i++) {
            if (slots[i].rule_id <= after) continue;
            const size_t rn = rule_row_json(slots[i], row, kRowCap);
            if (!rn) continue;
            if (rows && used + rn + 1 > kRemotePageBudget) { more = true; break; }
            if (rows++) w.ch(',');
            w.raw(row, rn);
            used += rn + 1;
            last = slots[i].rule_id;
        }
        w.raw("]");
        if (more) w.fmt(",\"next_cursor\":\"%u\"", last);
        w.raw("}}");
    }
    const size_t n = w.finish();
    if (n) ws_server_reply(fd, buf, n);
    else send_err(fd, id, "oom");
    heap_caps_free(slots); heap_caps_free(row); heap_caps_free(buf);
}

// rule.create {name, dsl, enabled?} -> data {"id": <new id>, "enabled": <bool>} (spec §3.3; it used to
// answer without the id, so the cloud had to list the rules again to find it). `enabled` false creates
// the rule Off in one step, and the echo tells the cloud this hub knows the argument (review R-08).
static void cmd_rule_create(int fd, uint32_t id, JsonDocument& doc) {
    EditLock lock(g_edit_mutex);   // compare and write as one step (edit_lock.h)
    const char* name = doc["args"]["name"] | "";
    const char* dsl  = doc["args"]["dsl"]  | (const char*)nullptr;
    if (!dsl || !dsl[0]) { send_err(fd, id, "missing dsl"); return; }
    // Absent or null: On. Anything but a boolean is refused (`| true` made 0 or "false" a live rule).
    const JsonVariantConst en = doc["args"]["enabled"];
    if (!en.isNull() && !en.is<bool>()) { send_err(fd, id, "enabled must be true or false"); return; }
    const bool on = en.isNull() || en.as<bool>();
    uint16_t nid = 0;
    if (!simple_rules_add(name, dsl, &nid, on)) { send_err(fd, id, dsl_last_error()); return; }
    char buf[96];   // the "rule.added" push comes from RULE_CHANGED
    const int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"id\":%u,\"enabled\":%s}}",
                           id, (unsigned)nid, on ? "true" : "false");
    ws_server_reply(fd, buf, (size_t)n);
}

// rule.update {id, name, dsl, base?}. With `base` (spec §4.5, no silent overwrite): the stored text's
// fingerprint must still be the one the editor opened, else `changed` and nothing is written.
static void cmd_rule_update(int fd, uint32_t id, JsonDocument& doc) {
    EditLock lock(g_edit_mutex);   // compare and write as one step (edit_lock.h)
    uint16_t rid = doc["args"]["id"] | (uint16_t)0;
    const char* name = doc["args"]["name"] | "";
    const char* dsl  = doc["args"]["dsl"]  | (const char*)nullptr;
    if (!rid || !dsl) { send_err(fd, id, "missing id/dsl"); return; }
    if (const char* base = doc["args"]["base"] | (const char*)nullptr) {
        auto* cur = new (std::nothrow) RuleSlot{};
        char fp[65] = "";
        const bool same = cur && rule_store_load(rid, cur) &&
            sha256_hex(cur->src, cur->src_len <= sizeof(cur->src) ? cur->src_len : sizeof(cur->src), fp) &&
            std::strcmp(fp, base) == 0;
        delete cur;
        if (!same) { send_err(fd, id, "changed"); return; }
    }
    if (!simple_rules_update(rid, name, dsl)) { send_err(fd, id, dsl_last_error()); return; }
    reply_ok_or_err(fd, id, true, nullptr);
}

// rule.check {dsl} -> data {"ok", "err"} (spec §3.3): parsed as a save would, nothing stored, no
// RULE_CHANGED. The cloud checks before every save because the hub's save errors are free text.
static void cmd_rule_check(int fd, uint32_t id, JsonDocument& doc) {
    const char* dsl = doc["args"]["dsl"] | (const char*)nullptr;
    if (!dsl) { send_err(fd, id, "missing dsl"); return; }
    char err[192];
    const bool ok = simple_rules_check(dsl, err, sizeof(err));
    char buf[1300];   // a 192-byte message escaped as \u00XX at worst
    JsonWriter w(buf, sizeof(buf));
    w.fmt("{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"ok\":%s,\"err\":\"", id, ok ? "true" : "false")
     .str(err, sizeof(err)).raw("\"}}");
    const size_t n = w.finish();
    if (n) ws_server_reply(fd, buf, n);
    else send_err(fd, id, "oom");
}
static void cmd_rule_enable(int fd, uint32_t id, JsonDocument& doc) {
    EditLock lock(g_edit_mutex);   // a rule change like the others (edit_lock.h)
    uint16_t rid = doc["args"]["id"] | (uint16_t)0;
    bool en = doc["args"]["enabled"] | false;
    if (!rid) { send_err(fd, id, "missing id"); return; }
    bool ok = simple_rules_enable(rid, en);
    reply_ok_or_err(fd, id, ok, "rule not found");
}
static void cmd_rule_delete(int fd, uint32_t id, JsonDocument& doc) {
    EditLock lock(g_edit_mutex);   // compare and write as one step (edit_lock.h)
    uint16_t rid = doc["args"]["id"] | (uint16_t)0;
    if (!rid) { send_err(fd, id, "missing id"); return; }
    bool ok = simple_rules_delete(rid);
    reply_ok_or_err(fd, id, ok, "rule not found");
}
// rules.status: per-rule run counters (RAM, reset on reboot) for the Rules page,
// data [{id, last_fired, runs, last_skip, ago}]. Kept out of rule.list and the
// rule.* pushes on purpose: the cloud mirrors the rule collection and diffs it,
// so volatile fields there would churn every sync. `ago` (s since the last run)
// shows "Last ran" without trusting either clock.
static void cmd_rules_status(int fd, uint32_t id) {
    constexpr uint16_t kMax = 64;   // simple_rules keeps at most 64 active rules
    auto* st = (SimpleRuleStatus*)heap_caps_malloc(sizeof(SimpleRuleStatus) * kMax, MALLOC_CAP_SPIRAM);
    if (!st) { send_err(fd, id, "oom"); return; }
    const uint16_t n = simple_rules_status(st, kMax);
    JsonDocument d;
    d["id"] = id; d["ok"] = true;
    JsonArray arr = d["data"].to<JsonArray>();
    for (uint16_t i = 0; i < n; i++) {
        JsonObject o = arr.add<JsonObject>();
        o["id"] = st[i].rule_id;
        o["last_fired"] = st[i].last_fired;
        o["runs"] = st[i].runs;
        o["last_skip"] = st[i].last_skip;
        if (st[i].runs) o["ago"] = st[i].ago_s;
    }
    const size_t cap = measureJson(d) + 1;
    char* buf = (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (buf) ws_server_reply(fd, buf, serializeJson(d, buf, cap));   // before st is freed
    else send_err(fd, id, "oom");
    heap_caps_free(buf); heap_caps_free(st);
}
// rule.run {id}: "Run now" -- the rule's actions at once, %value% = the trigger
// attribute's current value. Replies once they ran; rules.status has the outcome.
static void cmd_rule_run(int fd, uint32_t id, JsonDocument& doc) {
    uint16_t rid = doc["args"]["id"] | (uint16_t)0;
    if (!rid) { send_err(fd, id, "missing id"); return; }
    reply_ok_or_err(fd, id, simple_rules_run_now(rid), "rule not found");
}

// ── script.* (the hub page and the cloud relay; spec 2026-10-05 §3.3-§3.6) ──
// remote_xfer's idle clock: a monotonic 32-bit millisecond tick (it wraps after 49 days; remote_xfer
// subtracts unsigned, so that is harmless).
static uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

// script.list -> [{name, size, mtime?}]; mtime only when the clock was set at the save (>= 1.6e9).
static void cmd_script_list(int fd, uint32_t id) {
    LuaScriptEntry list[LUA_SCRIPT_MAX];
    const uint16_t n = lua_script_cache_list(list, LUA_SCRIPT_MAX);
    JsonDocument d; d["id"] = id; d["ok"] = true;
    JsonArray arr = d["data"].to<JsonArray>();
    for (uint16_t i = 0; i < n; i++) {
        JsonObject o = arr.add<JsonObject>();
        o["name"] = list[i].name; o["size"] = list[i].size;
        if (list[i].mtime >= 1600000000u) o["mtime"] = list[i].mtime;
    }
    char buf[2048];   // 16 scripts with names, sizes and times (was 1 KB)
    const size_t bn = serializeJson(d, buf, sizeof(buf));
    if (bn == 0 || bn >= sizeof(buf)) { send_err(fd, id, "too large"); return; }
    ws_server_reply(fd, buf, bn);
}

// A stored script in a PSRAM buffer of LUA_SCRIPT_SRC_MAX + 1 bytes (a full-size script fits) and its
// length; nullptr when it is missing or memory is short. Free with heap_caps_free.
static char* script_load(const char* name, int* len) {
    char* src = static_cast<char*>(heap_caps_malloc(LUA_SCRIPT_SRC_MAX + 1, MALLOC_CAP_SPIRAM));
    if (!src) return nullptr;
    *len = lua_script_cache_read(name, src, LUA_SCRIPT_SRC_MAX + 1);
    if (*len < 0) { heap_caps_free(src); return nullptr; }
    return src;
}

// script.read {name, offset?}. With `offset` (§3.4): one page of at most 6,144 JSON-encoded bytes, whole
// characters only, {src, offset, size, fp, next_offset?}; size and fp (the whole file) repeat on every
// page, so a reader sees a change mid-read. Without: today's {src}, the whole file -- up to 16,384 bytes
// now (it was 16,383: a full-size script answered "not found") and the reply sized with measureJson (a
// fixed 20 KB buffer could cut heavily escaped text into invalid JSON) (§3.8).
static void cmd_script_read(int fd, uint32_t id, JsonDocument& doc) {
    const char* name = doc["args"]["name"] | (const char*)nullptr;
    if (!name) { send_err(fd, id, "missing name"); return; }
    char* src = static_cast<char*>(heap_caps_malloc(LUA_SCRIPT_SRC_MAX + 1, MALLOC_CAP_SPIRAM));
    if (!src) { send_err(fd, id, "oom"); return; }
    const int sn = lua_script_cache_read(name, src, LUA_SCRIPT_SRC_MAX + 1);
    if (sn < 0) { heap_caps_free(src); send_err(fd, id, "not found"); return; }
    JsonVariantConst off = doc["args"]["offset"];
    if (off.isNull()) {
        JsonDocument d; d["id"] = id; d["ok"] = true;
        d["data"]["src"] = static_cast<const char*>(src);   // referenced, not copied
        const size_t cap = measureJson(d) + 1;
        char* buf = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM));
        if (buf) ws_server_reply(fd, buf, serializeJson(d, buf, cap));
        else send_err(fd, id, "oom");
        heap_caps_free(buf); heap_caps_free(src);
        return;
    }
    const size_t offset = std::min<size_t>(off.as<unsigned>(), static_cast<size_t>(sn));
    char fp[65] = "";
    char* page = static_cast<char*>(heap_caps_malloc(kRemotePageBudget, MALLOC_CAP_SPIRAM));
    char* buf  = static_cast<char*>(heap_caps_malloc(kRemotePageBudget + 256, MALLOC_CAP_SPIRAM));
    if (!page || !buf || !sha256_hex(src, static_cast<size_t>(sn), fp)) {
        heap_caps_free(page); heap_caps_free(buf); heap_caps_free(src);
        send_err(fd, id, "oom");
        return;
    }
    size_t next = 0;
    const size_t pn = remote_xfer_page(src, static_cast<size_t>(sn), offset, kRemotePageBudget, page, &next);
    JsonWriter w(buf, kRemotePageBudget + 256);
    w.fmt("{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"src\":\"", id).raw(page, pn)
     .fmt("\",\"offset\":%u,\"size\":%d,\"fp\":\"%s\"", static_cast<unsigned>(offset), sn, fp);
    if (next < static_cast<size_t>(sn)) w.fmt(",\"next_offset\":%u", static_cast<unsigned>(next));
    w.raw("}}");
    const size_t n = w.finish();
    if (n) ws_server_reply(fd, buf, n);
    else send_err(fd, id, "oom");
    heap_caps_free(page); heap_caps_free(buf); heap_caps_free(src);
}

static void cmd_script_delete(int fd, uint32_t id, JsonDocument& doc) {
    EditLock lock(g_edit_mutex);   // compare and write as one step (edit_lock.h)
    const char* name = doc["args"]["name"] | (const char*)nullptr;
    if (!name) { send_err(fd, id, "missing name"); return; }
    bool ok = lua_script_cache_delete(name);
    reply_ok_or_err(fd, id, ok, "not found");
    if (ok) { JsonDocument p; p["name"] = name; ws_push("script.deleted", p); }
}

static void cmd_script_run(int fd, uint32_t id, JsonDocument& doc) {
    const char* name = doc["args"]["name"] | (const char*)nullptr;
    if (!name) { send_err(fd, id, "missing name"); return; }
    if (lua_engine_scripts_held()) { send_err(fd, id, LUA_ENGINE_HELD_ERR); return; }   // TaskLua would skip it
    reply_ok_or_err(fd, id, lua_engine_run_script(name), "queue saturated or missing");
}

// script.part {xfer, part, parts, src} (§3.4): one part of a long text into the staging slot; nothing
// reaches flash before script.write. -> {xfer, received}.
static void cmd_script_part(int fd, uint32_t id, JsonDocument& doc) {
    JsonVariantConst a = doc["args"];
    const char* xfer = a["xfer"] | "";
    const char* src  = a["src"] | (const char*)nullptr;
    size_t received = 0;
    if (const char* err = remote_xfer_part(xfer, a["part"] | -1, a["parts"] | -1, src,
                                           src ? std::strlen(src) : 0, now_ms(), &received)) {
        send_err(fd, id, err);
        return;
    }
    char buf[96];   // xfer is [A-Za-z0-9]{1,16}: remote_xfer_part checked it
    const int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"xfer\":\"%s\",\"received\":%u}}",
                           id, xfer, static_cast<unsigned>(received));
    ws_server_reply(fd, buf, static_cast<size_t>(n));
}

// The staged text of `xfer` as a private copy (a PSRAM buffer, NUL-terminated, *len bytes; free with
// heap_caps_free), or nullptr with *err = "no_xfer" (no complete text for it) or "oom". remote_xfer_use runs
// its callback under the slot's lock, so the callback only copies; the syntax check, the flash write and the
// replies run on the copy, outside the lock. The slot is kept and counts as used (script.check's way);
// script.write frees it with staged_drop once the text is saved.
static_assert(kRemoteXferMax <= LUA_SCRIPT_SRC_MAX, "a staged text must fit a script buffer");

struct StagedCopy { char* buf; size_t len; };

static void staged_copy(const char* text, size_t len, void* ctx) {
    auto* c = static_cast<StagedCopy*>(ctx);
    std::memcpy(c->buf, text, len + 1);   // remote_xfer NUL-terminated it
    c->len = len;
}

static char* staged_take(const char* xfer, size_t* len, const char** err) {
    char* buf = static_cast<char*>(heap_caps_malloc(LUA_SCRIPT_SRC_MAX + 1, MALLOC_CAP_SPIRAM));
    if (!buf) { *err = "oom"; return nullptr; }
    StagedCopy c{buf, 0};
    if (!remote_xfer_use(xfer, now_ms(), false, staged_copy, &c)) {
        heap_caps_free(buf);
        *err = "no_xfer";
        return nullptr;
    }
    *len = c.len;
    return buf;
}

// Frees the staged text after a save (§3.3 step 6). With consume, remote_xfer_use drops the slot only while
// it still holds `xfer`: a transfer another client began in the meantime is left alone.
static void staged_drop(const char* xfer) {
    remote_xfer_use(xfer, now_ms(), true, [](const char*, size_t, void*) {}, nullptr);
}

// script.write steps 4-6 (§3.3) for a text from `src` or the staging slot: the hub's own syntax check
// (a failure writes nothing), the store's limits, the save, then script.added / script.updated.
// True once the text is saved.
static bool script_write_text(int fd, uint32_t id, const char* name, const char* text, size_t len) {
    char err[128] = {0};
    int line = 0;
    if (!lua_engine_check_syntax(name, text, err, sizeof(err), &line)) {
        LuaErrInfo e;
        lua_err_parse(err, name, &e);
        char code[160];
        snprintf(code, sizeof(code), "check:%d:%s", e.line > 0 ? e.line : line, e.message);
        send_err(fd, id, code);
        return false;
    }
    const bool existed = lua_script_cache_exists(name);
    if (len > LUA_SCRIPT_SRC_MAX) { send_err(fd, id, "too_large"); return false; }
    if (!existed) {
        LuaScriptEntry list[LUA_SCRIPT_MAX];
        if (lua_script_cache_list(list, LUA_SCRIPT_MAX) >= LUA_SCRIPT_MAX) { send_err(fd, id, "too_many"); return false; }
    }
    if (!lua_script_cache_write(name, text)) { send_err(fd, id, "write_failed"); return false; }
    char fp[65] = "";
    sha256_hex(text, len, fp);
    char buf[160];   // the name passed remote_script_name_ok: nothing to escape
    const int n = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"name\":\"%s\",\"size\":%u,\"fp\":\"%s\"}}",
                           id, name, static_cast<unsigned>(len), fp);
    ws_server_reply(fd, buf, static_cast<size_t>(n));
    ws_push_script_saved(name, text, len, existed);
    return true;
}

// script.write {name, src | xfer + size + fp, base?} (§3.3, new on wired). base: absent = no conflict
// check (the hub page); "" = the name must be free (exists); 64 hex = the stored file must still have that
// fingerprint (changed) -- no silent overwrite (§4.5). The cloud relay passes it only while the hub's
// switch is on (scripts_off otherwise, remote_client). The staged text is used up only by a save: a wrong
// name, base, size or fingerprint, a syntax error or a full store leave it for 30 s.
static void cmd_script_write(int fd, uint32_t id, JsonDocument& doc) {
    EditLock lock(g_edit_mutex);   // compare and write as one step (edit_lock.h)
    JsonVariantConst a = doc["args"];
    const char* name = a["name"] | "";
    if (!remote_script_name_ok(name)) { send_err(fd, id, "bad_name"); return; }
    if (const char* base = a["base"] | (const char*)nullptr) {
        const bool exists = lua_script_cache_exists(name);
        if (!base[0] && exists) { send_err(fd, id, "exists"); return; }
        if (base[0]) {
            char fp[65] = "";
            int len = 0;
            char* cur = exists ? script_load(name, &len) : nullptr;
            const bool same = cur && sha256_hex(cur, static_cast<size_t>(len), fp) && std::strcmp(fp, base) == 0;
            heap_caps_free(cur);
            if (!same) { send_err(fd, id, "changed"); return; }
        }
    }
    if (const char* xfer = a["xfer"] | (const char*)nullptr) {
        const char* err = nullptr;
        size_t len = 0;
        char* text = staged_take(xfer, &len, &err);
        if (!text) { send_err(fd, id, err); return; }
        char fp[65] = "";
        if (static_cast<long>(len) != (a["size"] | -1L) || !sha256_hex(text, len, fp) ||
            std::strcmp(fp, a["fp"] | "") != 0) {
            send_err(fd, id, "bad_part");   // the staged bytes are not the text the sender meant
        } else if (script_write_text(fd, id, name, text, len)) {
            staged_drop(xfer);
        }
        heap_caps_free(text);
        return;
    }
    const char* src = a["src"] | (const char*)nullptr;
    if (!src) { send_err(fd, id, "missing src"); return; }
    script_write_text(fd, id, name, src, std::strlen(src));
}

// {ok, err, line} as today, built with JsonWriter: Lua's message quotes the source, and a 128-byte cut can
// split a character.
static void script_check_reply(int fd, uint32_t id, const char* name, const char* src) {
    char err[128] = {0};
    int line = 0;
    const bool ok = lua_engine_check_syntax(name, src, err, sizeof(err), &line);
    char buf[1024];   // 128 bytes of message escaped as \u00XX at worst
    JsonWriter w(buf, sizeof(buf));
    w.fmt("{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"ok\":%s,\"err\":\"", id, ok ? "true" : "false")
     .str(err, sizeof(err)).fmt("\",\"line\":%d}}", line);
    const size_t n = w.finish();
    if (n) ws_server_reply(fd, buf, n);
    else send_err(fd, id, "oom");
}

// script.check {name?, src | xfer}: a long text is checked from the staging slot, which stays (§3.4).
static void cmd_script_check(int fd, uint32_t id, JsonDocument& doc) {
    const char* name = doc["args"]["name"] | "";
    if (const char* xfer = doc["args"]["xfer"] | (const char*)nullptr) {
        const char* err = nullptr;
        size_t len = 0;
        char* text = staged_take(xfer, &len, &err);
        if (!text) { send_err(fd, id, err); return; }
        script_check_reply(fd, id, name, text);
        heap_caps_free(text);
        return;
    }
    const char* src = doc["args"]["src"] | (const char*)nullptr;
    if (!src) { send_err(fd, id, "missing src"); return; }
    script_check_reply(fd, id, name, src);
}

// script.reload (§3.5): the hub page's Apply. A fresh Lua state with every stored script, no reboot. Waits
// up to 5 s for the pass: {loaded, total}, else {queued: true} (the pass still finishes). Runs on the
// relay's or the httpd task, never TaskLua, and holds no lock while it waits: the pass may raise script.error,
// whose push needs the WebSocket and relay queues.
static void cmd_script_reload(int fd, uint32_t id) {
    uint16_t loaded = 0, total = 0;
    const LuaReloadResult r = lua_engine_reload(5000, &loaded, &total);
    if (r == LUA_RELOAD_BUSY) { send_err(fd, id, "lua queue full"); return; }
    char buf[112];
    const int n = r == LUA_RELOAD_DONE
        ? snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"loaded\":%u,\"total\":%u}}",
                   id, static_cast<unsigned>(loaded), static_cast<unsigned>(total))
        : snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":{\"queued\":true}}", id);
    ws_server_reply(fd, buf, static_cast<size_t>(n));
}

// ── alerts.get ────────────────────────────────────────────────────────
// No local alert producer yet (see WS_PROTOCOL.md / PARITY_AUDIT.md); return
// an empty array so the SPA alerts page renders instead of erroring on an
// unknown cmd. Wire to a real alert ring once a local producer exists.
static void cmd_alerts_get(int fd, uint32_t id) {
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "{\"id\":%u,\"ok\":true,\"data\":[]}", (unsigned)id);
    ws_server_reply(fd, buf, (size_t)n);
}

// ── alarm.* (Safety profiles, spec 2026-11-24) ────────────────────────
// The hub page's panel. Not on the cloud link: remote_allow lists none of them.
static void cmd_alarm_get(int fd, uint32_t id) {
    JsonDocument d(psram_json());   // the status and the whole config: tens of KB at the limits
    JsonObject o = d.to<JsonObject>();
    alarm_status_json(o);
    alarm_config_json(o["config"].to<JsonObject>());
    if (d.overflowed()) { send_err(fd, id, "oom"); return; }   // a cut config would read as the whole one
    reply_data(fd, id, d);
}

// A command's profile: args.id. Only an absent id is "no id", which for alarm.disarm means every profile; null, ""
// or anything but text is refused (answered, false) as an unknown id is.
static bool alarm_profile_arg(int fd, uint32_t id, JsonDocument& doc, const char** out) {
    JsonVariantConst v = doc["args"]["id"];
    *out = "";
    if (v.isUnbound()) return true;
    const char* s = v.as<const char*>();   // null unless text
    if (!s || !*s) { send_err(fd, id, "no such profile"); return false; }
    *out = s;
    return true;
}

// {id, force?} (stage 1's "mode" is still read as the id) -> {armed:true}, or {armed:false,
// open:[{ieee, name}]} when doors or windows of the profile are open (the page offers to force it).
static void cmd_alarm_arm(int fd, uint32_t id, JsonDocument& doc) {
    const char* profile;
    if (!alarm_profile_arg(fd, id, doc, &profile)) return;
    if (!profile[0]) profile = doc["args"]["mode"] | "";
    uint64_t open[kAlarmMaxSensors];
    uint8_t n = 0;
    const AlarmReply r = alarm_arm(profile, doc["args"]["force"] | false, open, &n);
    if (r == AlarmReply::BUSY) { send_err(fd, id, "an alarm is on: disarm first"); return; }
    if (r == AlarmReply::NO_PROFILE) { send_err(fd, id, "no such profile"); return; }
    JsonDocument d(psram_json());   // the open list runs to about 3 KB at 48 contacts: not from internal RAM
    d["armed"] = r == AlarmReply::OK;
    if (r == AlarmReply::OPEN) {
        JsonArray a = d["open"].to<JsonArray>();
        ZapDevice dev{};
        for (uint8_t i = 0; i < n; i++) {
            char s[19];
            snprintf(s, sizeof(s), "0x%016" PRIX64, open[i]);
            JsonObject o = a.add<JsonObject>();
            o["ieee"] = static_cast<const char*>(s);   // a pointer is copied (an array would be kept)
            if (zigbee_pool_snapshot(open[i], &dev) && dev.friendly_name[0])
                o["name"] = static_cast<const char*>(dev.friendly_name);
        }
    }
    reply_data(fd, id, d);
}

// {id?}: one profile; without it every intrusion profile is disarmed and the others are silenced.
static void cmd_alarm_disarm(int fd, uint32_t id, JsonDocument& doc) {
    const char* profile;
    if (!alarm_profile_arg(fd, id, doc, &profile)) return;
    reply_ok_or_err(fd, id, alarm_disarm(profile) == AlarmReply::OK, "no such profile");
}

// {id}: that profile's pending or triggered ends now.
static void cmd_alarm_silence(int fd, uint32_t id, JsonDocument& doc) {
    const char* profile;
    if (!alarm_profile_arg(fd, id, doc, &profile)) return;
    reply_ok_or_err(fd, id, alarm_silence(profile) == AlarmReply::OK, "no such profile");
}

// {config}: the whole config; "codes" left out keeps the stored ones. Refused while an alarm is running.
static void cmd_alarm_config_set(int fd, uint32_t id, JsonDocument& doc) {
    JsonVariantConst cfg = doc["args"]["config"];
    if (!cfg.is<JsonObjectConst>()) { send_err(fd, id, "missing config"); return; }
    const size_t n = measureJson(cfg);
    char* buf = static_cast<char*>(heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM));
    if (!buf) { send_err(fd, id, "oom"); return; }
    serializeJson(cfg, buf, n + 1);
    char err[160] = "";
    const bool ok = alarm_config_set(buf, n, err, sizeof(err));
    heap_caps_free(buf);
    reply_ok_or_err(fd, id, ok, err);
}

// ── zigbee.* (network settings + network reset) ───────────────────────
// This backend keeps its network in the esp-zigbee dataset and a build-time
// channel mask. Saving channel/key settings nobody reads told the owner
// something that did not happen (review F17), so they stay refused; a new
// network with new keys comes from `zigbee.reset` (review 2026-10-24 PB-06).
static void cmd_zigbee_settings_set(int fd, uint32_t id, JsonDocument& /*doc*/) {
    send_err(fd, id, "channel and network key settings are not available on this hub yet -- nothing was saved");
}
// Erases the device store (zhac_data) and nvs. The Zigbee network (zb_storage)
// stays, so the coordinator address it runs under stays too: joined devices
// know the coordinator by it, and on a network moved to another board it is
// the pin in nvs (esp_zigbee_backend.cpp kPinNs/kPinKey), not the radio's MAC
// (research 2026-11-18 A4). NVS is left shut, as the erase leaves it, so the
// restart's store flush cannot write old rules or states back.
static esp_err_t erase_storage_keeping_pin() {
    // From the partition bytes if NVS did not mount (full): the storage error this erase is offered for.
    const uint64_t pin = esp_zigbee_backend_coordinator_pin();
    // zhac_data (the device store, WC-04) first: a cut between the two erases
    // then finds the store gone, never the old devices coming back.
    esp_err_t e = ESP_OK;
    if (esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "zhac_data"))
        e = nvs_flash_erase_partition("zhac_data");
    if (e == ESP_OK) e = nvs_flash_erase();
    if (e != ESP_OK || !pin) return e;
    bool kept = false;
    if (nvs_flash_init() == ESP_OK) {
        nvs_handle_t h;
        if (nvs_open("zb_coord", NVS_READWRITE, &h) == ESP_OK) {
            kept = nvs_set_u64(h, "ieee", pin) == ESP_OK && nvs_commit(h) == ESP_OK;
            nvs_close(h);
        }
        nvs_flash_deinit();
    }
    if (!kept) ESP_LOGE(TAG, "storage erased, but the coordinator address could not be kept -- devices of a "
                             "network moved from another board may have to pair again");
    return ESP_OK;
}

// Erase the hub's storage on the owner's explicit request -- the boot path
// never does it by itself any more (see main.cpp). Gated like every command.
static void cmd_storage_reset(int fd, uint32_t id) {
    ESP_LOGW(TAG, "storage reset requested -- erasing NVS and restarting");
    const esp_err_t e = erase_storage_keeping_pin();
    reply_ok_or_err(fd, id, e == ESP_OK, esp_err_to_name(e));
    if (e != ESP_OK) return;
    vTaskDelay(pdMS_TO_TICKS(500));
    log_cloud_planned_restart(logcloud::Planned::Restart);
    esp_restart();
}

static void cmd_zigbee_reset(int fd, uint32_t id) {
    if (!zigbee_force_recommission()) {
        send_err(fd, id, "the Zigbee network reset could not be saved -- nothing was changed");
        return;
    }
    reply_ok_or_err(fd, id, true, nullptr);
    vTaskDelay(pdMS_TO_TICKS(500));
    log_cloud_planned_restart(logcloud::Planned::Restart);
    esp_restart();
}

#ifdef CONFIG_ZHAC_TEST_CRASH_CMD
// Test builds only (Kconfig ZHAC_TEST_CRASH_CMD; never in a release): a real store fault, so the cloud's crash
// report (log.tail with the core dump summary) can be checked on a hub. The address is read through a volatile
// so the compiler cannot turn the store into a trap instruction.
static void crash_task(void*) {
    vTaskDelay(pdMS_TO_TICKS(500));
    volatile uintptr_t bad = 0;
    *reinterpret_cast<volatile uint32_t*>(bad) = 1;
    vTaskDelete(nullptr);
}
static void cmd_debug_crash(int fd, uint32_t id) {
    ESP_LOGW(TAG, "debug.crash: crashing on purpose in 0.5 s");
    reply_ok_or_err(fd, id, true, nullptr);
    xTaskCreate(crash_task, "crash", 2048, nullptr, 2, nullptr);
}
#endif

// ── system.restart (plain reboot, nothing erased) ──────────────────────
// Settings → "Restart hub". Unlike cmd_storage_reset/cmd_zigbee_reset above,
// nothing is torn down first, so there is no reason to block the WS
// dispatcher for the 500 ms grace period: the delay + esp_restart() run on
// their own short-lived task instead, off the httpd/WS handler, after the
// reply is already on the wire. esp_restart() still runs the registered
// shutdown handler (main.cpp's flush_stores: rule store, shadow, device
// store), so device states and last_seen are saved same as any other reboot.
// Those flushes write NVS on this task's stack: 2 KB could overflow and turn a
// clean restart into a crash that loses the writes (research 2026-11-18 A3);
// TaskSupervisor gets 4 KB for the same work.
static constexpr uint32_t kRestartStack = 6144;
static void restart_task(void*) {
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}
static void cmd_system_restart(int fd, uint32_t id) {
    ESP_LOGI(TAG, "restart requested from the web UI");
    log_cloud_planned_restart(logcloud::Planned::Restart);
    reply_ok_or_err(fd, id, true, nullptr);
    if (xTaskCreate(restart_task, "restart", kRestartStack, nullptr, 2, nullptr) != pdPASS) {
        vTaskDelay(pdMS_TO_TICKS(500));   // task create (OOM) failed -- still honor the request
        esp_restart();
    }
}

// ── system.crash.get / system.crash.clear (R9) ──────────────────────────
// The core dump stored in flash, as the Info page shows it: {"present":false}, or the id, size, whether it caused this
// boot and its summary (task, pc, cause, elf). The dump itself is GET /api/system/coredump. Not relayed from the
// remote link (remote_allow.cpp does not list them). Not inlined, like cmd_hub_identify: their buffers would
// otherwise grow every command's frame in dispatch_envelope.
__attribute__((noinline)) static void cmd_system_crash_get(int fd, uint32_t id) {
    logcloud::CrashInfo ci;
    log_cloud_crash_info(&ci);
    char buf[400];   // the envelope (about 35 B) around crash_get_json (at most about 270 B)
    const int h = snprintf(buf, sizeof(buf), "{\"id\":%" PRIu32 ",\"ok\":true,\"data\":", id);
    const size_t n = logcloud::crash_get_json(buf + h, sizeof(buf) - h - 1, ci);
    if (!n) { send_err(fd, id, "failed"); return; }
    buf[h + n] = '}';
    ws_server_reply(fd, buf, h + n + 1);
}

// Erases the dump (a few hundred ms of flash) and forgets its summary; no dump stored still answers ok. The dump is not
// recoverable, so the page asks first.
__attribute__((noinline)) static void cmd_system_crash_clear(int fd, uint32_t id) {
    const bool ok = log_cloud_crash_clear();
    if (ok) ESP_LOGW(TAG, "core dump cleared from the web UI");
    else    ESP_LOGE(TAG, "core dump clear from the web UI failed");
    reply_ok_or_err(fd, id, ok, "erase failed");
}

// Dispatch a parsed command envelope. Shared by the local WS rx path and,
// when remote is enabled, the relay path via dispatch_envelope_for_remote().
static void dispatch_envelope(int fd, JsonDocument& doc) {
    uint32_t    id  = doc["id"]  | (uint32_t)0;
    const char* cmd = doc["cmd"] | (const char*)nullptr;
    if (!cmd) { send_err(fd, id, "missing cmd"); return; }

    // A browser socket that is not signed in must send {"cmd":"auth","args":
    // {"token":...}} before anything else runs -- the token rides a frame,
    // never the URL (as on the dual-chip S3). Its own flag decides, not the
    // sign-in setting: a socket opened while sign-in is off starts signed in,
    // and one left over from before sign-in was turned off is not let in
    // while its close is still queued (review 2026-10-24 HS-01). fd < 0 is the
    // remote relay, which has its own authentication.
    if (fd >= 0 && !ws_server_fd_is_authed(fd)) {
        const bool is_auth = std::strcmp(cmd, "auth") == 0;
        if (is_auth && auth_check_token(doc["args"]["token"] | "", fd)) {
            ws_server_fd_set_authed(fd);
            reply_auth_ok(fd, id);
        } else {
            send_err(fd, id, is_auth ? "auth failed" : "auth required");
        }
        return;
    }
    if (std::strcmp(cmd, "auth")               == 0) { reply_auth_ok(fd, id); return; }
    // The hub's own devices (Hub I/O, Alarm, Hub Sound) have no radio: Zigbee-only commands refuse them (spec §2).
    static constexpr const char* kZigbeeOnly[] = {"device.bind", "device.reinterview", "device.configure",
                                                  "device.groups.add", "device.groups.remove", "device.groups.refresh",
                                                  "device.ota.get", "device.ota.check", "device.ota.start",
                                                  "device.ota.policy.set"};
    for (const char* z : kZigbeeOnly) {
        if (std::strcmp(cmd, z) == 0 && local_dev_is(parse_ieee(doc["args"]["ieee"] | ""))) {
            send_err(fd, id, "a device on the hub itself: not a Zigbee device");
            return;
        }
    }
    if (std::strcmp(cmd, "ping")               == 0) { cmd_ping(fd, id);   return; }
    if (std::strcmp(cmd, "status")             == 0) { cmd_status(fd, id); return; }
    if (std::strcmp(cmd, "status.get")         == 0) { cmd_status(fd, id); return; }
    if (std::strcmp(cmd, "diag.tasks")         == 0) { cmd_diag_tasks(fd, id); return; }
    if (std::strcmp(cmd, "net.map.scan")       == 0) { cmd_net_map_scan(fd, id); return; }
    if (std::strcmp(cmd, "net.map.get")        == 0) { cmd_net_map_get(fd, id);  return; }
    if (std::strcmp(cmd, "net.map.passive")    == 0) { cmd_net_map_passive(fd, id); return; }
    if (std::strcmp(cmd, "time.set")           == 0) { cmd_time_set(fd, id, doc); return; }
    if (std::strcmp(cmd, "device.list")        == 0) { cmd_device_list(fd, id, doc);         return; }
    if (std::strcmp(cmd, "device.get")         == 0) { cmd_device_get(fd, id, doc);          return; }
    if (std::strcmp(cmd, "device.rename")      == 0) { cmd_device_rename(fd, id, doc);       return; }
    if (std::strcmp(cmd, "device.delete")      == 0) { cmd_device_delete(fd, id, doc);       return; }
    if (std::strcmp(cmd, "device.attr.set")    == 0) { cmd_device_attr_set(fd, id, doc);     return; }
    if (std::strcmp(cmd, "device.bind")        == 0) { cmd_device_bind(fd, id, doc);         return; }
    if (std::strcmp(cmd, "device.options.set") == 0) { cmd_device_options_set(fd, id, doc);  return; }
    if (std::strcmp(cmd, "device.ota.get")     == 0) { cmd_device_ota_get(fd, id, doc);         return; }
    if (std::strcmp(cmd, "device.ota.check")   == 0) { cmd_device_ota_check(fd, id, doc);       return; }
    if (std::strcmp(cmd, "device.ota.start")   == 0) { cmd_device_ota_start(fd, id, doc);       return; }
    if (std::strcmp(cmd, "device.ota.policy.set") == 0) { cmd_device_ota_policy_set(fd, id, doc); return; }
    if (std::strcmp(cmd, "settings.set")          == 0) { cmd_settings_set(fd, id, doc);          return; }
    if (std::strcmp(cmd, "token.rotate")          == 0) { cmd_token_rotate(fd, id);               return; }
    if (std::strcmp(cmd, "diagnostics.unhandled")     == 0) { cmd_diagnostics_unhandled(fd, id);   return; }
    if (std::strcmp(cmd, "diagnostics.unhandled.get") == 0) { cmd_diagnostics_unhandled(fd, id);   return; }
    if (std::strcmp(cmd, "alerts.get")            == 0) { cmd_alerts_get(fd, id);                 return; }
    if (std::strcmp(cmd, "alarm.get")             == 0) { cmd_alarm_get(fd, id);                  return; }
    if (std::strcmp(cmd, "alarm.arm")             == 0) { cmd_alarm_arm(fd, id, doc);             return; }
    if (std::strcmp(cmd, "alarm.disarm")          == 0) { cmd_alarm_disarm(fd, id, doc);          return; }
    if (std::strcmp(cmd, "alarm.silence")         == 0) { cmd_alarm_silence(fd, id, doc);         return; }
    if (std::strcmp(cmd, "alarm.config.set")      == 0) { cmd_alarm_config_set(fd, id, doc);      return; }
    if (std::strcmp(cmd, "group.list")            == 0) { cmd_group_list(fd, id);                  return; }
    if (std::strcmp(cmd, "group.create")          == 0) { cmd_group_create(fd, id, doc);           return; }
    if (std::strcmp(cmd, "group.get")             == 0) { cmd_group_get(fd, id, doc);              return; }
    if (std::strcmp(cmd, "group.update")          == 0) { cmd_group_update(fd, id, doc);           return; }
    if (std::strcmp(cmd, "group.delete")          == 0) { cmd_group_delete(fd, id, doc);           return; }
    if (std::strcmp(cmd, "group.cmd")             == 0) { cmd_group_cmd(fd, id, doc);              return; }
    if (std::strcmp(cmd, "net.status")            == 0) { cmd_net_status(fd, id);                  return; }
    // wifi.* kept registered for the shared SPA; see cmd_net_status above.
    if (std::strcmp(cmd, "wifi.status")           == 0) { cmd_wifi_status(fd, id);                 return; }
    if (std::strcmp(cmd, "wifi.scan")             == 0) { cmd_wifi_scan(fd, id);                   return; }
#ifdef CONFIG_ZHAC_WIFI_HOSTED
    if (std::strcmp(cmd, "wifi.connect")          == 0) { cmd_wifi_connect(fd, id, doc);           return; }
    if (std::strcmp(cmd, "wifi.disconnect")       == 0) { cmd_wifi_disconnect(fd, id);             return; }
#else
    if (std::strcmp(cmd, "wifi.connect")          == 0) { cmd_wifi_unsupported(fd, id);            return; }
    if (std::strcmp(cmd, "wifi.disconnect")       == 0) { cmd_wifi_unsupported(fd, id);            return; }
#endif
    if (std::strcmp(cmd, "logs.get")              == 0) { cmd_logs_get(fd, id);                    return; }
    if (std::strcmp(cmd, "device.reinterview") == 0) { cmd_device_reinterview(fd, id, doc);  return; }
    if (std::strcmp(cmd, "device.configure")   == 0) { cmd_device_configure(fd, id, doc);    return; }
    if (std::strcmp(cmd, "rule.list")          == 0) { cmd_rule_list(fd, id, doc);           return; }
    if (std::strcmp(cmd, "rule.check")         == 0) { cmd_rule_check(fd, id, doc);          return; }
    if (std::strcmp(cmd, "rule.create")        == 0) { cmd_rule_create(fd, id, doc);         return; }
    if (std::strcmp(cmd, "rule.update")        == 0) { cmd_rule_update(fd, id, doc);         return; }
    if (std::strcmp(cmd, "rule.enable")        == 0) { cmd_rule_enable(fd, id, doc);         return; }
    if (std::strcmp(cmd, "rule.delete")        == 0) { cmd_rule_delete(fd, id, doc);         return; }
    if (std::strcmp(cmd, "rule.run")           == 0) { cmd_rule_run(fd, id, doc);            return; }
    if (std::strcmp(cmd, "rules.status")       == 0) { cmd_rules_status(fd, id);             return; }
    if (std::strcmp(cmd, "script.list")        == 0) { cmd_script_list(fd, id);              return; }
    if (std::strcmp(cmd, "script.read")        == 0) { cmd_script_read(fd, id, doc);         return; }
    if (std::strcmp(cmd, "script.delete")      == 0) { cmd_script_delete(fd, id, doc);       return; }
    if (std::strcmp(cmd, "script.run")         == 0) { cmd_script_run(fd, id, doc);          return; }
    if (std::strcmp(cmd, "script.check")       == 0) { cmd_script_check(fd, id, doc);        return; }
    if (std::strcmp(cmd, "script.part")        == 0) { cmd_script_part(fd, id, doc);         return; }
    if (std::strcmp(cmd, "script.write")       == 0) { cmd_script_write(fd, id, doc);        return; }
    if (std::strcmp(cmd, "script.reload")      == 0) { cmd_script_reload(fd, id);            return; }
    if (std::strcmp(cmd, "zigbee.settings.set") == 0) { cmd_zigbee_settings_set(fd, id, doc); return; }
    if (std::strcmp(cmd, "zigbee.reset")        == 0) { cmd_zigbee_reset(fd, id);             return; }
    if (std::strcmp(cmd, "system.storage_reset") == 0) { cmd_storage_reset(fd, id);           return; }
    if (std::strcmp(cmd, "system.restart")       == 0) { cmd_system_restart(fd, id);          return; }
    if (std::strcmp(cmd, "system.crash.get")     == 0) { cmd_system_crash_get(fd, id);        return; }
    if (std::strcmp(cmd, "system.crash.clear")   == 0) { cmd_system_crash_clear(fd, id);      return; }
#ifdef CONFIG_ZHAC_TEST_CRASH_CMD
    if (std::strcmp(cmd, "debug.crash")          == 0) { cmd_debug_crash(fd, id);             return; }
#endif
    if (std::strcmp(cmd, "zigbee.permit_join")  == 0) { cmd_zigbee_permit_join(fd, id, doc);  return; }
    if (std::strcmp(cmd, "zigbee.permit_join.status") == 0) { cmd_zigbee_permit_join_status(fd, id); return; }
    if (std::strcmp(cmd, "zigbee.install_code.add") == 0) { cmd_zigbee_install_code_add(fd, id, doc); return; }
    if (std::strcmp(cmd, "hub.identify")        == 0) { cmd_hub_identify(fd, id); return; }
    if (std::strcmp(cmd, "uplink.get")          == 0) { cmd_uplink_get(fd, id);              return; }
    if (std::strcmp(cmd, "ota.update")          == 0) { cmd_ota_update(fd, id, doc);         return; }
    if (std::strcmp(cmd, "device.groups.list")  == 0) { cmd_device_groups_list(fd, id, doc);  return; }
    if (std::strcmp(cmd, "device.groups.add")   == 0) { cmd_device_groups_add_remove(fd, id, doc, false); return; }
    if (std::strcmp(cmd, "device.groups.remove")== 0) { cmd_device_groups_add_remove(fd, id, doc, true);  return; }
    if (std::strcmp(cmd, "device.groups.refresh")==0) { cmd_device_groups_refresh(fd, id, doc); return; }
    if (std::strcmp(cmd, "groups.all")          == 0) { cmd_groups_all(fd, id);               return; }
#ifdef CONFIG_ZHAC_REMOTE_CLIENT_ENABLE
    if (std::strcmp(cmd, "remote.status")      == 0) { cmd_remote_status(fd, id);            return; }
    if (std::strcmp(cmd, "remote.connect")     == 0) { cmd_remote_connect(fd, id, doc);      return; }
    if (std::strcmp(cmd, "remote.disconnect")  == 0) { cmd_remote_disconnect(fd, id, doc);   return; }
#endif
    send_err(fd, id, "unknown cmd");
}

static void ws_rx(int fd, const char* data, size_t len) {
    // PSRAM pools for every command: a frame may be 32 KB (alarm.config.set), and its document several times that.
    JsonDocument doc(psram_json());
    if (deserializeJson(doc, data, len)) { send_err(fd, 0, "bad json"); return; }
    dispatch_envelope(fd, doc);
}

#ifdef CONFIG_ZHAC_REMOTE_CLIENT_ENABLE
// Relay-delivered command (fd == REMOTE_VIRTUAL_FD). The reply routes back to
// the remote send-hook registered in remote_client_init().
extern "C" void dispatch_envelope_for_remote(int fd, JsonDocument& doc) {
    dispatch_envelope(fd, doc);
}

// The relay passes script.write / run / reload and system.restart only while this hub's own page has
// "Allow script changes from the cloud" on (spec 2026-10-05 §3.1). Overrides remote_client's weak
// default (false). Both overrides must stay in THIS object: it also defines dispatch_envelope_for_remote,
// which remote_client.cpp calls, so the linker always pulls it in. A strong definition in an object
// nothing references is never extracted from its archive, and the weak default silently wins.
extern "C" bool remote_scripts_allowed(void) { return sys_remote_scripts(); }
// "Cloud control" and "Allow the cloud to disarm the alarm" (review 2026-11-26 HL-03, HL-02), read for every cloud
// command, so a change on the hub page applies to the next one. One line each: test/host/switch cuts them out.
extern "C" remote_level_t remote_level_now(void) { return static_cast<remote_level_t>(sys_remote_level()); }
extern "C" bool remote_alarm_allowed(void) { return sys_remote_alarm(); }
// The Alarm device the gate guards, and its name now (a rule may name it instead of giving its IEEE).
extern "C" uint64_t remote_alarm_ieee(void) { return kAlarmIeee; }
extern "C" size_t remote_alarm_name(char* out, size_t cap) {
    if (!out || !cap) return 0;
    out[0] = '\0';
    struct Out { char* s; size_t cap; } o{out, cap};
    zigbee_pool_with_device(kAlarmIeee, [](ZapDevice* d, void* p) {
        auto* t = static_cast<Out*>(p);
        snprintf(t->s, t->cap, "%.*s", static_cast<int>(sizeof(d->friendly_name)), d->friendly_name);
    }, &o);
    return std::strlen(out);
}
// group.cmd sets every member of the group (api_groups.cpp group_cmd, the same record): does group `id` hold `ieee`?
extern "C" bool remote_group_has(uint16_t id, uint64_t ieee) {
    GrpRecord g{};
    if (!grp_find(id, g)) return false;
    for (uint8_t i = 0; i < g.member_count && i < GRP_MAX_MEMBERS; i++)
        if (g.members[i].ieee == ieee) return true;
    return false;
}
// Each cloud write to the Alarm device the hub took raises the owner's alert (HL-02), naming the account id the
// relay checked (final review 2026-11-27 Minor 3).
extern "C" void remote_alarm_changed(const char* key, const char* value, const char* by) {
    alarm_cloud_changed(key, value, by);
}
// With the alarm switch off, the cloud's arm passes only when it stops no other profile (final review 2026-11-27
// Critical 1).
extern "C" bool remote_alarm_arm_replaces(const char* id) { return alarm_arm_replaces(id); }
// rule.run from the cloud (final review 2026-11-27): the stored text remote_allow reads as a rule save's. The slot
// lives on task_remote's stack only until the gate has read it, before the dispatch.
extern "C" size_t remote_rule_text(uint16_t id, char* out, size_t cap) {
    RuleSlot s;
    if (cap) out[0] = '\0';
    if (!id || !rule_store_load(id, &s) || !s.src_len) return 0;
    const size_t n = s.src_len < sizeof(s.src) ? s.src_len : sizeof(s.src);
    if (cap) snprintf(out, cap, "%.*s", static_cast<int>(n), reinterpret_cast<const char*>(s.src));
    return n;
}

// remote.auth's extra fields (§3.6): the caps and the switch. Overrides remote_client's weak default
// (none), which dual-chip and mono keep, so the cloud treats those as read-only.
extern "C" size_t remote_hello_extra(char* out, size_t cap) {
    int n = snprintf(out, cap, ",\"caps\":%s,\"remote_scripts\":%s,\"log_to_cloud\":\"%s\"", kRemoteCapsJson,
                     sys_remote_scripts() ? "true" : "false", log_level_now());
    // The LAN address, so the cloud knows where the local web UI is (research 2026-11-18 A9): the cable's,
    // else Wi-Fi's (P1 review 2026-11-19 #4). A new address breaks the link, and the reconnect sends it again.
    NetStatus net{};
    eth_get_status(&net);
    const char* ip = net.ip;
#ifdef CONFIG_ZHAC_WIFI_HOSTED
    WifiStatus w{};
    if (!ip[0]) {
        wifi_hosted_status(&w);
        ip = w.ip;
    }
#endif
    if (n > 0 && (size_t)n < cap && ip[0]) n += snprintf(out + n, cap - n, ",\"lan_ip\":\"%s\"", ip);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}
#endif

// ── Outbound push: event_bus → ws_server_broadcast ──────────────────────
//
// Subscribers run on the event_bus dispatch task; the broadcast call
// is non-blocking (lwip_send) but acquires the ws_server mutex briefly
// to walk the client list. Cheap enough for the 1-10 events/s steady
// state we expect with 20-30 devices.
//
// `value` is rendered as integer or string depending on val_type so
// the SPA doesn't have to guess. Numeric reasonable for state/level
// and string for action attrs.

static void on_zcl_attr(const Event& e) {
    if (!push_listeners()) return;
    const auto& z = *reinterpret_cast<const ZclAttrEvent*>(e.data);
    JsonDocument d(psram_json());                  // payload of the "attr.changed" push (a long text: PSRAM)
    char ieee_s[20];
    snprintf(ieee_s, sizeof(ieee_s), "0x%016" PRIX64, z.ieee);
    d["ieee"]     = ieee_s;
    d["key"]      = z.key;
    // str_val need not end in NUL (ATTR_STR_MAX bytes exactly): device_shadow_text
    // stops there, and gives a long text whole (C10) -- or nothing, then no push.
    ShadowText sval;
    if (z.val_type == VAL_STR && !device_shadow_text(z.ieee, z.key, z.str_val, &sval)) return;
    switch (z.val_type) {
        case VAL_INT:
        case VAL_BOOL:  d["value"] = z.int_val; break;
        case VAL_STR:   set_shadow_text(d["value"], sval); break;   // JSON-marked text as JSON
        case VAL_FLOAT: d["value"] = static_cast<float>(z.int_val) / 100.0f; break;  // stored x100
        default: break;
    }
    d["nwk"]      = z.nwk;
    d["ep"]       = z.ep;
    d["cluster"]  = z.cluster;
    d["attr_id"]  = z.attr_id;
    // The web UI takes this as the device's "last seen". Left out while the
    // clock is unset, so the UI keeps the value it has.
    if (const uint32_t t = esp_zigbee_backend_wall_clock_s()) d["ts"] = t;
    // A 47-character key and a 95-byte text with room for escapes on the stack; a long text (up to 1023 bytes,
    // escapes doubling it) in PSRAM sized to it, not on the event bus pump's stack.
    char small[512];
    const size_t need = measureJson(d) + 1;
    char* buf = need <= sizeof(small) ? small : static_cast<char*>(heap_caps_malloc(need, MALLOC_CAP_SPIRAM));
    if (!buf) return;
    const size_t cap = need <= sizeof(small) ? sizeof(small) : need;
    const size_t n = serializeJson(d, buf, cap);
    // A keypad PIN reaches the hub page with its press, never the cloud: it disarms the alarm.
    if (n > 0 && n < cap) push_event("attr.changed", buf, n, !zcl_attr_key_is_secret(z.key));   // never cut JSON
    if (buf != small) heap_caps_free(buf);
}

// The hub dropped a stored value (device_shadow_remove_attr): the hub page and the cloud drop it too. Unless it has come
// again meanwhile: the bus hands each type of event over in turn, so its attr.changed may already be out.
static void on_attr_removed(const Event& e) {
    if (!push_listeners()) return;
    const auto& z = *reinterpret_cast<const ZclAttrEvent*>(e.data);
    ShadowAttr now;
    if (device_shadow_get_attr(z.ieee, z.key, &now)) return;
    char ieee_s[20];
    snprintf(ieee_s, sizeof(ieee_s), "0x%016" PRIX64, z.ieee);
    JsonDocument p;
    p["ieee"] = ieee_s;
    p["key"]  = z.key;
    ws_push("attr.removed", p);
}

static void on_device_join(const Event& e) {
    if (!push_listeners()) return;
    // DEVICE_JOIN payload starts with ieee + friendly name; encode the
    // standard layout used by zigbee_mgr.
    struct __attribute__((packed)) JoinPayload {
        uint64_t ieee;
        char     friendly[30];
    };
    const auto& j = *reinterpret_cast<const JoinPayload*>(e.data);
    char buf[192];
    const int n = snprintf(buf, sizeof(buf),
                     "{\"ieee\":\"0x%016" PRIX64 "\",\"friendly\":\"%.*s\",\"name\":\"%.*s\"}",
                     j.ieee, (int)sizeof(j.friendly), j.friendly,
                     (int)sizeof(j.friendly), j.friendly);
    if (n > 0 && (size_t)n < sizeof(buf)) push_event("device.added", buf, (size_t)n);
}

static void on_device_leave(const Event& e) {
    if (!push_listeners()) return;
    uint64_t ieee = 0;
    std::memcpy(&ieee, e.data, sizeof(ieee));
    char buf[48];
    const int n = snprintf(buf, sizeof(buf), "{\"ieee\":\"0x%016" PRIX64 "\"}", ieee);
    if (n > 0 && (size_t)n < sizeof(buf)) push_event("device.removed", buf, (size_t)n);
}

// A device's availability, for the hub page and the cloud, as an attr.bulk entry with no attrs (both merge it as is).
// DEVICE_SEEN: it ended a long silence, usually by answering an availability ping, which changes no state and so
// sends no attr.changed -- its new last_seen (when there is a clock) the way zigbee2mqtt publishes last_seen, and
// online again. DEVICE_OFFLINE: it was silent too long, an hour with its ping unanswered or 48 h when it is not
// pinged (research 2026-11-18 B7; owner 2026-11-27).
static void on_device_availability(const Event& e) {
    if (!push_listeners()) return;
    uint64_t ieee = 0;
    std::memcpy(&ieee, e.data, sizeof(ieee));
    const bool seen = e.type == EventType::DEVICE_SEEN;
    char at[24] = "";
    if (const uint32_t t = seen ? esp_zigbee_backend_wall_clock_s() : 0)
        snprintf(at, sizeof(at), ",\"last_seen\":%" PRIu32, t);
    char buf[112];
    const int n = snprintf(buf, sizeof(buf), "[{\"ieee\":\"0x%016" PRIX64 "\"%s,\"offline\":%s,\"attrs\":{}}]",
                           ieee, at, seen ? "false" : "true");
    if (n > 0 && (size_t)n < sizeof(buf)) push_event("attr.bulk", buf, (size_t)n);
}

// Rules changed by any door (WebSocket, REST, a backup restore) -> one push,
// built here from the store so REST edits reach open tabs and the relay too.
// rule.added / rule.updated carry the row rule.list carries (rule_row_json: escaped, UTF-8-safe, in a
// PSRAM buffer): ArduinoJson wrote a name cut inside a character as raw bytes, and that one frame closed
// the cloud link (Tomcat 1007) and every hub-page tab; a 1 KB stack buffer also dropped a long rule's push.
static void on_rule_changed(const Event& e) {
    if (!push_listeners()) return;
    RuleChangedEvent c{};
    std::memcpy(&c, e.data, sizeof(c));
    if (c.change == RULE_CHANGE_DELETED) {
        JsonDocument p;
        p["id"] = c.rule_id;
        ws_push("rule.deleted", p);
        return;
    }
    auto* s = new (std::nothrow) RuleSlot{};
    char* row = static_cast<char*>(heap_caps_malloc(kRuleRowCap, MALLOC_CAP_SPIRAM));
    if (s && row && rule_store_load(c.rule_id, s)) {
        if (const size_t n = rule_row_json(*s, row, kRuleRowCap)) {
            push_event(c.change == RULE_CHANGE_ADDED ? "rule.added" : "rule.updated", row, n);
        }
    }
    heap_caps_free(row);
    delete s;
}

// script.error {name, line, message} (§3.6): lua_engine's error hook, on TaskLua, at most once per script
// per 10 s. Built with JsonWriter: Lua's text can quote any byte, and one invalid UTF-8 byte in a
// WebSocket text frame closes the socket (the hub page's and the cloud's). The name is not to be trusted
// either: a script can forge the `[string "<name>"]:` prefix with error(msg, 0), so only a name the hub
// could have stored is reported, else "".
static void on_script_error(const char* name, int line, const char* message) {
    if (!push_listeners()) return;
    if (!remote_script_name_ok(name)) name = "";
    char buf[1024];
    JsonWriter w(buf, sizeof(buf));
    w.raw("{\"name\":\"").str(name, 24).fmt("\",\"line\":%d,\"message\":\"", line).str(message, 120).raw("\"}");
    if (const size_t n = w.finish()) push_event("script.error", buf, n);
}

void ws_bridge_install() {
    ws_server_set_rx_callback(ws_rx);
    event_bus_subscribe(EventType::ZCL_ATTR,    on_zcl_attr);
    // Command-driven optimistic changes ride the same forwarder → WS + relay so
    // no-report devices reflect in the SPA + cloud. The rule engine ignores it
    // (subscribes to ZCL_ATTR only). Mirrors main-core hap_dispatch.
    event_bus_subscribe(EventType::SHADOW_OPTIMISTIC, on_zcl_attr);
    event_bus_subscribe(EventType::ATTR_REMOVED, on_attr_removed, nullptr, 32);   // one Re-interview can drop many
    event_bus_subscribe(EventType::DEVICE_JOIN, on_device_join);
    event_bus_subscribe(EventType::DEVICE_LEAVE, on_device_leave);
    event_bus_subscribe(EventType::DEVICE_SEEN, on_device_availability);
    event_bus_subscribe(EventType::DEVICE_OFFLINE, on_device_availability, nullptr, 4);   // at most 4 per ping tick
    event_bus_subscribe(EventType::RULE_CHANGED, on_rule_changed);
    esp_zb_netmap_set_listener(on_netmap_event);
    esp_zb_linkstat_set_thresholds(sys_link_thresholds());   // R8: the saved weak-link limits (sys_state_init ran at boot)
    lua_engine_set_error_hook(on_script_error);
    ESP_LOGI(TAG, "WS rx (ping / status / device.{list,get,rename,delete,"
                   "attr.set,bind,reinterview,configure}) + "
                   "push (zcl_attr / device_join / device_leave) wired");
}
