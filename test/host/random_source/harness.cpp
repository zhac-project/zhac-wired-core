// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef CONFIG_IDF_TARGET_ESP32S31
#define CONFIG_IDF_TARGET_ESP32S31 0
#endif
#ifndef CONFIG_IDF_TARGET_ESP32P4
#define CONFIG_IDF_TARGET_ESP32P4 0
#endif
#include "stubs.h"
#include "hub_random.h"
#include <cstdio>

static bool g_adc_source, g_ring;     // the two noise sources; S31 and P4 v3.x have the ring oscillator
static int  g_errors, g_fails;
static uint32_t g_reg = 0x5aa5;
constexpr bool kHasRing = CONFIG_IDF_TARGET_ESP32S31 || MIN_REV >= 300;
void bootloader_random_enable()  { g_adc_source = !CONFIG_IDF_TARGET_ESP32S31; g_ring = kHasRing; }
void bootloader_random_disable() { g_adc_source = g_ring = false; }
void trng_ll_enable()            { g_ring = true; }
void esp_rom_delay_us(uint32_t)  {}
void host_error()                { g_errors++; }
uint32_t host_register()         { return g_adc_source || g_ring ? g_reg += 0x9e3779b9 : g_reg; }

extern const int hub_random_source_on_prio;
int hub_random_source_on();
static void expect(const char* what, bool ok) { std::printf("%s %s\n", ok ? "ok  " : "FAIL", what); g_fails += !ok; }

int main() {
    expect("a register that stands still is an error in the log", !hub_random_ok() && g_errors == 1);
    expect("the source is switched on before PSA crypto takes its seed (104)", hub_random_source_on_prio < 104);
    hub_random_source_on();
    expect("with the source on: no error", hub_random_ok() && g_errors == 1);
    hub_random_free_adc();
    expect("the ADC is free for the owner's pins", !g_adc_source);
    if (kHasRing) expect("the chip's own source goes on without the ADC", g_ring && hub_random_ok());
    else          expect("a chip without one says so", !hub_random_ok() && g_errors == 2);
    hub_random_free_adc();
    expect("a second ADC unit changes nothing", !g_adc_source && g_ring == kHasRing);
    return g_fails;
}
