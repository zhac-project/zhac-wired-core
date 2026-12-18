// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The REAL device.ota.* commands, the `ota` helper they and device.get share, device.options.set and settings.set, cut out
// of main/ws_bridge.cpp by run.sh (ws_slice.inc), with the real json_buf.h, psram_json.h, ota_json.h and ota_policy_core.h.
// The harness calls the static commands through the h_* wrappers below.
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ArduinoJson.h>
#include "esp_heap_caps.h"     // the stub here: counted allocations
#include "esp_log.h"
#include "esp_timer.h"
#include "json_buf.h"          // the real JsonWriter (main/)
#include "psram_json.h"        // the real PSRAM allocator (main/), on the stub above
#include "remote_client.h"     // the real REMOTE_VIRTUAL_FD (zhac-components)
#include "device_ota_core.h"
#include "ota_feed.h"          // OtaInfo, Job, ota_info_get, ota_feed_request (main/); harness.cpp fakes the calls
#include "ota_json.h"
#include "ota_policy_core.h"
#include "device_options.h"    // device_options_set; faked in harness.cpp

[[maybe_unused]] static const char* TAG = "ws_bridge";
void ws_server_reply(int fd, const char* buf, size_t len);   // harness.cpp: every frame sent
devota::Session device_ota_session();                        // device_ota.h without its httpd include; harness.cpp
bool system_apply_settings(const char* json, size_t len);    // api_system.h without its httpd include; harness.cpp

#include "ws_slice.inc"

void h_ota_get(int fd, uint32_t id, JsonDocument& doc) { cmd_device_ota_get(fd, id, doc); }
void h_ota_check(int fd, uint32_t id, JsonDocument& doc) { cmd_device_ota_check(fd, id, doc); }
void h_ota_start(int fd, uint32_t id, JsonDocument& doc) { cmd_device_ota_start(fd, id, doc); }
void h_ota_policy_set(int fd, uint32_t id, JsonDocument& doc) { cmd_device_ota_policy_set(fd, id, doc); }
void h_options_set(int fd, uint32_t id, JsonDocument& doc) { cmd_device_options_set(fd, id, doc); }
void h_settings_set(int fd, uint32_t id, JsonDocument& doc) { cmd_settings_set(fd, id, doc); }
