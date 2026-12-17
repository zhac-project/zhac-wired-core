// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_linkstat -- link statistics per Zigbee device and weak-link flags (R8), fed from what the stack hands the
// backend anyway: the RSSI of every APS frame, the confirm of every send, the announce of a device that rejoined, a
// route-failure signal, and the stack's own neighbour / routing / route-record tables read every 30 s. Nothing here
// puts a frame on the air. The rules and the 24 hour window are zb_link_stats.h.
//
// Threads: the hooks run on the Zigbee task (`joined` on the interview task); readers (esp_zb_linkstat_get / _flags,
// the passive map) run on the httpd and WebSocket tasks. One short critical section guards the table (a few stores in
// a hook, a copy of one entry in a reader); nothing allocates per frame. The table (~200 x 224 B) is allocated once, in
// PSRAM, by the first poll or pairing; until then, and when that fails, everything below is a no-op that reports
// nothing.
//
// Without the Zigbee backend (CONFIG_ZHAC_ESP_ZIGBEE off) every call is an inline no-op.
#pragma once

#include "sdkconfig.h"
#include "zb_link_stats.h"

#include <cstdint>

// What the hub knows of one device's link, copied out under the lock.
struct LinkView {
    bool     have_rx;             // a frame with a reading came in since boot (rssi, rssi_avg, lqi, heard_s valid)
    int8_t   rssi, rssi_avg;      // dBm: the last frame, and the running average the flags use
    uint8_t  lqi;                 // of the last frame (zhc_zb::lqi_from_rssi, as the device list's)
    uint32_t heard_s;             // seconds since that frame
    bool     direct, hop_known;   // hop_known: a poll resolved how the hub reaches it; direct: a neighbour of the hub
    uint16_t last_hop;            // short address of the last relay before it, 0 = the hub (valid with hop_known)
    zblink::Sum s;                // the 24 hour window
    uint8_t  flags;               // zblink::Flag bits at the current thresholds
};

#if CONFIG_ZHAC_ESP_ZIGBEE

// Zigbee task. A frame with a reading (rssi < 0) came from `ieee`.
void esp_zb_linkstat_rx(uint64_t ieee, int8_t rssi);
// Zigbee task. The stack confirmed (ok) or gave up on a send to `ieee`.
void esp_zb_linkstat_delivery(uint64_t ieee, bool ok);
// Zigbee task. A device the hub knew announced again (rejoin, power cycle). Not counted in the first minute after
// esp_zb_linkstat_joined: a new device announces again while it is interviewed.
void esp_zb_linkstat_rejoin(uint64_t ieee);
// Any task. The hub just made the pool entry of a new device (the interview task, on its first announce or frame).
void esp_zb_linkstat_joined(uint64_t ieee);
// Zigbee task. A NWK network-status signal about the device at short address `nwk`; counted when `status` is a route
// or link failure (zblink::is_route_error).
void esp_zb_linkstat_route_error(uint16_t nwk, uint8_t status);
// Zigbee task, from the heartbeat each second: cheap except once every 30 s, when it reads the stack's neighbour,
// routing and route-record tables in place (and, the first time, allocates the table).
void esp_zb_linkstat_poll(int64_t now_us);

// Any task. false = nothing known about `ieee`.
bool esp_zb_linkstat_get(uint64_t ieee, LinkView* out);
// Any task. zblink::Flag bits; 0 = none, or nothing known.
uint8_t esp_zb_linkstat_flags(uint64_t ieee);
// Any task. The limits the flags use; main pushes them at boot and after a save.
void esp_zb_linkstat_set_thresholds(const zblink::Thresholds& t);

#else  // no Zigbee backend: nothing is ever heard

inline void esp_zb_linkstat_rx(uint64_t, int8_t) {}
inline void esp_zb_linkstat_delivery(uint64_t, bool) {}
inline void esp_zb_linkstat_rejoin(uint64_t) {}
inline void esp_zb_linkstat_joined(uint64_t) {}
inline void esp_zb_linkstat_route_error(uint16_t, uint8_t) {}
inline void esp_zb_linkstat_poll(int64_t) {}
inline bool esp_zb_linkstat_get(uint64_t, LinkView*) { return false; }
inline uint8_t esp_zb_linkstat_flags(uint64_t) { return 0; }
inline void esp_zb_linkstat_set_thresholds(const zblink::Thresholds&) {}

#endif
