// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// status_led.cpp — see status_led.h.
#include "status_led.h"

#include "sdkconfig.h"

#if CONFIG_ZHAC_STATUS_LED_GPIO >= 0

#include <cstdint>
#include <cstring>

#include "device_cmd.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "event_bus.h"
#include "led_strip.h"
#include "local_dev.h"
#include "status_led_core.h"

static const char* TAG = "status_led";

namespace {

constexpr uint8_t  kLevel      = 40;    // out of 255: a dev-board LED is bright
constexpr uint32_t kTickMs     = 100;
constexpr uint32_t kFlashMs    = 120;   // one blue flash per traffic burst
constexpr uint32_t kBlinkTicks = 5;     // green: 500 ms on, 500 ms off
constexpr uint32_t kAttentionMs = 250;  // white: 250 ms on, 250 ms off

led_strip_handle_t s_strip = nullptr;
esp_timer_handle_t s_tick  = nullptr;
// Deadlines in ms (now_ms() scale), 0 = none: written by whoever asks, read and cleared on the timer task.
volatile uint32_t  s_flash_until_ms = 0;       // written on the pump task
volatile uint32_t  s_attention_until_ms[2] = {0, 0};   // by StatusLedAttn
uint32_t           s_ticks = 0;
uint8_t            s_cur[3] = {0, 0, 0};

uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

// Only touch the strip when the colour changes: one RMT frame per change.
void show(uint8_t r, uint8_t g, uint8_t b) {
    if (r == s_cur[0] && g == s_cur[1] && b == s_cur[2]) return;
    s_cur[0] = r; s_cur[1] = g; s_cur[2] = b;
    if (!r && !g && !b) { led_strip_clear(s_strip); return; }
    led_strip_set_pixel(s_strip, 0, r, g, b);
    led_strip_refresh(s_strip);
}

void on_tick(void*) {
    s_ticks++;
    const uint32_t now = now_ms();
    // All of them every tick, so every one that is over gets cleared.
    const bool pairing  = led_deadline::live(&s_attention_until_ms[static_cast<int>(StatusLedAttn::PAIRING)], now);
    const bool identify = led_deadline::live(&s_attention_until_ms[static_cast<int>(StatusLedAttn::IDENTIFY)], now);
    const bool flash    = led_deadline::live(&s_flash_until_ms, now);
    if (pairing || identify) {
        const uint8_t w = ((now / kAttentionMs) & 1) ? 0 : kLevel;
        show(w, w, w);
        return;
    }
    if (flash) { show(0, 0, kLevel); return; }
    bool open = false;
    int  remaining = 0;
    device_cmd_permit_join_status(&open, &remaining);
    if (open) { show(0, ((s_ticks / kBlinkTicks) & 1) ? kLevel : 0, 0); return; }
    show(0, 0, 0);
}

void on_traffic(const Event& e) {
    uint64_t ieee;
    std::memcpy(&ieee, e.data, sizeof(ieee));   // every subscribed payload starts with the ieee
    if (local_dev_is(ieee)) return;              // the hub's own devices are not radio traffic
    s_flash_until_ms = led_deadline::at(now_ms(), kFlashMs);
}

}  // namespace

void status_led_start(void) {
    // Zero-filled, then set: led_strip 3.1 added `timings` (custom models
    // only), and a designated initializer that skips a member fails
    // -Werror=missing-field-initializers on one version or the other.
    led_strip_config_t sc = {};
    sc.strip_gpio_num         = CONFIG_ZHAC_STATUS_LED_GPIO;
    sc.max_leds               = 1;
    sc.led_model              = LED_MODEL_WS2812;
    sc.color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB;
    led_strip_rmt_config_t rc = {
        .clk_src       = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,   // 100 ns ticks: WS2812 timing
        .mem_block_symbols = 0,   // driver default
        .flags         = { .with_dma = false },
    };
    const esp_err_t e = led_strip_new_rmt_device(&sc, &rc, &s_strip);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "no status LED on GPIO %d (%s)", CONFIG_ZHAC_STATUS_LED_GPIO, esp_err_to_name(e));
        s_strip = nullptr;
        return;
    }
    led_strip_clear(s_strip);
    // One queued event is enough to flash; each slot is 104 B (research 2026-11-18 A8).
    event_bus_subscribe(EventType::ZCL_ATTR,    on_traffic, nullptr, 1);
    event_bus_subscribe(EventType::ZCL_RAW,     on_traffic, nullptr, 1);
    event_bus_subscribe(EventType::DEVICE_JOIN, on_traffic, nullptr, 1);
    const esp_timer_create_args_t args = { .callback = on_tick, .arg = nullptr,
                                           .dispatch_method = ESP_TIMER_TASK, .name = "status_led",
                                           .skip_unhandled_events = true };
    if (esp_timer_create(&args, &s_tick) == ESP_OK) esp_timer_start_periodic(s_tick, kTickMs * 1000);
    ESP_LOGI(TAG, "status LED on GPIO %d: green blink = join open, blue flash = Zigbee traffic",
             CONFIG_ZHAC_STATUS_LED_GPIO);
}

bool status_led_present(void) { return s_strip != nullptr; }

void status_led_attention(StatusLedAttn which, uint32_t ms) {
    s_attention_until_ms[static_cast<int>(which)] = ms ? led_deadline::at(now_ms(), ms) : 0;
}

#else
void status_led_start(void) {}
bool status_led_present(void) { return false; }
void status_led_attention(StatusLedAttn, uint32_t) {}
#endif
