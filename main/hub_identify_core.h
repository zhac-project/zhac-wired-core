// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// hub_identify_core — when "find my hub" (WS hub.identify, R7) answers ok and when it gives a reason. Pure, so the
// rule is host-tested; hub_identify.cpp does the beeping and the blinking.
#pragma once

// nullptr when something worked (the beeps play or the LED blinks). A board with neither speaker nor LED says so;
// otherwise the speaker's refusal text (sound_refusal(): "muted", "speaker off: ..."). A blinking LED is enough, so a
// muted speaker is no error on a board that has one.
inline const char* identify_error(bool has_speaker, bool has_led, const char* sound_refusal, bool sound_played, bool led_blinked) {
    if (sound_played || led_blinked) return nullptr;
    if (!has_speaker && !has_led) return "no speaker or status LED on this board";
    return sound_refusal && *sound_refusal ? sound_refusal : "could not identify";
}
