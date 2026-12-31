// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "hub_random.h"

#include <cstdint>

#include "bootloader_random.h"
#include "esp_log.h"
#include "esp_private/startup_internal.h"
#include "esp_rom_sys.h"
#include "hal/config.h"
#include "soc/soc.h"
#include "soc/wdev_reg.h"
#if CONFIG_IDF_TARGET_ESP32P4 && HAL_CONFIG(CHIP_SUPPORT_MIN_REV) >= 300
#include "hal/trng_ll.h"
#define HUB_RANDOM_RING_OSCILLATOR 1
#endif

// 102, where IDF switches it on itself for the chips it covers (hw_random.c); PSA crypto takes its seed at 104.
ESP_SYSTEM_INIT_FN(hub_random_source_on, SECONDARY, BIT(0), 102) {
    bootloader_random_enable();
    return ESP_OK;
}

static bool s_off = false;

bool hub_random_ok() {
    if (s_off) {
        ESP_LOGE("random", "an ADC pin holds this chip's random number source: keys and tokens made now can be weak");
        return false;
    }
    const uint32_t first = REG_READ(WDEV_RND_REG);
    for (int i = 0; i < 32; i++) {
        esp_rom_delay_us(20);
        if (REG_READ(WDEV_RND_REG) != first) return true;
    }
    ESP_LOGE("random", "the chip's random number source stands still: keys and tokens made now can be guessed");
    return false;
}

void hub_random_free_adc() {
#if CONFIG_IDF_TARGET_ESP32P4
    static bool done = false;
    if (done) return;
    done = true;
    bootloader_random_disable();
#if HUB_RANDOM_RING_OSCILLATOR
    trng_ll_enable();   // chip v3: its own noise source, without the ADC
#else
    s_off = true;
#endif
#endif
}
