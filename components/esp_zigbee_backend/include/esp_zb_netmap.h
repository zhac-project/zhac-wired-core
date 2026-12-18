// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_netmap -- the Zigbee network map scan (spec 2026-10-12 §3, §4).
// Manual only: nothing scans until esp_zb_netmap_start() is called.
#pragma once

#include <cstddef>

// Starts a scan. nullptr when it started, else "busy" (one is running),
// "not_ready" (no Zigbee network yet) or "oom".
const char* esp_zb_netmap_start(void);

// {"scanning":bool,"progress":{"done":n,"total":m,"current":"name"},"map":{...}|null}
// in a PSRAM buffer the caller frees with heap_caps_free; *len excludes the NUL.
// nullptr when out of memory.
char* esp_zb_netmap_get_json(size_t* len);

// The map drawn from what the hub already holds (its neighbour table, routing table and route records, R8), with no
// request on the air: the `map` object alone, {"ts":..,"duration_ms":0,"truncated":..,"nodes":[..],"links":[..],
// "not_seen":[..]}, links with the optional "rssi" and "age_s" (neighbour-table rows), nodes with the optional "via"
// (the node id, an IEEE, of the hub's next hop toward a device it reaches through a relay; a routing-table row is no
// link). Same buffer contract as esp_zb_netmap_get_json.
// nullptr when out of memory, the stack is not ready (the caller can tell those apart with
// esp_zigbee_backend_network_up()) or the stack's lock was not free within its timeout: then *busy is true (`busy` may
// be nullptr). Any task; it takes the stack's lock briefly.
char* esp_zb_netmap_passive_json(size_t* len, bool* busy);

// Called from the scan task with "net.map.progress" / "net.map.done" and the
// event's data as JSON. One listener; nullptr removes it. `data` points at a
// buffer valid only during the call: copy it if it must outlive the call.
typedef void (*NetmapListener)(const char* event, const char* data, size_t len);
void esp_zb_netmap_set_listener(NetmapListener fn);
