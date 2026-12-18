// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// hub_identify.cpp — see hub_identify.h. The rule for ok-or-reason is hub_identify_core.h.
#include "hub_identify.h"

#include <cstdio>

#include "hub_identify_core.h"
#include "sound.h"
#include "status_led.h"

namespace {

constexpr const char* kSound = "triple_beep";   // a built-in that loops
constexpr uint32_t    kIdentifyMs = 10 * 1000;   // the beeps and the white blink alike

}  // namespace

bool hub_identify_available() { return sound_present() || status_led_present(); }

const char* hub_identify(bool* sound, bool* led, char* why, size_t cap) {
    const bool has_speaker = sound_present(), has_led = status_led_present();
    char refusal[96] = "";
    bool played = false;
    if (has_speaker) {
        // Default volume; a muted speaker plays nothing. The player ends the loop itself, so nothing here can cut a
        // sound someone else started later, and a second call restarts the ten seconds.
        const SoundResult r = sound_play_max(kSound, -1, true, kIdentifyMs);
        played = r == SoundResult::OK;
        if (!played) sound_refusal(r, sound_error(), refusal, sizeof(refusal));
    }
    if (has_led) status_led_attention(StatusLedAttn::IDENTIFY, kIdentifyMs);
    if (sound) *sound = played;
    if (led) *led = has_led;
    const char* err = identify_error(has_speaker, has_led, refusal, played, has_led);
    if (!err) return nullptr;
    std::snprintf(why, cap, "%s", err);   // `refusal` is a local: hand out the caller's copy
    return why;
}
