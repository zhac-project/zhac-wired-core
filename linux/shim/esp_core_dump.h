// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "esp_err.h"
#include <stddef.h>
#include <stdint.h>
typedef struct {
    char exc_task[16];
    uint32_t exc_pc;
    uint8_t app_elf_sha256[65];
    struct { uint32_t mcause; } ex_info;
} esp_core_dump_summary_t;
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_core_dump_image_check(void);
esp_err_t esp_core_dump_image_get(size_t* addr, size_t* size);
esp_err_t esp_core_dump_image_erase(void);
esp_err_t esp_core_dump_get_summary(esp_core_dump_summary_t* out);
esp_err_t esp_core_dump_get_panic_reason(char* out, size_t cap);
#ifdef __cplusplus
}
#endif
