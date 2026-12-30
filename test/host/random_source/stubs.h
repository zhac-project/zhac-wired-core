// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <cstdint>
#ifndef MIN_REV
#define MIN_REV 0
#endif
#define HAL_CONFIG(x) MIN_REV
#define ESP_OK 0
#define BIT(n) (1u << (n))
#define ESP_SYSTEM_INIT_FN(f, stage, cores, prio) extern const int f##_prio = prio; int f()
#define ESP_LOGE(tag, ...) host_error()
#define WDEV_RND_REG 0
#define REG_READ(a) host_register()
void bootloader_random_enable();
void bootloader_random_disable();
void trng_ll_enable();
void esp_rom_delay_us(uint32_t);
void host_error();
uint32_t host_register();
