// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// zhac-wired-core / main.cpp
//
// Single-chip ESP32-P4 boot. Same shape as zhac-mono-core's app_main with two
// differences, both deliberate:
//
//   * esp_eth + mDNS instead of wifi_start(). No credentials, no AP fallback,
//     no provisioning -- discovery is DHCP plus <hostname>.local.
//   * The radio is esp-zigbee-lib with the stack on THIS SoC, registered as a
//     DeviceBackend -- never the TI ZNP path. Where the PHY lives is the only
//     per-target difference and the lib's Kconfig picks it: the S31's own
//     802.15.4, or a C6 running stock ot_rcp over UART on the P4. Nothing
//     above zhc_adapter can tell which.
//
// Everything between -- shadow, store, adapter, diagnostics, rules, Lua, WS,
// MQTT, SPA -- is target-agnostic, which is what made adding the second SoC a
// config change rather than a fork.
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "zhac_task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "esp_eth.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_netif.h"

#include "api_devices.h"
#include "api_groups.h"
#include "api_metrics.h"
#include "metrics/metrics.h"
#include "api_net.h"
#include "api_remote.h"
#include "api_rules.h"
#include "api_io.h"
#include "api_modes.h"
#include "api_sound.h"
#include "api_vpn.h"
#include "alarm.h"
#include "device_timer.h"
#include "sound.h"
#include "home_modes.h"
#include "history.h"
#include "local_dev.h"
#include "user_io.h"
#include "api_scripts.h"
#include "api_status.h"
#include "device_ota.h"
#include "ota_feed.h"
#include "api_system.h"
#include "device_backend.h"
#include "device_options.h"
#include "esp_zigbee_backend.h"
#include "auth.h"
#include "backup.h"
#include "mqtt_glue.h"
#include "ota_update.h"
#include "device_shadow.h"
#include "eth.h"
#ifdef CONFIG_ZHAC_WIFI_HOSTED
#include "wifi_hosted.h"
#endif
#ifdef CONFIG_ZHAC_WIREGUARD
#include "wireguard_vpn.h"
#endif
#include "sys_diag.h"
#include "dgm_store.h"
#include "zigbee_mgr.h"
#include "zigbee_pool.h"
#include "event_bus.h"
#include "hub_random.h"
#include "log_ring.h"
#include "log_cloud.h"
#include "lua_engine.h"
#include "mqtt_gw.h"
#include "net_discovery.h"
#include "remote_client.h"
#include "groups_store.h"
#include "rule_store.h"
#include "simple_rules.h"
#include "device_cmd.h"
#include "status_led.h"
#include "supervisor.h"
#include "ha_bridge.h"
#include "hub_link.h"
#include "panel_link.h"
#include "spa_serve.h"
#include "sys_state.h"
#include "ntp_cfg.h"
#include "task_stacks.h"   // zhac::stack::kEventBus (zap_common)
#include "ws_bridge.h"
#include "ws_server.h"
#include "zap_common.h"
#include "http_out.h"
#include "tg_gw.h"
#include "zap_store.h"
#include "zhc_adapter.h"
#include "zigbee_diagnostics.h"

extern "C" void metrics_mqtt_publisher_start();   // metrics_mqtt.cpp

#include <cinttypes>

static const char* TAG = "zhac-wired";

static void log_chip_info() {
    esp_chip_info_t info{};
    esp_chip_info(&info);
    uint32_t flash_size = 0;
    esp_flash_get_size(nullptr, &flash_size);
    ESP_LOGI(TAG, "chip: %s, rev v%u.%u, %d cores, flash %" PRIu32 " MB",
             CONFIG_IDF_TARGET,
             info.revision / 100,
             info.revision % 100,
             info.cores,
             flash_size / (1024 * 1024));
}

static void log_psram_info() {
    if (!esp_psram_is_initialized()) {
        ESP_LOGE(TAG, "PSRAM not initialized -- this build REQUIRES PSRAM");
        return;
    }
    ESP_LOGI(TAG, "PSRAM: initialized, %u MB",
             (unsigned)(esp_psram_get_size() / (1024 * 1024)));
}

#ifdef CONFIG_IDF_TARGET_LINUX   // the memory is the system's: Info shows what the hub takes of it
static void log_heap_info() {}
static void heap_mark(const char*) {}
#else
static void log_heap_info() {
    // main-largest: the main internal RAM only (L2MEM on the P4, SRAM on the S31). The overall largest block can
    // sit in the LP-RAM or TCM region (no DMA cap) or in the 32 KB DMA reserve PSRAM keeps aside (no DEFAULT cap)
    // and hide a fragmented main heap (research 2026-11-18 A8; P2 review 2026-11-19 #2).
    ESP_LOGI(TAG, "heap internal: free=%u largest=%u main-largest=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_DEFAULT));
    ESP_LOGI(TAG, "heap spiram:   free=%u largest=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

// One line per boot step: where the internal DRAM goes (the S31 ran out of it
// ~10 s after boot and late tasks such as mqtt_client failed to start).
static void heap_mark(const char* step) {
    ESP_LOGI(TAG, "int-heap after %s: free=%u largest=%u", step,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}
#endif

// ── Event-bus pump ───────────────────────────────────────────────────
// The event bus delivers into per-subscriber queues; NOTHING runs a
// subscriber until a pump task drains its type. On dual-chip this pump lives
// on the P4; single-chip must run its own. Without it every ws_bridge
// subscriber (attr.changed WS push, device join/leave, optimistic-shadow
// forward) AND any rule or Lua reaction to a device attr change is silently
// inert while the firmware looks perfectly healthy.
//
// The drain range is derived from the enum (1 .. _COUNT-1) and must stay that
// way: a hardcoded 1..10 list on the P4 silently stopped draining a
// newly-added type (SHADOW_OPTIMISTIC = 11), whose subscriber queue then
// filled forever. Draining a type with no subscribers is a cheap no-op.
static void task_event_bus(void*) {
    ESP_LOGI(TAG, "TaskEventBus started");
    event_bus_pump_run(nullptr);   // sleeps until a publish; never returns
}

// The 1 MB `zhac_data` NVS partition, where zap_store keeps the device pool
// and the shadow cache (review 2026-09 WC-04). partitions.csv has it; a hub
// flashed with the table before gets the same region, unused there,
// registered at run time, so a network update is enough. IDF refuses a
// region that overlaps the table or runs past the flash, and the store then
// stays on nvs. These numbers must match partitions.csv and never change.
static void data_partition_register() {
    if (esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "zhac_data")) return;
    const esp_err_t e = esp_partition_register_external(nullptr, 0xE40000, 0x100000, "zhac_data",
                                                        ESP_PARTITION_TYPE_DATA,
                                                        ESP_PARTITION_SUBTYPE_DATA_NVS, nullptr);
    if (e == ESP_OK) ESP_LOGI(TAG, "zhac_data registered (partition table without it)");
    else ESP_LOGE(TAG, "zhac_data not available (%s): the device store stays on nvs", esp_err_to_name(e));
}

// Pending store writes at any deliberate restart: rules, then the shadow, then
// the device store (the order the three separate handlers ran in: IDF calls
// them last-registered first). One handler, not three: IDF has five slots, its
// clock and Wi-Fi take some, and a registration past the fifth fails (fix
// review M-5). Each flush returns at once until its store is up.
static void flush_stores() {
    rule_store_flush_now();
    device_shadow_flush_now();
    zap_store_flush_now();
    device_timer_flush_now();   // review 2026-12-16 R02
}

extern "C" void app_main() {
    ESP_LOGI(TAG, "boot -- zhac-wired-core (%s, wired Ethernet)", CONFIG_IDF_TARGET);

    metrics::init();   // before anything counts; empty without CONFIG_METRICS_ENABLED

    // A full restore staged before the restart goes over the storage now, before anything opens it, zhac_data
    // included (registered first on a hub whose table lacks it). The restored network then sends above every NWK
    // frame counter the old hub used (research 2026-11-18 C1).
    data_partition_register();
    esp_zigbee_backend_set_min_nwk_frame_counter(backup_apply_pending());

    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // Never erase the owner's storage on our own initiative (it held
        // devices, rules, names, passwords). Boot locked and empty instead:
        // sign-in falls closed (auth.cpp), status says storage_error, the
        // Wi-Fi/Ethernet path still comes up, and `system.storage_reset`
        // erases only when the owner asks from the web UI.
        sys_set_storage_error(true);
        ESP_LOGE(TAG, "NVS partition unusable (%s) -- STORAGE ERROR: booting without it. "
                      "Sign in with the serial token, then reset storage from Settings.",
                 esp_err_to_name(nvs_err));
    } else {
        ESP_ERROR_CHECK(nvs_err);
    }

    // API access control (token, admin password, lockout), then system flags.
    // Both NVS-backed: must follow nvs_flash_init.
    auth_init();
    sys_state_init();
    log_cloud_boot();   // takes the previous run's restart tail out of no-init RAM before the hook writes it
    log_ring_init();   // PSRAM log ring + esp_log vprintf hook (capture early)
    backup_log_outcome();   // a restore applied at the top of this boot, for the Logs page
    // Three early crashes in a row: roll back, or boot without the parts that
    // run other people's input (scripts, MQTT, the cloud link). Review PB-04.
    const bool safe_mode = ota_update_boot_guard();

    log_chip_info();
    hub_random_ok();   // an error in the log if the noise source stands still
    log_psram_info();
    log_heap_info();

    // ── Device pipeline ──────────────────────────────────────────────
    // Order is load-bearing: event_bus first because other subsystems publish
    // into it, then the NVS-backed stores, then the device-definition adapter.
    // The radio registers itself against this pipeline immediately below.
    event_bus_init();
    status_led_start();   // the board's RGB LED: green = join open, blue = Zigbee traffic
    heap_mark("status_led");
    zap_store_init();   // zhac_data registered at the top of app_main
    // Shut, not wiped (PB-01): status says storage_error and Settings offers
    // the reset, as for an unusable NVS above.
    if (!zap_store_is_ready()) sys_set_storage_error(true);
    dgm_store_init();   // per-device ZCL group-membership mirror (device.groups.*)
    zap_store_flush_init();
    // Pending device-store writes, rule edits and the attribute states the 5-min
    // sweep has not written yet all survive a reboot.
    if (esp_register_shutdown_handler(flush_stores) != ESP_OK)
        ESP_LOGW(TAG, "no shutdown slot left -- pending store writes are lost at a restart");
    device_shadow_init();
    zhac_adapter_init();
    heap_mark("adapter");
    zb_diag_init();   // unhandled-frame ring for GET /api/diagnostics/unhandled
    // The speaker: a codec that answers claims its pins before user_io hands out the owner's.
    sound_early_init();
    // The owner's pins: boot levels now, hooks before simple_rules/lua_engine load.
    user_io_early_init();
    if (!hub_random_ok()) esp_zigbee_backend_random_is_weak();   // an ADC pin on a P4 v1.x
    alarm_early_init();   // the alarm panel: config + state from NVS, the Alarm device hooks
    home_modes_early_init();
    lua_io_register();

    // ── Radio ────────────────────────────────────────────────────────
    // Registers esp-zigbee-lib as a DeviceBackend, then brings the stack up
    // through DeviceBackend::init. The PHY is this SoC's own 802.15.4 on the S31, or a C6
    // running stock ot_rcp over UART on the P4; nothing above zhc_adapter
    // knows which.
    //
    // Every failure here is non-fatal by design: a gateway with a dead radio
    // should still serve its UI, rules and logs so the problem is visible.
    if (!esp_zigbee_backend_register()) {
        ESP_LOGE(TAG, "Zigbee backend registration failed -- continuing radio-less");
    } else {
        DeviceBackend* zb = device_backend_find(PROTO_ZIGBEE);
        if (zb && zb->init && !zb->init()) {
            ESP_LOGE(TAG, "Zigbee stack failed to start -- continuing radio-less");
        }
    }

    // Repopulate the shadow cache from the pool's persisted attribute blobs.
    //
    // Must run AFTER the backend init above, because that is what restores the
    // device pool from NVS. Without this the shadow starts empty on every boot
    // and each device's state only reappears when it next reports — instant for
    // a mains plug, but a battery contact sensor can stay blank in the UI for
    // hours after a reboot or a firmware flash.
    user_io_attach_device();   // the Hub I/O device: after the pool restore, before its shadow
    alarm_attach_device();     // the Alarm device, likewise
    home_modes_attach_device();   // the Home device, if modes are set up
    sound_attach_device();     // the Hub Sound device (a speaker's codec answered), likewise
    device_timer_init();       // the stored device timers, their device_cmd hook and the task
    zigbee_pool_lock();
    const uint16_t shadow_n =
        device_shadow_restore_from_pool(pool_all(), pool_count());
    zigbee_pool_unlock();
    if (shadow_n) ESP_LOGI(TAG, "shadow: restored %u device(s) from NVS", shadow_n);

    // The update check's table first (R10): the options restore below hands it each device's OTA policy.
    ota_feed_init();
    // Re-apply persisted per-device options now that device_shadow and the
    // device pool are up. A no-op while the pool is empty.
    device_options_restore_all();
    // Group-mirror rows of devices hard-removed before a delete cleared them
    // (review PB-08) go too -- only when the pool came from a working store,
    // as the options restore decides.
    zigbee_pool_lock();
    const bool pool_trusted = zap_store_is_ready() && pool_count() > 0;
    zigbee_pool_unlock();
    if (pool_trusted) {
        const uint8_t gm_dropped = dgm_prune([](uint64_t ieee) {
            zigbee_pool_lock();
            const bool paired = pool_find_by_ieee(ieee) != nullptr;   // a soft-removed device keeps its rows
            zigbee_pool_unlock();
            return paired;
        });
        if (gm_dropped) ESP_LOGI(TAG, "group mirror: dropped %u row(s) of devices no longer paired", gm_dropped);
    }

    // ── Rules + Lua ──────────────────────────────────────────────────
    // simple_rules first (NVS-backed store + rule cache), then lua_engine
    // (spins up TaskLua but defers loading script sources), then the glue that
    // lets a rule's `script.run` action push onto the Lua scheduler. Script
    // loading is deferred to the end of app_main so a script touching the
    // network or HTTP stack at top level cannot race it.
    heap_mark("zigbee");
    // The rule store needs its NVS namespace opened and its PSRAM writeback
    // started before simple_rules loads or saves anything. Without these two
    // calls (only the P4 main-core had them) every save failed silently:
    // "Rule saved" in the UI, nothing persisted, nothing listed.
    // On zhac_data, beside the device store, once no older firmware can come back by itself (it reads nvs only); an
    // image that becomes settled while it runs asks for the move then (ota_update.cpp image_hour_tick).
    // A shut device store says "nvs" when the partition is not there at all: the rules may be on it, so ask for it.
    const char* data_part = zap_store_is_ready() ? zap_store_data_part() : "zhac_data";
    rule_store_init(std::strcmp(data_part, NVS_DEFAULT_PART_NAME) ? data_part : nullptr,
                    ota_update_image_settled() && zap_store_is_ready() && zap_store_move_final());
    rule_store_flush_init();
    grp_store_init();   // groups store mutex, before any server task exists
    hub_link_init();    // the neighbour hubs, for the rules' hub.event
    panel_link_init();  // the wall panels' settings
    http_out_init();      // which hosts http.get / http.post and Lua's zhac.http_* may call, from NVS
    simple_rules_set_http_hooks(http_out_check, http_out_run_rule);
    if (!simple_rules_init()) sys_note_start_failure("rules: an event subscription or the cron task did not start");
    // What follows a device rename, in one place: rules re-resolve names, and
    // Home Assistant, the other open pages and the remote link see the new one
    // (device_cmd cannot call any of them itself).
    device_cmd_set_changed_hook([](uint64_t ieee) {
        simple_rules_reload();
        ha_bridge_device_changed(ieee);
        panel_link_device_changed(ieee);
        ws_push_device("device.renamed", ieee);
    });
    // And what a hard remove must take with it from this core's own stores: the
    // device's options and its group-mirror rows (review PB-08).
    device_cmd_set_removed_hook([](uint64_t ieee) {
        device_options_forget(ieee);
        dgm_forget(ieee);
        device_timer_forget(ieee);
    });
    tg_gw_init();   // Lua's telegram_*: bot token + default chat from NVS
    const bool lua_ok = !safe_mode && lua_engine_init();
    heap_mark("lua");
    // lua_engine_init() installs the rules' script.run hook itself when it
    // succeeds. Installing it after a failure sent rule actions to a scheduler
    // that does not exist (review F27).
    if (!lua_ok) {
        ESP_LOGW(TAG, "lua_engine_init returned false -- scripts disabled");
    }

    // ── Network ──────────────────────────────────────────────────────
    eth_start();
    heap_mark("eth");
    // After eth_start (esp_netif_init made the TCP/IP thread; the DHCP-option
    // switch runs inside it) and before the first lease lands, which takes the
    // link a second or more: lets lwIP hand the router's time server to SNTP.
    // Before eth_start it asserts in tcpip_callback and the hub boot-loops.
    ntp_cfg_init();
#ifdef CONFIG_ZHAC_WIFI_HOSTED
    wifi_hosted_start(sys_ap_disabled);   // returns at once; the co-processor handshake runs on its own task
    heap_mark("wifi");     // esp_hosted's own buffers and tasks were taken before app_main
#endif
    net_discovery_start(CONFIG_ZHAC_MDNS_HOSTNAME);

    // Mount the SPA partition before registering httpd routes so the catchall
    // can find index.html. An empty partition is fine: asset requests 404 and
    // every /api/* route still works.
    spa_mount();

    // ota.update + keep a fresh image once it proves healthy. Before the web
    // server and the cloud link, so no request comes before this boot knows
    // whether its image is on trial (fix re-review N3).
    ota_update_init();

    // ── HTTP + WS ────────────────────────────────────────────────────
    // ws_server owns the httpd instance; everything else registers against its
    // handle. Unlike mono there is no placeholder "/" handler -- it would
    // shadow the SPA's index, and spa_register()'s catchall already serves "/".
    ws_server_init();
    ws_server_set_upgrade_filter(auth_request_allowed);   // no WS for other sites' pages (HS-01)
    heap_mark("ws_server");
    httpd_handle_t hd = ws_server_get_handle();
    if (hd) {
        api_status_register(hd);
        auth_register(hd);   // /api/auth/login|setup|pair (public), /api/auth/password
        api_devices_register(hd);
        api_net_register(hd);      // replaces mono's api_wifi_register
        api_rules_register(hd);
        api_io_register(hd);
        api_modes_register(hd);
        api_sound_register(hd);   // 4 more URI handlers (WS_SERVER_MAX_URI_HANDLERS in ws_server.h)
        api_vpn_register(hd);     // only with CONFIG_ZHAC_WIREGUARD
        api_scripts_register(hd);
        api_system_register(hd);
        api_groups_register(hd);
        hub_link_register(hd);     // /api/hubs, and /api/hub-link for the neighbour hubs
        panel_link_register(hd);   // /api/panels; the panels themselves have their own server
        api_remote_register(hd);
        backup_register(hd);
        device_ota_register(hd);   // device firmware updates (research 2026-11-18 C2)
        api_metrics_register(hd);  // GET /metrics, only with CONFIG_METRICS_ENABLED
        // The SPA catchall MUST register last: its `/*` pattern would
        // otherwise shadow the specific /api/* routes, because
        // esp_http_server only falls back to a wildcard when no earlier
        // handler claims the URI.
        spa_register(hd);
        ESP_LOGI(TAG, "HTTP routes registered");
    } else {
        ESP_LOGE(TAG, "ws_server has no httpd handle -- REST and SPA are down");
#ifdef CONFIG_IDF_TARGET_LINUX
        ESP_LOGE(TAG, "port %u cannot be opened: does another program use it?", ws_server_port());
        esp_restart();   // ends the program: whatever started it tries again until the port is free
#endif
    }

    // WS RX dispatcher + outbound event-bus push subscriptions.
    ws_bridge_install();

#ifdef CONFIG_ZHAC_REMOTE_CLIENT_ENABLE
    // Feed link up/down into the remote client's state machine. The bit
    // positions must match EVB_WIFI_UP = 1<<2 / EVB_WIFI_DOWN = 1<<3 in
    // remote_client.cpp, which lives in a read-only sibling repo -- so the
    // names stay WiFi-flavoured even though the events are now Ethernet's.
    // Only the source changes. The lease is usually taken before this runs;
    // the client's own ~1 s uplink check (Wi-Fi STA or Ethernet) covers that.
    extern EventGroupHandle_t s_remote_evt;   // owned by remote_client.cpp
    esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP,
        [](void*, esp_event_base_t, int32_t, void*) {
            if (s_remote_evt) xEventGroupSetBits(s_remote_evt, 1 << 2);
        }, nullptr);
    esp_event_handler_register(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED,
        [](void*, esp_event_base_t, int32_t, void*) {
            if (s_remote_evt) xEventGroupSetBits(s_remote_evt, 1 << 3);
        }, nullptr);
#endif
#ifdef CONFIG_ZHAC_WIREGUARD
    // Not on a dead noise source: the session keys come from it. Before whatever connects out, which may be meant for the tunnel.
    if (!safe_mode && hub_random_ok() && !wireguard_vpn_start()) sys_note_start_failure("wireguard: not started");
#endif
    // Safe mode leaves these unstarted; every call into them is a no-op then.
    if (!safe_mode) {
        remote_client_init();   // no-op stub when remote disabled; reads NVS
        heap_mark("remote_client");
        log_cloud_start();  // the uploader: log.batch / log.tail once the cloud link is ready

        // MQTT: settings from NVS mqtt_cfg, client starts on Ethernet link-up,
        // inbound messages feed rules / Lua / Home Assistant. With no broker
        // configured it idles. Boots cleanly either way.
        mqtt_glue_start();
        heap_mark("mqtt_glue");
        hub_link_start();   // events to and from the neighbour hubs
    }
    if (!safe_mode) metrics_mqtt_publisher_start();   // the <root>/bridge/metrics stream, if it is on
    heap_mark("metrics");
    supervisor_start(hd);   // restarts the hub if the web server or the Zigbee stack stops answering

    if (lua_ok) {
        // Safe now: every subsystem a script might call into is initialised.
        lua_engine_load_all();
        ESP_LOGI(TAG, "lua_engine: scripts loaded");
    }
    history_start();      // the 24 h charts: before the first reports
    home_modes_start();   // a value for every mode
    user_io_start();   // pin values onto the Hub I/O device, then input/ADC polling
    sound_start();     // I2S, the codec, the amplifier pin (low) and the render task
    alarm_start();     // watch sensors and keypads, publish the panel state, start its task
    device_timer_start();   // watch on/off reports and leaves (its task, started by init, restores the timers once the stack is up)
    zhc_shadow_resume_timers();   // motion that was on when the hub restarted still ends (rules and alarm listen by now)
    if (!safe_mode) panel_link_start();   // the wall panels, if they are on: every device and value is there

    // Start the pump LAST: every service its subscribers reach (ws_server,
    // remote_client, mqtt) is initialised, so a drained event cannot call into
    // an uninitialised subsystem. Stack and priority mirror the P4's
    // TaskEventBus -- the pump runs simple_rules' dispatch_event ->
    // execute_rule in THIS task's context, so it needs the same depth; a
    // smaller stack risks a runtime overflow. Priority 2 sits below lwIP so
    // networking stays responsive.
    if (zhac_task_create(task_event_bus, "TaskEventBus", zhac::stack::kEventBus,
                    nullptr, 2, nullptr) != pdPASS) {
        ESP_LOGE(TAG, "TaskEventBus create FAILED -- event subscribers inert");
    } else {
        sys_set_event_task_ok(true);   // the post-update health check asks for this
        ESP_LOGI(TAG, "TaskEventBus up -- event subscribers now serviced");
        heap_mark("TaskEventBus");
    }

    // Once per boot: System#Boot rules and zhac.on_boot scripts. After the
    // pump starts and after the scripts' load pass is queued -- the Lua bridge
    // feeds the same TaskLua queue, so scripts register before this arrives.
    Event boot_ev{};
    boot_ev.type = EventType::CTRL_BOOT;
    event_bus_publish(boot_ev);
    ESP_LOGI(TAG, "boot event sent (main stack: %u B never used)",
             (unsigned)uxTaskGetStackHighWaterMark(nullptr));

    int tick = 0;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        if (tick % 30 == 29) eth_ntp_reconcile();   // every 5 min
        log_cloud_tick();   // marks a crash the cloud got as reported
        device_ota_tick();  // ends an update whose device left; frees an ended update's image
        NetStatus net{};
        eth_get_status(&net);
        ESP_LOGI(TAG,
                 "alive (tick=%d, uptime=%" PRId64 " s) net: link=%d ip=%s "
                 "ip6=%s speed=%" PRIu32 " duplex=%s",
                 ++tick, esp_timer_get_time() / 1000000,
                 (int)net.link_up,
                 net.ip[0] ? net.ip : "-",
                 net.ip6_global[0] ? net.ip6_global
                                   : (net.ip6_link_local[0] ? net.ip6_link_local : "-"),
                 net.speed_mbps,
                 net.duplex_full ? "full" : "half");
        // Live diagnostics for the Info page. Without this the SPA only
        // sees a status snapshot at mount and on WS reconnect, so CPU% would
        // freeze at whatever it read when the tab was opened.
        sys_diag_push_tick();
        if ((tick % 6) == 0) {
            log_heap_info();
            sys_diag_log_stacks();
            local_dev_seen(kHomeIeee);   // no task of its own: a mode nobody changed for two days is not a device that left
        }
    }
}
