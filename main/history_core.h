// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The last 24 hours of the devices' numbers, in memory until a restart: per value 144 points of ten minutes with the lowest,
// the highest and the last report of each. Pure, on the uptime: the clock may be set or jump without a gap or a fold.
#pragma once

#include "zcl_attribute.h"   // ATTR_KEY_MAX

#include <cmath>
#include <cstdint>
#include <cstring>

namespace history {

inline constexpr uint32_t kStepS  = 600;
inline constexpr uint16_t kPoints = 144;   // 24 h
inline constexpr uint16_t kSeries = 512;   // 1.8 KB each, made with the first report: 0.9 MB of PSRAM at the most

struct Point { float lo, hi, last; };

struct Series {
    char     key[ATTR_KEY_MAX];
    uint32_t bucket;       // the newest ten minutes (uptime / kStepS) of the ring
    uint32_t seen;         // the ten minutes of the last report
    float    before;       // the last report from before the ring's oldest point
    bool     has_before;
    bool     have[kPoints];
    Point    p[kPoints];

    // `ago` ten minutes back from `bucket`; nullptr: no report then, or further back than the ring.
    const Point* at(uint16_t ago) const {
        if (ago >= kPoints || ago > bucket) return nullptr;
        const uint32_t i = (bucket - ago) % kPoints;
        return have[i] ? &p[i] : nullptr;
    }
    // Moves the ring on to bucket `b`; the points that leave it leave their last value in `before`.
    void roll(uint32_t b) {
        if (b <= bucket) return;
        const uint32_t steps = b - bucket < kPoints ? b - bucket : kPoints;
        for (uint32_t n = 1; n <= steps; n++) {   // oldest first
            const uint32_t i = (bucket + n) % kPoints;
            if (have[i]) { before = p[i].last; has_before = true; have[i] = false; }
        }
        bucket = b;
    }
};

// Not locked: history.cpp holds one mutex around it.
struct Store {
    struct Slot { uint64_t ieee; Series* s; };
    Slot     slot[kSeries];
    uint16_t n;

    Series* find(uint64_t ieee, const char* key, uint32_t uptime_s) {
        for (uint16_t i = 0; i < n; i++)
            if (slot[i].ieee == ieee && std::strncmp(slot[i].s->key, key, ATTR_KEY_MAX - 1) == 0) {
                slot[i].s->roll(uptime_s / kStepS);
                return slot[i].s;
            }
        return nullptr;
    }

    // `make` gives a zeroed Series or nullptr. False: no room (every value of the full table reported within a day) or no memory.
    template <class Make>
    bool add(uint64_t ieee, const char* key, float v, uint32_t uptime_s, Make make) {
        const uint32_t b = uptime_s / kStepS;
        Series* s = find(ieee, key, uptime_s);
        if (!s) {
            uint16_t at = n;
            if (n == kSeries) {
                at = 0;
                for (uint16_t i = 1; i < n; i++) if (slot[i].s->seen < slot[at].s->seen) at = i;
                if (slot[at].s->seen + kPoints >= b) return false;
                std::memset(slot[at].s, 0, sizeof(Series));
            } else {
                Series* fresh = make();
                if (!fresh) return false;
                slot[n++].s = fresh;
            }
            s = slot[at].s;
            slot[at].ieee = ieee;
            std::memcpy(s->key, key, strnlen(key, ATTR_KEY_MAX - 1));   // the key was zeroed: it ends
            s->bucket = b;
        }
        const uint32_t i = s->bucket % kPoints;
        Point& p = s->p[i];
        if (!s->have[i]) { p = {v, v, v}; s->have[i] = true; }
        else { p.last = v; if (v < p.lo) p.lo = v; if (v > p.hi) p.hi = v; }
        s->seen = s->bucket;
        return true;
    }

    template <class Free>
    void clear(Free release) {
        for (uint16_t i = 0; i < n; i++) release(slot[i].s);
        n = 0;
    }
};

// The value in effect at each point of the day, oldest first: its last report, else the one before it; NaN before the first.
inline void day(const Series& s, float out[kPoints]) {
    float v = s.has_before ? s.before : NAN;
    for (uint16_t i = 0; i < kPoints; i++) {
        if (const Point* p = s.at(kPoints - 1 - i)) v = p->last;
        out[i] = v;
    }
}

}  // namespace history
