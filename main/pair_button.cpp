// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// pair_button.cpp — see pair_button.h. The pure rules (window, hold 3-10 s, one pickup) are in pair_core.h
// and auth.cpp; this file only reads the pin while a request waits and tells the owner with the LED.
#include "pair_button.h"

#include "sdkconfig.h"

#if CONFIG_ZHAC_PAIR_BUTTON_GPIO >= 0

#include <cstdint>

#include "auth.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "status_led.h"

static const char* TAG = "pair_button";

namespace {

constexpr gpio_num_t kPin = static_cast<gpio_num_t>(CONFIG_ZHAC_PAIR_BUTTON_GPIO);
constexpr int64_t    kSampleUs = 50 * 1000;
constexpr uint32_t   kBlinkMs = 60 * 1000;   // pair::kWindowMs

esp_timer_handle_t s_timer = nullptr;
bool               s_running = false;

// The httpd task starts the watch while the timer task may be stopping it: one mutex, so a request that begins
// just as the old one ends is never left without its timer.
SemaphoreHandle_t lock() {
    static SemaphoreHandle_t m = xSemaphoreCreateMutex();
    return m;
}

void stop_locked() {
    if (s_timer && s_running) esp_timer_stop(s_timer);
    s_running = false;
    status_led_attention(StatusLedAttn::PAIRING, 0);
}

// One sample every 50 ms while a request waits; auth.cpp says when it is over.
void on_sample(void*) {
    xSemaphoreTake(lock(), portMAX_DELAY);
    if (!auth_pair_tick(gpio_get_level(kPin) == 0)) stop_locked();
    xSemaphoreGive(lock());
}

// False when the pin or the timer would not start: the caller must not leave a request nobody can answer.
bool start_locked() {
    if (!s_timer) {
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << CONFIG_ZHAC_PAIR_BUTTON_GPIO;
        io.mode = GPIO_MODE_INPUT;
        io.pull_up_en = GPIO_PULLUP_ENABLE;   // the button pulls it low
        if (gpio_config(&io) != ESP_OK) {
            ESP_LOGE(TAG, "GPIO %d would not take the button setting", CONFIG_ZHAC_PAIR_BUTTON_GPIO);
            return false;
        }
        const esp_timer_create_args_t args = { .callback = on_sample, .arg = nullptr,
                                               .dispatch_method = ESP_TIMER_TASK, .name = "pair_button",
                                               .skip_unhandled_events = true };
        if (esp_timer_create(&args, &s_timer) != ESP_OK) {
            ESP_LOGE(TAG, "no timer: the button cannot be read");
            s_timer = nullptr;
            return false;
        }
    }
    if (!s_running) {
        if (esp_timer_start_periodic(s_timer, kSampleUs) != ESP_OK) {
            ESP_LOGE(TAG, "the button timer would not start");
            return false;
        }
        s_running = true;
    }
    status_led_attention(StatusLedAttn::PAIRING, kBlinkMs);   // a new request while the last one's timer still runs: a fresh minute
    return true;
}

}  // namespace

bool pair_button_present() { return true; }

bool pair_button_watch(bool on) {
    xSemaphoreTake(lock(), portMAX_DELAY);
    const bool ok = on ? start_locked() : (stop_locked(), true);
    xSemaphoreGive(lock());
    return ok;
}

#else
bool pair_button_present() { return false; }
bool pair_button_watch(bool) { return false; }
#endif
