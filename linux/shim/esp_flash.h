// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "esp_err.h"
#include <stddef.h>
#include <stdint.h>
typedef void esp_flash_t;
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_flash_get_size(esp_flash_t* chip, uint32_t* out);
esp_err_t esp_flash_read(esp_flash_t* chip, void* to, uint32_t from, uint32_t n);
#ifdef __cplusplus
}
#endif
