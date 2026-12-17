// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// zb_link_stats -- per-device link statistics and weak-link flags (R8). No ESP dependencies: the clock is injected
// (monotonic seconds), so test/host drives every rule.
//
// What is kept per device (one Entry, ~224 B):
//   * the last RSSI of a frame it sent, and a running average of them (1/4 per frame: one bad frame must not flag
//     a device);
//   * 24 hourly buckets of what happened to it: sends the stack confirmed (ok) or gave up on (fail), route changes,
//     rejoins. A bucket holds one clock hour; its slot is reused 24 hours later, so the sum of the buckets in range
//     covers the last 24 to 25 hours;
//   * how the hub reaches it, as the stack's tables said at the last poll (direct neighbour / last relay).
//
// A threshold of 0 turns that flag off. The signal flags need a frame heard in the last 24 hours.
#pragma once

#include "../esp_zb_lqi.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace zblink {

inline constexpr unsigned kBuckets       = 24;
inline constexpr uint32_t kHourS         = 3600;
inline constexpr uint32_t kStaleS        = 24 * kHourS;   // a signal older than this says nothing about the link now
inline constexpr unsigned kMinDeliveries = 10;            // fewer sends in the window: no failure percentage

// ---- The limits ---------------------------------------------------------------------------------------------------

struct Thresholds {
    uint8_t lqi            = 80;    // flag below (LQI is derived from RSSI, esp_zb_lqi.h)
    int8_t  rssi           = -85;   // flag below, dBm; 0 = off
    uint8_t route_changes  = 12;    // flag at this many in the window
    uint8_t fail_pct       = 20;    // flag at this share of failed sends (needs kMinDeliveries sends)
    uint8_t rejoins        = 3;     // flag at this many in the window

    constexpr bool operator==(const Thresholds&) const = default;
};

// One key of the settings object: false (nothing changed) for an unknown key or a value out of its range.
inline bool set_field(Thresholds& t, const char* key, long v) {
    if (!key) return false;
    const auto in = [v](long lo, long hi) { return v >= lo && v <= hi; };
    if (!std::strcmp(key, "lqi"))           { if (!in(0, 255)) return false; t.lqi = static_cast<uint8_t>(v); return true; }
    if (!std::strcmp(key, "rssi"))          { if (v != 0 && !in(-110, -30)) return false; t.rssi = static_cast<int8_t>(v); return true; }
    if (!std::strcmp(key, "route_changes")) { if (!in(0, 99)) return false; t.route_changes = static_cast<uint8_t>(v); return true; }
    if (!std::strcmp(key, "fail_pct"))      { if (!in(0, 100)) return false; t.fail_pct = static_cast<uint8_t>(v); return true; }
    if (!std::strcmp(key, "rejoins"))       { if (!in(0, 99)) return false; t.rejoins = static_cast<uint8_t>(v); return true; }
    return false;
}

// The limits as one word: a std::atomic<uint64_t> holds them for the hooks and the readers.
constexpr uint64_t pack(const Thresholds& t) {
    return uint64_t(t.lqi) | uint64_t(uint8_t(t.rssi)) << 8 | uint64_t(t.route_changes) << 16 |
           uint64_t(t.fail_pct) << 24 | uint64_t(t.rejoins) << 32;
}

constexpr Thresholds unpack(uint64_t w) {
    Thresholds t;
    t.lqi           = static_cast<uint8_t>(w);
    t.rssi          = static_cast<int8_t>(static_cast<uint8_t>(w >> 8));
    t.route_changes = static_cast<uint8_t>(w >> 16);
    t.fail_pct      = static_cast<uint8_t>(w >> 24);
    t.rejoins       = static_cast<uint8_t>(w >> 32);
    return t;
}

// ---- One device ---------------------------------------------------------------------------------------------------

struct Bucket {
    uint16_t hour;     // the clock hour (now_s / 3600, low 16 bits) this slot holds
    uint16_t ok, fail;
    uint8_t  route, rejoin;
};

struct Entry {
    uint64_t ieee;
    Bucket   b[kBuckets];
    int8_t   rssi, rssi_avg;
    bool     have_rx;     // a frame with a reading came in since boot
    uint32_t rx_s;        // when (monotonic s): the last frame; for an entry no frame has reached, when it was made
    bool     direct;      // in the hub's neighbour table at the last poll
    uint16_t last_hop;    // short address of the last relay before the device, 0 = the hub itself (valid with hop_known)
    bool     hop_known;
    uint8_t  sig_set;     // bit per path kind: the signature below holds a value
    uint8_t  hop_seq;     // the poll round that last saw the device in a table (the glue's bookkeeping)
    uint16_t sig[2];      // the last path signature seen: 0 the routing table's next hop, 1 the route record's relays
};

template <class T>
inline void sat_inc(T& v) { if (v != static_cast<T>(~T{0})) ++v; }

inline Bucket& slot(Entry& e, uint32_t now_s) {
    const uint32_t h = now_s / kHourS;    // all 32 bits pick the slot: no seam where a 16-bit hour would wrap
    Bucket& b = e.b[h % kBuckets];
    if (b.hour != static_cast<uint16_t>(h)) b = Bucket{static_cast<uint16_t>(h), 0, 0, 0, 0};
    return b;
}

inline uint32_t age_s(uint32_t now_s, uint32_t then_s) { return now_s >= then_s ? now_s - then_s : 0; }

// A frame with a reading came from the device (rssi >= 0 means the stack had none).
inline void note_rx(Entry& e, int8_t rssi, uint32_t now_s) {
    if (rssi >= 0) return;
    if (!e.have_rx || age_s(now_s, e.rx_s) > kStaleS) {
        e.rssi_avg = rssi;                    // nothing to average with (or only a day-old reading)
    } else {
        const int d = rssi - e.rssi_avg;      // a 1/4 step, rounded up so the average does get to a steady signal
        e.rssi_avg = static_cast<int8_t>(e.rssi_avg + (d + (d >= 0 ? 3 : -3)) / 4);
    }
    e.rssi = rssi;
    e.have_rx = true;
    e.rx_s = now_s;
}

// The stack finished a send to the device: acked (ok) or given up on.
inline void note_delivery(Entry& e, bool ok, uint32_t now_s) {
    Bucket& b = slot(e, now_s);
    if (ok) sat_inc(b.ok); else sat_inc(b.fail);
}

inline void note_route_change(Entry& e, uint32_t now_s) { sat_inc(slot(e, now_s).route); }
inline void note_rejoin(Entry& e, uint32_t now_s)       { sat_inc(slot(e, now_s).rejoin); }

// The path the stack holds to the device, as a 16-bit signature: kind 0 the routing table's next hop, 1 the route
// record. The first value seen is stored, a different one later is one route change.
inline void note_path(Entry& e, unsigned kind, uint16_t sig, uint32_t now_s) {
    if (kind > 1) return;
    const uint8_t bit = static_cast<uint8_t>(1u << kind);
    if (!(e.sig_set & bit)) { e.sig_set = static_cast<uint8_t>(e.sig_set | bit); e.sig[kind] = sig; return; }
    if (e.sig[kind] == sig) return;
    e.sig[kind] = sig;
    note_route_change(e, now_s);
}

// FNV-1a over the relays' short addresses, in order: the signature of a route record.
inline uint16_t path_sig(const uint16_t* relays, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) {
        h = (h ^ (relays[i] & 0xFFu)) * 16777619u;
        h = (h ^ (relays[i] >> 8)) * 16777619u;
    }
    return static_cast<uint16_t>(h ^ (h >> 16));
}

// NWK network-status codes that mean a route or a link failed (D7): no route, tree link failure, link failure,
// parent link failure, source route failure, many-to-one route failure.
inline bool is_route_error(uint8_t nwk_status) {
    switch (nwk_status) {
        case 0x00: case 0x01: case 0x02: case 0x09: case 0x0b: case 0x0c: return true;
        default: return false;
    }
}

// ---- The window ---------------------------------------------------------------------------------------------------

struct Sum { unsigned ok, fail, route, rejoin; };

// The buckets of the current hour and the 24 before it: a bucket not yet overwritten by its slot's next hour still
// counts, so data stays for 24 to 25 hours.
inline Sum sum24(const Entry& e, uint32_t now_s) {
    const uint16_t h = static_cast<uint16_t>(now_s / kHourS);
    Sum s{0, 0, 0, 0};
    for (const Bucket& b : e.b) {
        if (static_cast<uint16_t>(h - b.hour) > kBuckets) continue;
        s.ok += b.ok; s.fail += b.fail; s.route += b.route; s.rejoin += b.rejoin;
    }
    return s;
}

enum Flag : uint8_t { kLqi = 1, kRssi = 2, kRoutes = 4, kFailures = 8, kRejoins = 16 };

inline uint8_t flags(const Entry& e, const Thresholds& t, uint32_t now_s) {
    uint8_t f = 0;
    if (e.have_rx && age_s(now_s, e.rx_s) <= kStaleS) {
        if (t.lqi && zhc_zb::lqi_from_rssi(e.rssi_avg) < t.lqi) f |= kLqi;
        if (t.rssi && e.rssi_avg < t.rssi) f |= kRssi;
    }
    const Sum s = sum24(e, now_s);
    if (t.route_changes && s.route >= t.route_changes) f |= kRoutes;
    const unsigned sends = s.ok + s.fail;
    if (t.fail_pct && sends >= kMinDeliveries && s.fail * 100u >= t.fail_pct * sends) f |= kFailures;
    if (t.rejoins && s.rejoin >= t.rejoins) f |= kRejoins;
    return f;
}

// The name of one flag bit, as the web UI gets it; nullptr for anything else.
inline const char* flag_name(unsigned bit) {
    switch (bit) {
        case kLqi:      return "lqi";
        case kRssi:     return "rssi";
        case kRoutes:   return "routes";
        case kFailures: return "failures";
        case kRejoins:  return "rejoins";
        default:        return nullptr;
    }
}

// ---- Many devices -------------------------------------------------------------------------------------------------

// N entries, filled in order; a device when full takes the slot of the one heard longest ago. Not thread-safe: the
// glue guards it (esp_zb_linkstat.cpp).
template <size_t N>
struct Table {
    Entry  e[N];
    size_t n = 0;

    Entry* find(uint64_t ieee) {
        if (!ieee) return nullptr;
        for (size_t i = 0; i < n; ++i)
            if (e[i].ieee == ieee) return &e[i];
        return nullptr;
    }
    const Entry* find(uint64_t ieee) const { return const_cast<Table*>(this)->find(ieee); }

    // The entry of `ieee`, made (cleared) when there is none. nullptr for ieee 0.
    Entry* get(uint64_t ieee, uint32_t now_s) {
        if (!ieee) return nullptr;
        if (Entry* f = find(ieee)) return f;
        size_t i = n;
        if (n < N) {
            ++n;
        } else {
            i = 0;
            for (size_t j = 1; j < N; ++j)
                if (e[j].rx_s < e[i].rx_s) i = j;
        }
        e[i] = Entry{};
        e[i].ieee = ieee;
        e[i].rx_s = now_s;
        return &e[i];
    }
};

}  // namespace zblink
