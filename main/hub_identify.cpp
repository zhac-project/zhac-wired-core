// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// hub_identify.cpp — see hub_identify.h. The rule for ok-or-reason is hub_identify_core.h.
#include "hub_identify.h"

#include <cstdio>

#include "esp_timer.h"
#include "hub_identify_core.h"
#include "sound.h"
#include "status_led.h"

namespace {

constexpr const char* kSound = "triple_beep";   // a built-in that loops
constexpr int64_t     kSoundUs = 8 * 1000 * 1000;
constexpr uint32_t    kLedMs = 10 * 1000;

esp_timer_handle_t s_stop = nullptr;

// One-shot: stops the beeps by name, so a sound someone else started in the meantime is not cut.
void on_stop(void*) { sound_stop(kSound); }

// A second call restarts the 8 s. A failed create only means the beeps run until stopped by hand (sound_stop).
void arm_stop() {
    if (!s_stop) {
        const esp_timer_create_args_t args = { .callback = on_stop, .arg = nullptr, .dispatch_method = ESP_TIMER_TASK,
                                               .name = "hub_identify", .skip_unhandled_events = true };
        if (esp_timer_create(&args, &s_stop) != ESP_OK) { s_stop = nullptr; return; }
    }
    esp_timer_stop(s_stop);   // not running: an error we do not care about
    esp_timer_start_once(s_stop, kSoundUs);
}

}  // namespace

bool hub_identify_available() { return sound_present() || status_led_present(); }

const char* hub_identify(bool* sound, bool* led, char* why, size_t cap) {
    const bool has_speaker = sound_present(), has_led = status_led_present();
    char refusal[96] = "";
    bool played = false;
    if (has_speaker) {
        const SoundResult r = sound_play(kSound, -1, true);   // default volume; a muted speaker plays nothing
        played = r == SoundResult::OK;
        if (!played) sound_refusal(r, sound_error(), refusal, sizeof(refusal));
    }
    if (played) arm_stop();
    if (has_led) status_led_attention(kLedMs);
    if (sound) *sound = played;
    if (led) *led = has_led;
    const char* err = identify_error(has_speaker, has_led, refusal, played, has_led);
    if (!err) return nullptr;
    std::snprintf(why, cap, "%s", err);   // `refusal` is a local: hand out the caller's copy
    return why;
}
