// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// api_devices.cpp — device REST surface (read + admin).
//
//   GET  /api/devices                    — list pool + shadow attrs
//   POST /api/permit_join                — open network ({"duration": N})
//   POST /api/device_state               — set attr ({"ieee":"0x..","key":"state","value":1})
//
// All direct in-process calls. No HAP, no roundtrip. JSON I/O via
// ArduinoJson against bounded buffers.
#include "auth.h"
#include "http_body.h"
#include "api_devices.h"
#include "device_options.h"
#include "devlist_page.h"      // kDeviceLabelCap
#include "transition_arg.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "device_cmd.h"
#include "device_cmd_json.h"
#include "ArduinoJson.h"
#include "psram_json.h"
#include "json_text.h"

#include "radio_state.h"
#include "zigbee_mgr.h"
#include "zigbee_configure_queue.h"
#include "zigbee_pool.h"
#include "device_shadow.h"
#include "zhc_adapter.h"
#include "zap_common.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static const char* TAG = "api_devices";

// Helper — parse "0x001234567890ABCD" → uint64_t. Returns 0 on bad input.
static uint64_t parse_ieee(const char* s) {
    if (!s) return 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    return (uint64_t)strtoull(s, nullptr, 16);
}

// Helper — format IEEE as "0xHHHHHHHHHHHHHHHH".
static void fmt_ieee(uint64_t ieee, char* out, size_t cap) {
    snprintf(out, cap, "0x%016" PRIX64, ieee);
}

// ── GET /api/devices ────────────────────────────────────────────────────
//
// Streams the device list directly to the response — the JSON can grow
// past 4 KB once attrs are emitted, so we don't buffer the entire doc.
// One device per chunk keeps peak heap small.
static esp_err_t handle_get_devices(httpd_req_t* req) {
    httpd_resp_set_type(req, "application/json");
    // Copy the pool under its lock, then serialize and send from the copy:
    // a slow HTTP client must never hold up device reports and rules.
    zigbee_pool_lock();
    const uint16_t cnt = pool_count();
    ZapDevice* snap = cnt ? static_cast<ZapDevice*>(
        heap_caps_malloc(sizeof(ZapDevice) * cnt, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) : nullptr;
    uint16_t n_snap = 0;
    if (snap) {
        ZapDevice* pool = pool_all();
        for (uint16_t i = 0; i < cnt; i++)
            if (!zap_dev_is_removed(&pool[i])) snap[n_snap++] = pool[i];
    }
    zigbee_pool_unlock();
    if (cnt && !snap) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    httpd_resp_sendstr_chunk(req, "[");
    bool first = true;
    for (uint16_t i = 0; i < n_snap; i++) {
        const ZapDevice& d = snap[i];

        JsonDocument doc(psram_json());   // a row of up to 255 keys, ~40 KB: PSRAM pools, not internal RAM
        char ieee_s[19];
        fmt_ieee(d.ieee_addr, ieee_s, sizeof(ieee_s));
        doc["ieee"]         = ieee_s;
        doc["nwk"]          = d.nwk_addr;
        doc["friendly"]     = d.friendly_name;
        // Friendly definition labels with raw fallback, matching the WS
        // device.list contract — the SPA's device table reads `vendor`, so a
        // row carrying only `manufacturer` renders that column as "—".
        char vendor_buf[kDeviceLabelCap] = {};
        char model_buf[kDeviceLabelCap]  = {};
        zhac_adapter_resolve_labels(d.model_id, d.manufacturer_name,
                                    vendor_buf, sizeof(vendor_buf),
                                    model_buf,  sizeof(model_buf), d.ieee_addr);
        doc["model"]        = model_buf[0] ? (const char*)model_buf
                                           : (const char*)d.model_id;
        doc["vendor"]       = vendor_buf[0] ? (const char*)vendor_buf
                                            : (const char*)d.manufacturer_name;
        doc["manufacturer"] = d.manufacturer_name;
        doc["model_id"]     = d.model_id;
        doc["last_seen"]    = d.last_seen;
        // Parity with the WS device.list row, which already carried these.
        // A REST consumer had no way to see signal strength, battery or
        // endpoint count at all.
        doc["lqi"]          = d.link_quality;
        doc["battery"]      = d.battery_pct;
        doc["power_source"] = d.power_source;
        doc["ep_count"]     = d.endpoint_count;

        // Endpoints array
        JsonArray eps = doc["endpoints"].to<JsonArray>();
        for (uint8_t e = 0; e < d.endpoint_count && e < 8; e++) {
            eps.add(d.endpoints[e]);
        }

        // Shadow attrs — every key the device holds (up to 320): a PSRAM copy, not a stack array.
        uint16_t n = 0;
        ShadowAttr* sa = device_shadow_copy_attrs(d.ieee_addr, &n);
        shadow_attrs_json(doc["attrs"].to<JsonObject>(), d.ieee_addr, sa, n);   // as WS device.get (json_text.h)
        free(sa);

        // Sized to the row: a device's attributes with string values outgrow
        // a fixed 1 KB, and the row went out cut off (review F30).
        const size_t cap = measureJson(doc) + 1;
        char* chunk = doc.overflowed() ? nullptr : static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM));
        if (!chunk) {   // skip the row rather than send half of it
            ESP_LOGW(TAG, "GET /api/devices %s: no memory for its row (%u B), left out", ieee_s, (unsigned)cap);
            continue;
        }
        const size_t len = serializeJson(doc, chunk, cap);
        if (!first) httpd_resp_sendstr_chunk(req, ",");
        first = false;
        httpd_resp_send_chunk(req, chunk, len);
        heap_caps_free(chunk);
    }
    httpd_resp_sendstr_chunk(req, "]");
    httpd_resp_sendstr_chunk(req, nullptr);  // terminate chunked response
    heap_caps_free(snap);
    return ESP_OK;
}

// ── POST /api/device/reinterview ────────────────────────────────────────
//
// Body: {"ieee":"0x..."}. Re-runs the full ZNP interview (Active EP,
// Simple Desc, Basic-cluster reads); when interview completes the
// zigbee_configure_queue picks up the device and fires
// `zhac_adapter_configure` which walks the def's bindings + reports
// + config_steps (read-on-join etc.).
//
// Use for: paired devices that joined before the def gained a
// configure pipeline (e.g. ZG-204Z paired before sensitivity /
// keep_time landed) — they won't auto-refire configure on flash
// since they never re-join. The SPA "Reinterview" button hits this.
static esp_err_t handle_device_reinterview(httpd_req_t* req) {
    char buf[64];
    int n = http_read_body(req, buf, sizeof(buf));
    if (n <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body");
        return ESP_FAIL;
    }
    buf[n] = '\0';

    JsonDocument doc;
    if (deserializeJson(doc, buf, n)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad json");
        return ESP_FAIL;
    }
    const char* ieee_s = doc["ieee"] | (const char*)nullptr;
    if (!ieee_s || ieee_s[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing ieee");
        return ESP_FAIL;
    }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad ieee");
        return ESP_FAIL;
    }
    const bool ok = zigbee_interview_trigger(ieee);
    httpd_resp_set_type(req, "application/json");
    if (ok) {
        ESP_LOGI(TAG, "interview retriggered for 0x%016" PRIX64, ieee);
        return httpd_resp_sendstr(req, "{\"ok\":true}");
    }
    return httpd_resp_sendstr(req, "{\"ok\":false,\"err\":\"unknown or sleepy\"}");
}

// ── Manual configure (WS device.configure, POST /api/device/configure) ──
//
// Queued to the configure worker, never run here: a configure waits up to
// 10 s for each report's answer (research 2026-11-18 A5) and for each bind,
// which on the web server's only task froze every page and could reach the
// supervisor's 3-minute restart (P1 review 2026-11-19). The device starts
// fresh -- PENDING, no failed tries -- so a configured device runs again and
// one that gave up gets its tries back (esp_zb_configure_kick.h). The outcome
// shows in its configure state. false: unknown, or never interviewed.
bool device_configure_request(uint64_t ieee) {
    zigbee_pool_lock();
    ZapDevice* dev = pool_find_by_ieee(ieee);
    const bool known = dev && dev->model_id[0] != '\0';
    if (known) {
        dev->configure_state    = static_cast<uint8_t>(ConfigureState::PENDING);
        dev->configure_attempts = 0;
    }
    zigbee_pool_unlock();
    if (known) zigbee_configure_enqueue(ieee);
    return known;
}

// ── POST /api/device/configure ──────────────────────────────────────────
//
// Body: {"ieee":"0x..."}. Re-runs ONLY the configure pipeline (bindings +
// reports + config_steps) without redoing the full interview. Faster than
// reinterview when the def has just gained new config_steps and the
// device is awake. The interview-derived (model_id, manufacturer_name)
// must already be cached from the original join.
static esp_err_t handle_device_configure(httpd_req_t* req) {
    char buf[64];
    int n = http_read_body(req, buf, sizeof(buf));
    if (n <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body");
        return ESP_FAIL;
    }
    buf[n] = '\0';

    JsonDocument doc;
    if (deserializeJson(doc, buf, n)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad json");
        return ESP_FAIL;
    }
    const char* ieee_s = doc["ieee"] | (const char*)nullptr;
    if (!ieee_s) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing ieee");
        return ESP_FAIL;
    }
    uint64_t ieee = parse_ieee(ieee_s);
    if (!device_configure_request(ieee)) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND,
                             "device unknown or never interviewed");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "configure queued for 0x%016" PRIX64, ieee);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"queued\":true}");
}

// ── POST /api/permit_join ───────────────────────────────────────────────
//
// Body: {"duration": 60}. Range checked against Zigbee spec (0–254).
static esp_err_t handle_permit_join(httpd_req_t* req) {
    char buf[64];
    int n = http_read_body(req, buf, sizeof(buf));
    if (n <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body");
        return ESP_FAIL;
    }
    buf[n] = '\0';

    JsonDocument doc;
    if (deserializeJson(doc, buf, n)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad json");
        return ESP_FAIL;
    }
    int duration = doc["duration"] | -1;
    if (duration < 0 || duration > 254) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "duration 0-254");
        return ESP_FAIL;
    }
    // device_cmd, not the backend directly: it records the deadline the WS
    // `zigbee.permit_join.status` poll reads, so the UI learns the window is open.
    bool ok = device_cmd_permit_join((uint8_t)duration) == DEVCMD_OK;
    httpd_resp_set_type(req, "application/json");
    if (ok) {
        char r[48];
        int rl = snprintf(r, sizeof(r),
                          "{\"ok\":true,\"duration\":%d}", duration);
        return httpd_resp_send(req, r, rl);
    }
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "permit_join failed");
    return ESP_FAIL;
}

// ── POST /api/device_state ──────────────────────────────────────────────
//
// Body: {"ieee":"0x...","key":"state","value":1,"transition"?:2.5}. Sets a single
// numeric/bool attribute on a device via zhc_adapter. Use
// {"value":0} or {"value":1} for state/on_off; numeric keys (brightness,
// color_temp, …) accept their full range. `transition` is a light's fade for
// this command in seconds (0..6553.4); without it the device's option applies.
static esp_err_t handle_device_state(httpd_req_t* req) {
    // A value up to ZHAC_TEXT_MAX - 1 bytes (a schedule, an object as JSON text; C10), its escapes doubling it,
    // with the rest of the body: in PSRAM, not on the httpd task's stack.
    constexpr size_t kBodyCap = 2 * ZHAC_TEXT_MAX + 256;
    struct Body { char* p; ~Body() { heap_caps_free(p); } } body{static_cast<char*>(heap_caps_malloc(kBodyCap, MALLOC_CAP_SPIRAM))};
    char* buf = body.p;
    int n = buf ? http_read_body(req, buf, kBodyCap) : -1;
    if (n <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body");
        return ESP_FAIL;
    }
    buf[n] = '\0';

    JsonDocument doc(psram_json());   // a value up to 1023 bytes: in PSRAM, not internal RAM (C10 fix round 1, M6)
    if (deserializeJson(doc, buf, n)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad json");
        return ESP_FAIL;
    }
    const char* ieee_s = doc["ieee"]  | (const char*)nullptr;
    const char* key    = doc["key"]   | (const char*)nullptr;
    // "values" {key: value, ...} instead of key / value: ONE set message of several keys (z2m's
    // {"gradient": [...], "gradient_style": "linear"}, W6-T2); the answer is the first failure.
    const JsonVariantConst values = doc["values"];
    if (!ieee_s || (!key && !values.is<JsonObjectConst>())) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing ieee or key");
        return ESP_FAIL;
    }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad ieee");
        return ESP_FAIL;
    }

    // One attribute-set path for every transport (device_cmd): pool snapshot,
    // value dispatch, optimistic shadow and the result words live there.
    DevCmdValue val;
    DevCmdText  text;   // an object or array value goes to the converter as its JSON text (C10)
    if (key && !device_cmd_value_from_json(doc["value"], &val, &text)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, device_cmd_result_str(DEVCMD_BAD_VALUE));
        return ESP_FAIL;
    }
    int32_t transition_ds;   // optional "transition", seconds 0..6553.4; absent or null: the device's option
    if (!transition_arg(doc["transition"], &transition_ds)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, device_cmd_result_str(DEVCMD_BAD_VALUE));
        return ESP_FAIL;
    }
    char queued[96] = "";   // a message's keys queued all the same when a later one failed (W6-B fix round 4, m-g)
    const DevCmdResult r = key ? device_cmd_set_attr_ex(ieee, 0, key, &val, transition_ds)
                               : device_cmd_set_json(ieee, values, transition_ds, queued, sizeof(queued));
    httpd_resp_set_type(req, "application/json");
    if (r == DEVCMD_OK) return httpd_resp_sendstr(req, "{\"ok\":true}");
    // Taken, not done: a Shelly RPC setting the hub sends in the background, shown once the device confirms.
    if (r == DEVCMD_QUEUED) {
        httpd_resp_set_status(req, "202 Accepted");
        return httpd_resp_sendstr(req, "{\"ok\":true,\"status\":\"queued\"}");
    }
    char why[192];
    std::snprintf(why, sizeof(why), "%s%s%s", device_cmd_result_str(r), queued[0] ? "; queued, will still apply: " : "",
                  queued);
    if (r == DEVCMD_NOT_FOUND) { httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, why); return ESP_FAIL; }
    if (r == DEVCMD_BAD_COLOUR || r == DEVCMD_BAD_VALUE || r == DEVCMD_BAD_ARGS || r == DEVCMD_TIMER_ORDER ||
        r == DEVCMD_TOO_LONG) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, why); return ESP_FAIL; }
    // A conflict with the hub's own state: no room for one more timer, or for one more kept value (the shadow's
    // table full, DEVCMD_NOT_KEPT; C10 review M9): 409. The hub out of memory for the message (DEVCMD_NO_MEMORY,
    // nothing sent; W6-T2), or busy with four Shelly RPC settings already (DEVCMD_BUSY; W6-B fix round 3): 503, try
    // again. Neither is in httpd_err_code_t: the same reply by hand.
    // An "on for" timer the hub could not save (DEVCMD_NOT_SAVED, review 2026-12-16 R02): 503 as well.
    const char* const status = (r == DEVCMD_TIMER_FULL || r == DEVCMD_NOT_KEPT)  ? "409 Conflict"
                             : (r == DEVCMD_NO_MEMORY || r == DEVCMD_BUSY || r == DEVCMD_NOT_SAVED) ? "503 Service Unavailable"
                                                                                 : nullptr;
    if (status) {
        httpd_resp_set_status(req, status);
        httpd_resp_set_type(req, HTTPD_TYPE_TEXT);
        httpd_resp_sendstr(req, why);
        return ESP_FAIL;
    }
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, why);
    return ESP_FAIL;
}

// ── POST /api/device/options ─────────────────────────────────────────────
//
// Body: {"ieee":"0x..","occupancy_timeout"?,"debounce_ms"?,
//        "flood_protection"?,"throttle_ms"?,"no_occupancy_since"?,"transition"?}. Per-device runtime options;
// applied to device_shadow directly (single chip — no DEVICE_OPTIONS_SET HAP
// hop) and persisted to NVS so they survive reboot.
static esp_err_t handle_device_options(httpd_req_t* req) {
    char buf[256];
    int n = http_read_body(req, buf, sizeof(buf));
    if (n <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body");
        return ESP_FAIL;
    }
    buf[n] = '\0';

    JsonDocument doc;
    if (deserializeJson(doc, buf, n)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad json");
        return ESP_FAIL;
    }
    const char* ieee_s = doc["ieee"] | (const char*)nullptr;
    if (!ieee_s) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing ieee");
        return ESP_FAIL;
    }
    uint64_t ieee = parse_ieee(ieee_s);
    if (ieee == 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad ieee");
        return ESP_FAIL;
    }

    bool ok = device_options_set(ieee, buf, (size_t)n);
    httpd_resp_set_type(req, "application/json");
    if (ok) {
        return httpd_resp_sendstr(req, "{\"ok\":true}");
    }
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "options apply failed");
    return ESP_FAIL;
}

bool api_devices_register(httpd_handle_t hd) {
    if (!hd) return false;
    httpd_uri_t u{};

    u.uri = "/api/devices"; u.method = HTTP_GET;
    u.handler = handle_get_devices;
    auth_register_uri(hd, &u);

    u.uri = "/api/permit_join"; u.method = HTTP_POST;
    u.handler = handle_permit_join;
    auth_register_uri(hd, &u);

    u.uri = "/api/device_state"; u.method = HTTP_POST;
    u.handler = handle_device_state;
    auth_register_uri(hd, &u);

    u.uri = "/api/device/reinterview"; u.method = HTTP_POST;
    u.handler = handle_device_reinterview;
    auth_register_uri(hd, &u);

    u.uri = "/api/device/configure"; u.method = HTTP_POST;
    u.handler = handle_device_configure;
    auth_register_uri(hd, &u);

    u.uri = "/api/device/options"; u.method = HTTP_POST;
    u.handler = handle_device_options;
    auth_register_uri(hd, &u);

    // Net-core URI aliases (the shared SPA targets these paths).
    u.uri = "/api/device/list";        u.method = HTTP_GET;  u.handler = handle_get_devices;    auth_register_uri(hd, &u);
    u.uri = "/api/device/attr/set";    u.method = HTTP_POST; u.handler = handle_device_state;   auth_register_uri(hd, &u);
    u.uri = "/api/device/options/set"; u.method = HTTP_POST; u.handler = handle_device_options; auth_register_uri(hd, &u);
    u.uri = "/api/zigbee/permit_join"; u.method = HTTP_POST; u.handler = handle_permit_join;    auth_register_uri(hd, &u);

    ESP_LOGI(TAG, "GET /api/devices, POST /api/permit_join, "
                  "POST /api/device_state, "
                  "POST /api/device/reinterview, "
                  "POST /api/device/configure registered");
    return true;
}
