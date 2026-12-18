// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// status_led_core — the millisecond deadlines of the status LED (status_led.cpp), pure so the 32-bit wrap is
// host-tested. A deadline is a uint32_t on the esp_timer ms clock; 0 means "none".
#pragma once

#include <cstdint>

namespace led_deadline {

// now + ms, never 0.
inline uint32_t at(uint32_t now, uint32_t ms) {
    const uint32_t u = now + ms;
    return u ? u : 1;
}

// A deadline is live while it lies ahead. Once over it is cleared, so the signed difference cannot read as "ahead"
// again after 24.8 days; only if nobody set it again in the meantime (the setter is another task).
inline bool live(volatile uint32_t* until, uint32_t now) {
    uint32_t u = *until;
    if (u == 0) return false;
    if (static_cast<int32_t>(u - now) > 0) return true;
    __atomic_compare_exchange_n(until, &u, 0u, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    return false;
}

}  // namespace led_deadline
