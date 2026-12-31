// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// shortcut: no radio yet, every operation says so; replaced by the CC2652 stick (ZNP) in step 2.
#include "esp_zb_linkstat.h"
#include "esp_zb_netmap.h"
#include "esp_zigbee_backend.h"
#include "device_backend.h"
#include "zap_store.h"
#include "zigbee_mgr.h"
#include "zigbee_pool.h"

// The device list is there without a radio too, as on a board whose radio did not start (esp_zigbee_backend.cpp zb_init).
extern "C" void zhc_shadow_bridge_register(void);   // zhc_shadow_bridge.cpp, in no header
static bool init() {
    zigbee_pool_init();
    zap_store_set_snapshot_cb(zigbee_pool_snapshot);
    zhc_shadow_bridge_register();
    zigbee_pool_restore_persisted();
    return false;
}
bool esp_zigbee_backend_register(void) {
    static DeviceBackend b{};
    b.protocol = PROTO_ZIGBEE;
    b.name = "Zigbee";
    b.init = init;
    b.is_running = [] { return false; };
    return device_backend_register(&b);
}
const char* esp_zigbee_backend_last_error(void) { return "no radio connected"; }
bool esp_zigbee_backend_network_up(void) { return false; }
uint64_t esp_zigbee_backend_coordinator_pin(void) { return 0; }
int64_t esp_zigbee_backend_heartbeat_us(void) { return 0; }
uint32_t esp_zigbee_backend_nwk_frame_counter(void) { return 0; }
void esp_zigbee_backend_set_min_nwk_frame_counter(uint32_t) {}
uint16_t esp_zigbee_backend_forget_all_devices(void) { return 0; }
uint16_t esp_zigbee_backend_pan_id(void) { return 0xFFFF; }
bool esp_zigbee_backend_network_params(zbstage::Stage*, uint32_t*, uint8_t*) { return false; }
bool esp_zb_coordinator_join_group(uint16_t) { return false; }
bool esp_zb_groupcast_onoff(uint16_t, uint8_t) { return false; }
InstallCodeAdd esp_zb_add_install_code(uint64_t, const uint8_t*, size_t) { return InstallCodeAdd::FAILED; }
const char* esp_zb_change_key(const uint8_t[16]) { return "not_ready"; }
const char* esp_zb_change_channel(uint8_t) { return "not_ready"; }
ZbNetChange esp_zb_net_change(void) { return {"", "idle", ""}; }
const char* esp_zb_scan_noise(void) { return "not_ready"; }
ZbNoise esp_zb_noise(void) { return {"idle", "", nullptr, 0}; }
bool esp_zigbee_backend_key_is_new(void) { return true; }
void esp_zigbee_backend_random_is_weak(void) {}
uint8_t esp_zigbee_backend_channel(void) { return 0; }
bool esp_zb_is_sleepy(uint64_t) { return false; }
void esp_zb_ota_handlers(esp_zb_ota_event_fn, esp_zb_ota_frame_fn) {}
bool esp_zb_ota_load(const uint8_t*, uint32_t) { return false; }
bool esp_zb_ota_unload(void) { return true; }
bool esp_zb_ota_notify(uint16_t) { return false; }

void esp_zb_linkstat_rx(uint64_t, int8_t) {}
void esp_zb_linkstat_delivery(uint64_t, bool) {}
void esp_zb_linkstat_rejoin(uint64_t) {}
void esp_zb_linkstat_joined(uint64_t) {}
void esp_zb_linkstat_poll(int64_t) {}
bool esp_zb_linkstat_get(uint64_t, LinkView*) { return false; }
uint8_t esp_zb_linkstat_flags(uint64_t) { return 0; }
void esp_zb_linkstat_set_thresholds(const zblink::Thresholds&) {}

const char* esp_zb_netmap_start(void) { return "not_ready"; }
char* esp_zb_netmap_get_json(size_t*) { return nullptr; }
char* esp_zb_netmap_passive_json(size_t*, bool*) { return nullptr; }
void esp_zb_netmap_set_listener(NetmapListener) {}

bool zigbee_permit_join(uint8_t) { return false; }
bool zigbee_zcl_group_add(uint16_t, uint8_t, uint16_t) { return false; }
bool zigbee_zcl_group_remove(uint16_t, uint8_t, uint16_t) { return false; }
bool zigbee_zcl_get_group_membership(uint16_t, uint8_t, uint16_t*, uint8_t, uint8_t*) { return false; }
uint64_t zigbee_mgr_coordinator_ieee() { return 0; }
bool zigbee_zdo_bind(uint16_t, uint64_t, uint8_t, uint16_t, uint64_t, uint8_t) { return false; }
bool zigbee_zdo_unbind(uint16_t, uint64_t, uint8_t, uint16_t, uint64_t, uint8_t) { return false; }
bool zigbee_leave_req(uint16_t, uint64_t) { return false; }
bool zigbee_interview_trigger(uint64_t) { return false; }
bool zigbee_force_recommission() { return false; }
