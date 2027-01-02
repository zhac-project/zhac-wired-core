// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// api_status.cpp — `GET /api/status` runtime snapshot.
//
// Single-chip: every field net-core split across S3 + the P4 `s_p4_*`
// heartbeat cache is read directly here (same chip). No HAP roundtrip.
#include "auth.h"
#include "api_status.h"
#include "api_version.h"

#include <cinttypes>
#include <cstdio>

#include "ArduinoJson.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_psram.h"
#include "esp_timer.h"
#include "eth.h"
#include "sys_diag.h"
#include "mqtt_glue.h"
#include "mqtt_gw.h"
#include "net_discovery.h"
#include "ntp_cfg.h"
#include "ota_update.h"
#include "pair_button.h"
#include "radio_state.h"
#include "sdkconfig.h"
#include "esp_zigbee_backend.h"   // esp_zigbee_backend_last_error
#include "hub_identify.h"
#include "sys_state.h"
#include "link_settings.h"   // link_thresholds_json (R8)
#include "ota_feed.h"   // R10: ota_feed_extra_sources
#include "sun.h"
#include "ws_server.h"
#ifdef CONFIG_ZHAC_WIFI_HOSTED
#include "wifi_hosted.h"
#endif
#ifdef CONFIG_IDF_TARGET_LINUX
#include "storage.h"
#endif
#include "zap_clock.h"
#include "zigbee_pool.h"
#include "http_out.h"
#include "log_ring.h"
#include "log_cloud.h"
#include "log_cloud_core.h"
#include "lua_engine.h"   // lua_engine_scripts_held
#include "remote_client.h"
#include "remote_state.h"
#include "sec_headers.h"

static const char* TAG = "api_status";

// The cloud link's state. Same state name the WS `remote.status` command
// reports (see remote_status_json in api_remote.cpp) -- one source of truth
// for the web UI's Settings > Remote card, the Info page's Cloud row and the
// MQTT metrics. False when the build has no cloud client.
static bool fill_remote_state(JsonObject d) {
#ifdef CONFIG_ZHAC_REMOTE_CLIENT_ENABLE
    RemoteStatusSnap remote{};
    remote_client_get_status(&remote);
    d["remote_state"] = remote_state_name((RemoteState)remote.state);
    return true;
#else
    (void)d;
    return false;
#endif
}

void api_status_fill_metrics(JsonObject d) {
    sys_diag_fill_resources(d, SYS_DIAG_CPU_MQTT);   // its own CPU window: the stream's interval
    d["device_count"] = pool_count_active();
    NetStatus net{};
    eth_get_status(&net);
    d["link_up"] = net.link_up;
    fill_remote_state(d);
}

// Time#Sunrise, Time#Sunset: the hub's place ("" = not set) and the sun's times there, in the hub's time. Signed-in
// callers only: it tells where the home is.
static void fill_sun(JsonObject doc) {
    char place[24];
    sun_location(place, sizeof(place));
    doc["location"] = place;
    const time_t now = time(nullptr);
    SunTimes sun;
    if (!zap_clock_is_set(now) || !sun_times(now, &sun) || !sun.rise) return;
    const auto put = [doc](const char* key, time_t at) {
        struct tm lt;
        char hhmm[8];
        strftime(hhmm, sizeof(hhmm), "%H:%M", localtime_r(&at, &lt));
        doc[key] = hhmm;
    };
    put("sunrise", sun.rise);
    put("sunset", sun.set);
}

// The hosts that rules and scripts may call, as the owner wrote them.
[[gnu::noinline]] static void fill_http_hosts(JsonObject doc) {
    char hosts[HTTP_OUT_HOSTS_MAX];
    http_out_hosts(hosts, sizeof(hosts));
    doc["http_allow"] = hosts;
}

// What the sign-in page needs before anyone has signed in.
static void fill_auth(JsonObject doc) {
    doc["auth_enabled"]    = auth_enabled();
    // Drives the web UI's one-time "set admin password" card. Discloses only
    // that no password exists yet -- the same fact /api/auth/setup makes true.
    doc["auth_setup_required"] = auth_enabled() && !auth_password_is_set();
    doc["auth_setup_secs_left"] = auth_setup_secs_left();   // 0 = closed; power-cycle the hub to reopen
    if (auth_storage_error()) doc["auth_storage_error"] = true;   // sign-in forced on, serial token only
    doc["pair_button"] = pair_button_present();   // the setup card may offer "press the button on the hub"
}

// The Linux hub has no image slots: nothing to update from the page.
#ifdef CONFIG_IDF_TARGET_LINUX
static constexpr bool kSlots = false;
#else
static constexpr bool kSlots = true;
#endif

void api_status_fill(JsonObject doc) {
    doc["sku"]      = "wired";
    doc["api_version"] = ZHAC_API_VERSION;   // signed-in callers only: the public reply names no version (HS-08)
    doc["ota"]      = kSlots;       // ota.update: the web UI shows its update field
    doc["restart"]  = true;       // system.restart: the web UI shows the Restart hub button
    doc["identify"] = hub_identify_available();   // hub.identify: the web UI shows its Identify button
#ifdef CONFIG_ZHAC_WIFI_HOSTED
    if (wifi_hosted_there()) doc["wifi_hosted"] = true;    // wifi.*: the web UI shows the WiFi card beside Ethernet
#endif
#ifdef CONFIG_ZHAC_WIREGUARD
    doc["vpn"] = true;            // /api/vpn: the web UI shows its VPN card
#endif
    doc["ota_state"] = ota_update_state();   // "pending" while a new image is on trial
    if (const char* why = ota_update_rollback_reason()) doc["ota_rollback_reason"] = why;
    if (ota_update_store_unconfirmed()) doc["ota_store_unconfirmed"] = true;   // see ota_update.h
    if (ota_update_safe_mode()) doc["safe_mode"] = true;   // early crashes: no Lua, MQTT or cloud link this boot
    doc["reset_reason"] = log_cloud_reset_reason();   // why this boot started
    if (const char* c = log_cloud_last_crash()) doc["last_crash"] = serialized(c);   // {task, pc, cause, elf}

    // Chip / build
    esp_chip_info_t info{};
    esp_chip_info(&info);
    doc["target"]   = CONFIG_IDF_TARGET;
    doc["cores"]    = info.cores;
    doc["revision"] = info.revision;
    const esp_app_desc_t* app = esp_app_get_description();
    if (app) doc["fw"] = app->version;

    doc["uptime_s"] = (uint32_t)(esp_timer_get_time() / 1000000);

    // Full diagnostics set, identical to the WS status.get payload (cpu_c0,
    // int_free, heap_min, stack_hwm, ...). The pre-existing heap_* / uptime_s
    // keys below are KEPT: they are this SKU's own REST shape and something
    // may already scrape them. Both live side by side rather than one being
    // renamed out from under a consumer.
    sys_diag_fill(doc, SYS_DIAG_CPU_ONDEMAND);

    // Heap (internal + PSRAM: free / min / largest block)
    doc["heap_internal_free"] = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    doc["heap_internal_min"]  = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    doc["heap_internal_blk"]  = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    doc["heap_total_free"]    = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_DEFAULT);
    if (esp_psram_is_initialized()) {
        doc["psram_size"] = (uint32_t)esp_psram_get_size();
        doc["psram_free"] = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        doc["psram_min"]  = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
        doc["psram_blk"]  = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    } else {
        doc["psram_size"] = 0;
    }

    // Network. The `ip` key keeps its name -- the shared SPA reads it, and
    // renaming would silently blank the status card. `wifi_mode` keeps its
    // name too, reporting "eth", so a SPA that switches on it sees a defined
    // value instead of undefined. Everything wired-specific is additive.
    NetStatus net{};
    eth_get_status(&net);
    doc["wifi_mode"]     = "eth";          // compat: there is no radio here
    doc["ip"]            = net.ip;
    doc["net_transport"] = "ethernet";
    doc["ip6"]           = net.ip6_global[0] ? net.ip6_global : net.ip6_link_local;
    doc["ip6_ll"]        = net.ip6_link_local;
    doc["ip6_global"]    = net.ip6_global;
    doc["net_link_up"]   = net.link_up;
    doc["net_speed"]     = net.speed_mbps;
    doc["net_duplex"]    = net.duplex_full ? "full" : "half";
    doc["hostname"]      = net_discovery_hostname();
    // No `rssi` key: this is copper. Emitting 0 would read as "terrible
    // signal" rather than "not applicable".

    // Zigbee + devices, from the device_backend registry (radio_state.h).
    doc["zigbee_present"] = radio_present();
    doc["zigbee_ok"]      = radio_ok();
    if (const char* e = esp_zigbee_backend_last_error()) doc["radio_error"] = e;
    if (const uint8_t ch = esp_zigbee_backend_channel()) {   // a network runs
        doc["zigbee_channel"] = ch;
        // Made by a version whose random numbers could be guessed: the page asks for a new one.
        doc["zigbee_key_old"] = !esp_zigbee_backend_key_is_new();
    }
    if (const ZbNetChange c = esp_zb_net_change(); c.what) {   // the last new key or channel since the start
        JsonObject o = doc["zigbee_change"].to<JsonObject>();
        o["what"] = c.what;
        o["state"] = c.state;
        if (c.error) o["error"] = c.error;
    }
    if (const ZbNoise z = esp_zb_noise(); z.state) {   // the last noise scan since the start
        JsonObject o = doc["zigbee_noise"].to<JsonObject>();
        o["state"] = z.state;
        if (z.error) o["error"] = z.error;
        if (z.noise) {   // channels 11..26 in dBm, null = the radio gave no value
            JsonArray v = o["values"].to<JsonArray>();
            for (int i = 0; i < 16; i++) { if (z.noise[i] == 127) v.add(nullptr); else v.add(z.noise[i]); }
            o["best"] = z.best;
        }
    }
    doc["device_count"]   = pool_count_active();

    // MQTT
    doc["mqtt_connected"]  = mqtt_gw_is_connected();
    doc["mqtt_active"]     = mqtt_gw_is_active();
    doc["mqtt_root_topic"] = mqtt_gw_get_root_topic();
    mqtt_glue_fill_status(doc);   // mqtt_enabled, mqtt_broker, ha_discovery, ...

    // WS + system flags
    doc["ws_clients"]      = ws_server_client_count();
    doc["metrics_enabled"] = sys_metrics_enabled();
    doc["ap_disabled"]     = sys_ap_disabled();
    fill_auth(doc);
    if (auth_token_old()) doc["token_old"] = true;   // made by a version whose random numbers could be guessed; signed-in callers only
    if (sys_storage_error()) doc["storage_error"] = true;   // NVS unusable at boot; nothing erased; Settings offers the reset
#ifdef CONFIG_IDF_TARGET_LINUX
    if (const char* e = storage_save_error()) doc["save_error"] = e;   // disk full or worn out: changes are only in memory
#endif
    if (const char* f = sys_start_failure()) doc["start_failure"] = f;   // R13: rules, alarm or timers did not start
    // Schedules (cron rules, Lua on_cron) wait until SNTP has set the clock;
    // the web UI's Rules page says so while this is false.
    doc["clock_set"] = esp_zigbee_backend_wall_clock_s() != 0;
    doc["ntp_server"] = ntp_cfg_server();
    {   // the router's offer in use (DHCP option 42), when there is one
        char dhcp[48];
        if (ntp_cfg_dhcp_server(dhcp, sizeof(dhcp))) doc["ntp_dhcp_server"] = dhcp;
    }
    {   // POSIX TZ string as applied, "" = never set (UTC). A char[], so copied.
        char tz[64];
        sys_get_timezone(tz, sizeof(tz));
        doc["timezone"] = tz;
    }
    fill_sun(doc);
    fill_http_hosts(doc);
    link_thresholds_json(doc["link_thresholds"].to<JsonObject>(), sys_link_thresholds());   // R8: weak-link limits, as settings.set takes them
    doc["log_mqtt_enabled"] = log_sinks_get_mqtt_enabled();
    doc["log_ws_enabled"]   = log_sinks_get_ws_enabled();
    doc["metrics_mqtt_enabled"]    = sys_metrics_mqtt_enabled();
    doc["metrics_mqtt_interval_s"] = sys_metrics_mqtt_interval_s();
    const bool remote = fill_remote_state(doc);
    doc["remote_available"] = remote;
    doc["full_backup"] = true;   // Settings › Backup offers POST /api/backup/full|restore (research 2026-11-18 C1)
    doc["device_history"] = true;   // a device page may ask for the last 24 hours (device.history)
    doc["device_ota"] = kSlots;    // a device page offers POST /api/device/ota (research 2026-11-18 C2)
    if (kSlots) doc["ota_extra_feeds"] = ota_feed_extra_sources();   // R10: IKEA's and LEDVANCE's update lists are on (settings.set)
#ifdef CONFIG_ZHAC_REMOTE_CLIENT_ENABLE
    // The hub page shows its "Allow script changes from the cloud" switch only when this is present.
    doc["remote_scripts"] = sys_remote_scripts();
    // ... and its "Log to cloud" switch only when this is (spec 2026-10-06 §4.1).
    doc["log_to_cloud"] = logcloud::level_name(logcloud::level_from_u8(sys_log_cloud()));
    // ... and "Cloud control" and "Allow the cloud to disarm the alarm" (review 2026-11-26 HL-03, HL-02).
    doc["remote_level"] = sys_remote_level_name(sys_remote_level());
    doc["remote_alarm"] = sys_remote_alarm();
#endif
    // lua_engine's boot-loop guard held the scripts (two crashes in a row while they started): the Scripts
    // page says so. The script that was loading at the last crash, "" when unknown. Only while it holds.
    if (const char* held = lua_engine_scripts_held()) doc["scripts_held"] = held;   // static storage: no copy needed
}

static esp_err_t handle_get_status(httpd_req_t* req) {
    sec_headers(req);
    if (!auth_request_allowed(req)) return auth_reply_cross_site(req);   // public, but not to other sites (HS-01)
    JsonDocument doc;
    // With sign-in on, a caller without the token sees only what the sign-in
    // page needs: the full set names the firmware version, the MQTT broker and
    // its topic root, addresses, the time server and more (review HS-08).
    if (auth_request_signed_in(req)) {
        api_status_fill(doc.to<JsonObject>());
    } else {
        doc["sku"] = "wired";
        fill_auth(doc.as<JsonObject>());
    }
    // Sized to fit: a cut document is a 200 the page cannot parse.
    const size_t cap = measureJson(doc) + 1;
    char* buf = doc.overflowed() ? nullptr : (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    const size_t n = serializeJson(doc, buf, cap);
    httpd_resp_set_type(req, "application/json");
    const esp_err_t err = httpd_resp_send(req, buf, n);
    heap_caps_free(buf);
    return err;
}

bool api_status_register(httpd_handle_t hd) {
    if (!hd) return false;
    httpd_uri_t u{};
    u.uri     = "/api/status";
    u.method  = HTTP_GET;
    u.handler = handle_get_status;
    esp_err_t e = httpd_register_uri_handler(hd, &u);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "register failed: %s", esp_err_to_name(e));
        return false;
    }
    ESP_LOGI(TAG, "GET /api/status registered");
    return true;
}
