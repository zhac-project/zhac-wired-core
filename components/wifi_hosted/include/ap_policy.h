// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// When the set-up access point opens and closes, on the boards and on Linux. Pure; checked by test/host/ap_policy.
#pragma once
#include <cstdint>

constexpr uint32_t kApAfterMs      = 30 * 1000;        // fresh hub: no network this long -> AP
constexpr uint32_t kApAfterSetUpMs = 15 * 60 * 1000;   // set-up hub: only after this long
constexpr uint32_t kApGraceMs      = 120 * 1000;       // network held this long -> AP off
constexpr uint32_t kApMaxMs        = 30 * 60 * 1000;   // AP off after this, used or not

// +1 open the AP, -1 close it, 0 leave it. down_ms / up_ms: how long the hub
// has been without / with a network (0 while the other holds); open_ms: how
// long the AP has been up. settled: a network has held kApGraceMs this boot,
// after which a lost network (an outage, a jammed Wi-Fi) opens nothing until
// the next boot.
inline int ap_step(bool ap_up, bool disabled, bool set_up, bool settled, uint32_t down_ms, uint32_t up_ms,
                   uint32_t open_ms) {
    if (!ap_up) return !disabled && !settled && down_ms >= (set_up ? kApAfterSetUpMs : kApAfterMs) ? 1 : 0;
    return disabled || up_ms >= kApGraceMs || open_ms >= kApMaxMs ? -1 : 0;
}
