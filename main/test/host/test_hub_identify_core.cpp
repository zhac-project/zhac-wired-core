// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// "Find my hub" (hub_identify_core.h, R7): when hub.identify answers ok and when it answers with a reason.
#include "hub_identify_core.h"

#include <cstdio>
#include <cstring>

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

static bool is(const char* got, const char* want) { return got && std::strcmp(got, want) == 0; }

int main() {
    // identify_error(has_speaker, has_led, sound_refusal, sound_played, led_blinked)
    CHECK(is(identify_error(false, false, "no speaker on this hub", false, false), "no speaker or status LED on this board"),
          "neither_on_the_board_says_so");
    CHECK(identify_error(false, true, "no speaker on this hub", false, true) == nullptr, "only_led_ok");
    CHECK(identify_error(true, false, nullptr, true, false) == nullptr, "only_sound_ok");
    CHECK(is(identify_error(true, false, "muted", false, false), "muted"), "muted_speaker_without_led_gives_the_reason");
    CHECK(identify_error(true, true, "muted", false, true) == nullptr, "muted_speaker_with_led_is_ok");
    CHECK(is(identify_error(true, false, "speaker off: i2c timeout", false, false), "speaker off: i2c timeout"),
          "a_speaker_that_did_not_start_gives_its_reason");
    CHECK(identify_error(true, true, nullptr, true, true) == nullptr, "both_ok");
    CHECK(identify_error(true, false, nullptr, false, false) != nullptr, "a_refusal_without_text_still_says_something");

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nhub_identify_core OK\n", g_fail);
    return g_fail;
}
