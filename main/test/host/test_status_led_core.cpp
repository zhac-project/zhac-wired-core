// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// status_led_core.h (R7): the 32-bit millisecond deadlines behind the LED's white blink and blue flash.
#include "status_led_core.h"

#include <cstdio>

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

int main() {
    using namespace led_deadline;
    volatile uint32_t d = 0;
    CHECK(!live(&d, 5000), "none_is_not_live");

    d = at(1000, 500);
    CHECK(live(&d, 1000) && live(&d, 1499), "live_until_the_deadline");
    CHECK(!live(&d, 1500) && d == 0, "over_at_the_deadline_and_cleared");
    CHECK(!live(&d, 1500u + 0x80000000u) && !live(&d, 1500u + 0x90000000u), "stays_over_after_24_8_days");

    d = at(0xFFFFFF00u, 500);   // the clock wraps inside the interval
    CHECK(live(&d, 0xFFFFFFF0u) && live(&d, 0x00000010u) && !live(&d, 0x00000200u), "wrapping_clock_is_fine");

    CHECK(at(0xFFFFFFFFu, 1) == 1, "a_deadline_that_lands_on_zero_is_one");
    CHECK(at(0xFFFFFFFFu, 0) == 0xFFFFFFFFu, "other_values_are_kept");

    // Two askers, two deadlines: one ending leaves the other.
    volatile uint32_t pairing = at(1000, 60000), identify = at(1000, 10000);
    CHECK(live(&pairing, 12000) && !live(&identify, 12000), "identify_over_pairing_still_blinks");
    pairing = 0;
    identify = at(20000, 10000);
    CHECK(!live(&pairing, 20001) && live(&identify, 20001), "pairing_cleared_identify_still_blinks");

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nstatus_led_core OK\n", g_fail);
    return g_fail;
}
