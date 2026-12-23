// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The REAL device.get (cmd_device_get) and the helpers it uses, cut out of main/ws_bridge.cpp by run.sh
// (ws_slice.inc), with the real json_buf.h, psram_json.h and transition_arg.h. harness.cpp fakes the rest: the
// pool, the shadow, the adapter, the timers, the reply sink and the heap.
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ArduinoJson.h>
#include "esp_heap_caps.h"     // the stub here: allocations can fail
#include "esp_log.h"
#include "json_buf.h"
#include "devlist_page.h"     // kDeviceLabelCap
#include "psram_json.h"
#include "json_text.h"
#include "transition_arg.h"
#include "device_shadow.h"
#include "device_timer.h"
#include "zhc_adapter.h"
#include "zigbee_diagnostics.h"   // support_fields: the device's log of unhandled frames
#include "zigbee_pool.h"
#include "esp_zb_linkstat.h"   // link_fields: the hub's link statistics (R8)
#include "link_settings.h"     // ... and the weak array
#include "esp_timer.h"         // ota_fields: the uptime (R10)
#include "ota_feed.h"          // OtaInfo, ota_info_get: the update table (R10; harness.cpp fakes the call)
#include "ota_json.h"          // the `ota` object

[[maybe_unused]] static const char* TAG = "ws_bridge";
void ws_server_reply(int fd, const char* buf, size_t len);   // harness.cpp: every frame sent
devota::Session device_ota_session();                        // device_ota.h without its httpd include; harness.cpp (R10)
static uint64_t parse_ieee(const char* s);

// on_zcl_attr's neighbours (the attr.changed push, C10 fix round 2): every push is handed to the harness.
#include "event_bus.h"
static bool push_listeners() { return true; }
void harness_push(const char* event, const char* payload, size_t len, bool to_cloud);
static void push_event(const char* event, const char* payload, size_t len, bool to_cloud = true) {
    harness_push(event, payload, len, to_cloud);
}
static uint32_t esp_zigbee_backend_wall_clock_s() { return 0; }
static void ws_push(const char* event, JsonDocument& data) {
    char buf[256];
    push_event(event, buf, serializeJson(data, buf, sizeof(buf)));
}

#include "ws_slice.inc"

void h_on_zcl_attr(const Event& e) { on_zcl_attr(e); }
void h_on_attr_removed(const Event& e) { on_attr_removed(e); }

void h_device_get(int fd, uint32_t id, JsonDocument& doc) { cmd_device_get(fd, id, doc); }
