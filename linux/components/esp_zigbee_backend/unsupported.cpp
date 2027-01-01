// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// What the hub cannot do with a stick yet, in place of esp_zb_ota.cpp and esp_zb_net_change.cpp: update the firmware
// of devices, move the network to a new key or channel, measure the noise. The page does not offer it on Linux.
#include "esp_zb_net_change.h"
#include "esp_zigbee_backend.h"
#include "ezbee/aps.h"

void esp_zb_ota_attach(void) {}
void esp_zb_ota_on_frame(const ezb_apsde_data_ind_t*) {}
void esp_zb_ota_handlers(esp_zb_ota_event_fn, esp_zb_ota_frame_fn) {}
bool esp_zb_ota_load(const uint8_t*, uint32_t) { return false; }
bool esp_zb_ota_unload(void) { return true; }
bool esp_zb_ota_notify(uint16_t) { return false; }

const char* esp_zb_change_key(const uint8_t[16]) { return "not_supported"; }
const char* esp_zb_change_channel(uint8_t) { return "not_supported"; }
const char* esp_zb_scan_noise(void) { return "not_supported"; }
ZbNetChange esp_zb_net_change(void) { return {}; }
ZbNoise esp_zb_noise(void) { return {}; }
bool esp_zigbee_backend_key_is_new(void) { return true; }
uint8_t esp_zb_net_change_key_seq() { return 0; }
void esp_zb_net_change_resume() {}
void esp_zb_net_change_forget() {}
bool esp_zb_net_change_key_running() { return false; }
void esp_zb_net_change_mark_key() {}
