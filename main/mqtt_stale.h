// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The devices whose whole state the MQTT broker may lack (review 2026-12-16 R18): their last state publish was
// refused (the client's queue full, no memory) or skipped (the broker down), or the client (re)connected -- QoS 0,
// so whatever went out while the broker was away is gone. mqtt_glue republishes them a few at a time, after the
// state publishes of each later event (a report, a device seen). The event pump's only: no lock. Host-checked in
// test/host/mqtt_state.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

constexpr int kMqttStaleEach = 2;   // republished per event, so a reconnect with many devices is no burst

template <size_t N>
class MqttStale {
 public:
    void mark(uint64_t ieee) {   // once; a full list keeps its first N (N = the pool's size)
        for (size_t i = 0; i < n_; i++) if (ieees_[i] == ieee) return;
        if (n_ < N) ieees_[n_++] = ieee;
    }
    void forget(uint64_t ieee) {   // a removed device: its retained state was cleared, never republish it
        for (size_t i = 0; i < n_; i++)
            if (ieees_[i] == ieee) { std::memmove(ieees_ + i, ieees_ + i + 1, (--n_ - i) * sizeof(uint64_t)); return; }
    }
    bool first(uint64_t* ieee) const { if (!n_) return false; *ieee = ieees_[0]; return true; }
    void drop_first() { if (n_) std::memmove(ieees_, ieees_ + 1, --n_ * sizeof(uint64_t)); }
    size_t size() const { return n_; }
    // mqtt_gw_connections(): true once for each new connection.
    bool reconnected(uint32_t connections) {
        const bool r = connections != seen_;
        seen_ = connections;
        return r;
    }

 private:
    uint64_t ieees_[N] = {};
    size_t   n_ = 0;
    uint32_t seen_ = 0;
};
