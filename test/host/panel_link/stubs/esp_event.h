// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: see ../run.sh.
#pragma once
#include "esp_err.h"
#include "esp_event_base.h"
#include "freertos/FreeRTOS.h"
static inline esp_err_t esp_event_post(esp_event_base_t b, int32_t id, const void* d, size_t n, TickType_t t) {
    (void)b, (void)id, (void)d, (void)n, (void)t;
    return ESP_OK;
}
