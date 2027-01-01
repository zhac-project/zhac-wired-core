// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "auth.h"
#include "http_body.h"
#include "api_system.h"

#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "ArduinoJson.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "http_out.h"
#include "mqtt_glue.h"
#include "ota_feed.h"   // R10: ota_feed_set_extra_sources
#include "ntp_cfg.h"
#include "sun.h"
#include "sys_state.h"
#include "esp_zb_linkstat.h"   // esp_zb_linkstat_set_thresholds
#include "link_settings.h"      // apply_link_thresholds
#include "zigbee_diagnostics.h"
#include "log_ring.h"
#include "log_cloud.h"
#include "esp_heap_caps.h"
#include "coredump_stream.h"
#include "sdkconfig.h"
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
#include "esp_core_dump.h"
#include "esp_flash.h"
#endif
#include "ws_bridge.h"
#include "zb_import.h"

static const char* TAG = "api_system";

extern "C" void metrics_mqtt_publisher_start();   // metrics_mqtt.cpp

// ── shared logic ──────────────────────────────────────────────────────────

bool system_apply_settings(const char* json, size_t len) {
    JsonDocument doc;
    if (deserializeJson(doc, json, len)) return false;

    // Every value that can be refused is checked before anything applies (review 2026-12-16 R19): a bad timezone
    // used to answer "bad settings" after the MQTT fields had been saved and applied. A save that fails after earlier
    // fields applied still answers false; the page reads the settings back.
    if (!mqtt_glue_check_settings(doc)) return false;
    if (doc["ntp_server"].is<const char*>() && !ntp_cfg_server_ok(doc["ntp_server"].as<const char*>())) return false;
    if (doc["timezone"].is<const char*>() && !sys_timezone_ok(doc["timezone"].as<const char*>())) return false;
    if (doc["location"].is<const char*>() && !sun_location_ok(doc["location"].as<const char*>())) return false;
    if (doc["http_allow"].is<const char*>() && !http_hosts_ok(doc["http_allow"].as<const char*>())) return false;
    if (!doc["remote_level"].isNull() && sys_remote_level_parse(doc["remote_level"].as<const char*>()) < 0) return false;
    if (!doc["log_to_cloud"].isNull()) {
        logcloud::Level lvl{};
        if (!doc["log_to_cloud"].is<const char*>() || !logcloud::parse_level(doc["log_to_cloud"].as<const char*>(), &lvl))
            return false;
    }
    // Weak-link limits (R8): the current ones with the request's keys merged in, all or nothing; null counts as absent.
    zblink::Thresholds link = sys_link_thresholds();
    const bool set_link = !doc["link_thresholds"].isNull();
    if (set_link && !apply_link_thresholds(doc["link_thresholds"], link)) return false;

    // MQTT + Home Assistant discovery: persisted in NVS mqtt_cfg and applied
    // by mqtt_glue. (The mqtt_gw setters alone do NOT persist -- settings used
    // to vanish on reboot.)
    if (!mqtt_glue_apply_settings(doc)) return false;

    // Time server: ntp_cfg persists it and restarts SNTP, no reboot.
    if (doc["ntp_server"].is<const char*>() &&
        !ntp_cfg_set_server(doc["ntp_server"].as<const char*>())) return false;

    // System flags (sys_state applies at once, then persists; a failed save answers false, as for auth_enabled below).
    if (doc["timezone"].is<const char*>() && !sys_set_timezone(doc["timezone"].as<const char*>())) return false;
    if (doc["location"].is<const char*>() && !sys_set_location(doc["location"].as<const char*>())) return false;
    if (doc["http_allow"].is<const char*>() && !http_out_set_hosts(doc["http_allow"].as<const char*>())) return false;
    if (doc["metrics_enabled"].is<bool>() && !sys_set_metrics_enabled(doc["metrics_enabled"].as<bool>())) return false;
    if (doc["metrics_mqtt_interval_s"].is<long>() &&
        !sys_set_metrics_mqtt_interval_s(doc["metrics_mqtt_interval_s"].as<long>())) return false;
    const bool stream_saved = !doc["metrics_mqtt_enabled"].is<bool>() ||
                              sys_set_metrics_mqtt_enabled(doc["metrics_mqtt_enabled"].as<bool>());
    // Starts the publisher task the first time the stream is on; once running
    // it also takes the Home Assistant sensors down when the stream goes off.
    metrics_mqtt_publisher_start();
    if (!stream_saved) return false;
    if (doc["ap_disabled"].is<bool>() && !sys_set_ap_disabled(doc["ap_disabled"].as<bool>())) return false;
    // The update lists that are not confirmed yet, IKEA's (plain http) and LEDVANCE's, are off until this says on (R10).
    // A failed save answers false, and the setting stays as it was.
    if (doc["ota_extra_feeds"].is<bool>() && !ota_feed_set_extra_sources(doc["ota_extra_feeds"].as<bool>())) return false;
    // Applied at once either way; a failed save answers false ("bad settings"), never OK: a restart would bring
    // the saved setting back, sign-in off included (review 2026-12-16 R06).
    if (doc["auth_enabled"].is<bool>() && !auth_set_enabled(doc["auth_enabled"].as<bool>())) return false;

    // The cloud switches: "Allow script changes from the cloud" (spec 2026-10-05 §3.1) and "Allow the cloud to
    // disarm the alarm" (review 2026-11-26 HL-02, R19). Only this hub's own page gets here with these keys: the
    // cloud relay answers settings.set carrying one with local_only. Only JSON true turns one on; any other value
    // (false, 0, "true", {}) turns it off, so a malformed request can never leave it on. null counts as absent,
    // as it does for the relay's local_only check. A change pushes hub.caps, so the cloud knows at once.
    // A failed NVS save answers false (the page gets "bad settings", REST 400), never OK: off still applies
    // at once, but NVS may keep saying on, and a reboot would bring it back.
    auto cloud_switch = [&doc](const char* key, bool (*now)(), bool (*set)(bool), const char* what) {
        if (doc[key].isNull()) return true;
        const bool on = doc[key].is<bool>() && doc[key].as<bool>();
        const bool was = now();
        // On in RAM means saved, so on again needs nothing. Off is saved even when RAM already says off: after
        // a failed save NVS may still say on, and sending off again must be able to repair that (NVS skips a
        // write of the same value, so a consistent hub writes nothing).
        if (!(on && was)) {
            const bool saved = set(on);
            if (now() != was) {   // off applies at once, on only once saved
                ESP_LOGW(TAG, "%s: %s", what, on ? "allowed" : "off");
                ws_push_hub_caps();
            }
            if (!saved) {
                ESP_LOGE(TAG, "%s: %s not saved, %s", what, on ? "allowed" : "off",
                         on ? "it stays off" : "it is off now but may be on again after a reboot");
                return false;
            }
        }
        return true;
    };
    if (!cloud_switch("remote_scripts", sys_remote_scripts, sys_set_remote_scripts, "script changes from the cloud"))
        return false;
    if (!cloud_switch("remote_alarm", sys_remote_alarm, sys_set_remote_alarm, "the cloud disarming the alarm"))
        return false;

    // "Cloud control" (review 2026-11-26 HL-03, R18): "view", "devices" or "full". Only this hub's own page gets
    // here with the key (the relay answers local_only). Any other non-null value is refused ("bad settings"); null
    // counts as absent. Always saved, as log_to_cloud is, so sending a level again repairs a failed save. A lowering
    // applies at once and a raise only once saved; a failed save answers false, so the page is told. A change
    // pushes hub.caps.
    if (!doc["remote_level"].isNull()) {
        const int parsed = sys_remote_level_parse(doc["remote_level"].as<const char*>());
        if (parsed < 0) return false;
        const uint8_t want = static_cast<uint8_t>(parsed);
        const uint8_t was = sys_remote_level();
        const bool saved = sys_set_remote_level(want);
        if (sys_remote_level() != was) {
            ESP_LOGW(TAG, "cloud control: %s", sys_remote_level_name(sys_remote_level()));
            ws_push_hub_caps();
        }
        if (!saved) {
            if (want < was)
                ESP_LOGE(TAG, "cloud control: %s not saved, it is %s now but may be %s again after a reboot",
                         sys_remote_level_name(want), sys_remote_level_name(want), sys_remote_level_name(was));
            else
                ESP_LOGE(TAG, "cloud control: %s not saved, it stays %s", sys_remote_level_name(want),
                         sys_remote_level_name(was));
            return false;
        }
    }

    // "Log to cloud" (spec 2026-10-06 cloud logs §4.1). Only this hub's own page gets here with the key: the
    // cloud relay answers settings.set carrying it with local_only. A string naming a level sets it; any
    // other non-null value is refused ("bad settings"); null counts as absent, as for the relay. The level is
    // always saved, even when RAM already holds it: after a failed save NVS may differ, and saving again
    // repairs that (NVS skips a write of the same value). A change empties the backlog when it turns logging
    // off, and pushes hub.caps so the cloud knows at once.
    if (!doc["log_to_cloud"].isNull()) {
        logcloud::Level want{};
        if (!doc["log_to_cloud"].is<const char*>() ||
            !logcloud::parse_level(doc["log_to_cloud"].as<const char*>(), &want))
            return false;
        const uint8_t was = sys_log_cloud();
        const bool saved = sys_set_log_cloud(static_cast<uint8_t>(want));
        if (sys_log_cloud() != was) {
            ESP_LOGW(TAG, "log to cloud: %s", logcloud::level_name(logcloud::level_from_u8(sys_log_cloud())));
            log_cloud_on_setting();
            ws_push_hub_caps();
        }
        if (!saved) {
            ESP_LOGE(TAG, "log to cloud: %s not saved", logcloud::level_name(want));
            return false;
        }
    }

    // Live-log sinks (MQTT / WS), enable + min-level (level = first char).
    if (doc["log_mqtt_enabled"].is<bool>() || doc["log_mqtt_level"].is<const char*>()) {
        bool en = doc["log_mqtt_enabled"] | log_sinks_get_mqtt_enabled();
        const char* lvl = doc["log_mqtt_level"] | (const char*)nullptr;
        log_sinks_set_mqtt(en, (lvl && lvl[0]) ? lvl[0] : log_sinks_get_mqtt_level());
    }
    if (doc["log_ws_enabled"].is<bool>() || doc["log_ws_level"].is<const char*>()) {
        bool en = doc["log_ws_enabled"] | log_sinks_get_ws_enabled();
        const char* lvl = doc["log_ws_level"] | (const char*)nullptr;
        log_sinks_set_ws(en, (lvl && lvl[0]) ? lvl[0] : log_sinks_get_ws_level());
    }

    // Weak-link limits (R8), last: the statistics take them at once, saved or not (they are not security); a failed
    // save answers false so the page says so, and a reboot brings the saved limits back.
    if (set_link) {
        const bool saved = sys_set_link_thresholds(link);
        esp_zb_linkstat_set_thresholds(link);
        if (!saved) return false;
    }
    return true;
}

bool system_rotate_token(char* out, size_t cap) {
    return auth_rotate_token(out, cap);
}

// Into the caller's document, which is sized to what it holds: a fixed
// 1.5 KB buffer cut the 24-entry list off mid-JSON (review F30).
void system_diagnostics_fill(JsonObject out) {
    ZbUnhandledFrame fr[24];
    uint16_t n = zb_diag_snapshot(fr, 24);

    JsonArray arr = out["entries"].to<JsonArray>();
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000000);   // the ring's clock, not the calendar's
    for (uint16_t i = 0; i < n; i++) {
        JsonObject o = arr.add<JsonObject>();
        o["cluster"] = fr[i].cluster_id;
        o["id"]      = fr[i].attr_or_cmd_id;
        o["cs"]      = fr[i].is_cmd != 0;   // true = a command, false = an attribute (a bool, as before)
        o["count"]   = fr[i].count;
        o["age_s"]   = now > fr[i].last_seen_s ? now - fr[i].last_seen_s : 0;
        char ib[19];
        snprintf(ib, sizeof(ib), "0x%016" PRIx64, fr[i].last_ieee);
        o["ieee"] = ib;
    }
}

// ── REST wrappers ───────────────────────────────────────────────────────────

static esp_err_t handle_settings_set(httpd_req_t* req) {
    char buf[512];
    int n = http_read_body(req, buf, sizeof(buf));
    if (n <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body");
        return ESP_FAIL;
    }
    buf[n] = '\0';
    bool ok = system_apply_settings(buf, (size_t)n);
    httpd_resp_set_type(req, "application/json");
    if (ok) return httpd_resp_sendstr(req, "{\"ok\":true}");
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad settings");   // not JSON, or not saved: as settings.set
    return ESP_FAIL;
}

static esp_err_t handle_token_rotate(httpd_req_t* req) {
    char tok[33];
    httpd_resp_set_type(req, "application/json");
    if (!system_rotate_token(tok, sizeof(tok))) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "nvs");
        return ESP_FAIL;
    }
    char r[64];
    int rl = snprintf(r, sizeof(r), "{\"ok\":true,\"token\":\"%s\"}", tok);
    return httpd_resp_send(req, r, rl);
}

static esp_err_t handle_diagnostics_unhandled(httpd_req_t* req) {
    JsonDocument doc;
    system_diagnostics_fill(doc.to<JsonObject>());
    const size_t cap = measureJson(doc) + 1;
    char* buf = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM));
    if (!buf) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    httpd_resp_set_type(req, "application/json");
    const esp_err_t e = httpd_resp_send(req, buf, serializeJson(doc, buf, cap));
    heap_caps_free(buf);
    return e;
}

static esp_err_t handle_logs_get(httpd_req_t* req) {
    constexpr size_t CAP = 32768;            // PSRAM — log JSON can be large
    char* buf = static_cast<char*>(heap_caps_malloc(CAP, MALLOC_CAP_SPIRAM));
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    size_t n = log_ring_to_json(buf, CAP);
    httpd_resp_set_type(req, "application/json");
    esp_err_t e = n ? httpd_resp_send(req, buf, n)
                    : httpd_resp_sendstr(req, "{\"logs\":[]}");
    heap_caps_free(buf);
    return e;
}

// GET /api/system/coredump (R9): the stored core dump as it lies in the partition (a raw image, so .bin), for a bug
// report or esp-coredump. 4 KB at a time through one heap buffer that every path frees, so a slow or vanished client
// holds no more than that. Nothing of the dump is logged. Clear (WS) and this download (REST) both run on the single
// httpd task, so they cannot race.
static esp_err_t handle_coredump(httpd_req_t* req) {
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
    constexpr size_t kChunk = 4096;
    size_t addr = 0, size = 0;
    if (esp_core_dump_image_check() == ESP_OK && esp_core_dump_image_get(&addr, &size) == ESP_OK && size) {
        auto* buf = static_cast<uint8_t*>(heap_caps_malloc(kChunk, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (!buf) {
            httpd_resp_set_status(req, "503 Service Unavailable");
            httpd_resp_set_type(req, "application/json");
            return httpd_resp_sendstr(req, "{\"error\":\"no_memory\"}");
        }
        logcloud::CrashInfo ci;
        char disposition[72];
        if (log_cloud_crash_info(&ci))
            snprintf(disposition, sizeof(disposition), "attachment; filename=\"zhac-coredump-%08" PRIx32 ".bin\"", ci.id);
        else
            snprintf(disposition, sizeof(disposition), "attachment; filename=\"zhac-coredump.bin\"");
        httpd_resp_set_type(req, "application/octet-stream");
        httpd_resp_set_hdr(req, "Content-Disposition", disposition);
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        const bool ok = coredump_stream(
            size, kChunk,
            [&](size_t off, size_t n) -> const uint8_t* {
                return esp_flash_read(nullptr, buf, addr + off, n) == ESP_OK ? buf : nullptr;
            },
            [&](const uint8_t* p, size_t n) { return httpd_resp_send_chunk(req, reinterpret_cast<const char*>(p), n) == ESP_OK; });
        heap_caps_free(buf);
        if (!ok) ESP_LOGW(TAG, "core dump download stopped: the client went away or a flash read failed");
        return ok ? ESP_OK : ESP_FAIL;
    }
#endif
    httpd_resp_set_status(req, "404 Not Found");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"error\":\"no_dump\"}");
}

bool api_system_register(httpd_handle_t hd) {
    if (!hd) return false;
    httpd_uri_t u{};

    u.uri = "/api/settings"; u.method = HTTP_POST;
    u.handler = handle_settings_set;
    auth_register_uri(hd, &u);

    u.uri = "/api/token/rotate"; u.method = HTTP_POST;
    u.handler = handle_token_rotate;
    auth_register_uri(hd, &u);

    u.uri = "/api/system/token/rotate"; u.method = HTTP_POST;   // net-core URI alias
    u.handler = handle_token_rotate;
    auth_register_uri(hd, &u);

    u.uri = "/api/diagnostics/unhandled"; u.method = HTTP_GET;
    u.handler = handle_diagnostics_unhandled;
    auth_register_uri(hd, &u);

    u.uri = "/api/logs"; u.method = HTTP_GET;
    u.handler = handle_logs_get;
    auth_register_uri(hd, &u);

    u.uri = "/api/system/coredump"; u.method = HTTP_GET;
    u.handler = handle_coredump;
    auth_register_uri(hd, &u);

    // Network import / export (R2): 3 more URI handlers. tools/api_contract.py counts them all against
    // WS_SERVER_MAX_URI_HANDLERS (ws_server.h in zhac-components).
    zb_import_register(hd);

    ESP_LOGI(TAG, "settings / token / diagnostics routes registered");
    return true;
}
