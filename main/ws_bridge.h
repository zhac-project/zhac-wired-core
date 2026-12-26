// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <ArduinoJson.h>
#include <cstddef>
#include <cstdint>

// Wire the WS rx dispatcher + outbound event_bus pushes. Must run
// AFTER ws_server_init() and event_bus_init().
void ws_bridge_install();

// Write one attribute through the device's converter (the WS `device.attr.set`
// core, also used for Home Assistant commands). `v`: bool, integer or string.
// `transition_ds`: this command's fade in tenths of a second, or -1 for the
// device's own option (device_cmd_set_attr_ex; HA and MQTT leave it at -1).
// True when taken (done or queued); `*queued` (if given) true for a Shelly RPC setting the hub sends in the
// background, shown once the device confirms (W6-B fix round 4). On failure `*err` (if given) names the reason.
bool ws_bridge_attr_set(uint64_t ieee, const char* key, JsonVariantConst v, const char** err,
                        int32_t transition_ds = -1, bool* queued = nullptr);

// Broadcast a push event to all WS clients (+ relay mirror).
// data is the payload that becomes {"event": event, "data": data}.
void ws_push(const char* event, JsonDocument& data);

// device.added / device.renamed: the device's device.list row to the page and the remote link. Nothing when the hub no longer
// has the device. Takes the pool lock: not to be called under it.
void ws_push_device(const char* event, uint64_t ieee);

// hub.caps {caps, remote_scripts} to the open hub-page tabs and the cloud relay: what this firmware
// supports for remote editing, and the script switch (spec 2026-10-05 §3.6). Sent when the switch changes.
void ws_push_hub_caps();

// script.added / script.updated {name, size, fp, mtime?} after a save by REST or WebSocket (spec
// 2026-10-05 §3.6). `existed`: the name was taken before the save.
void ws_push_script_saved(const char* name, const char* src, size_t len, bool existed);

// Every rule change, by REST, the hub page or the cloud. `a`: the request ({name, dsl, enabled, base}). nullptr when it
// is saved, else the reason in words. The caller holds g_edit_mutex (edit_lock.h) until its answer is sent: a reason can
// be the parser's shared text.
//   create: `enabled` absent or null = On; anything but a boolean is refused (`| true` made 0 or "false" a live rule).
//   update: with `base` the stored text's fingerprint must still be the one the editor opened, else "changed".
const char* rule_create(JsonVariantConst a, uint16_t* id, bool* enabled);
const char* rule_update(uint16_t id, JsonVariantConst a);
const char* rule_enable(uint16_t id, JsonVariantConst a);   // `enabled` absent: false (the documented default)
const char* rule_delete(uint16_t id);

// Every script save, by REST, the hub page or the cloud; the caller holds g_edit_mutex, then answers and calls
// ws_push_script_saved. nullptr when saved, else the reason: "check:<line>:<message>" (only with `compile`: a restored
// backup is stored as it is), "too_large", "too_many", "write_failed". `why` holds the text of the first one;
// `existed`: the name was taken before.
const char* script_save(const char* name, const char* text, size_t len, bool compile, char (&why)[160], bool* existed);
