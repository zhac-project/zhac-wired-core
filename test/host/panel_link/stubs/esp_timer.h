// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: see ../run.sh.
#pragma once
#include <stdbool.h>
#include "esp_err.h"
typedef struct fake_timer* esp_timer_handle_t;
typedef enum { ESP_TIMER_TASK } esp_timer_dispatch_t;
typedef struct {
    void (*callback)(void*);
    void* arg;
    esp_timer_dispatch_t dispatch_method;
    const char* name;
    bool skip_unhandled_events;
} esp_timer_create_args_t;
#ifdef __cplusplus
extern "C" {
#endif
int64_t esp_timer_get_time(void);
esp_err_t esp_timer_create(const esp_timer_create_args_t* a, esp_timer_handle_t* out);
esp_err_t esp_timer_start_periodic(esp_timer_handle_t t, uint64_t us);
#ifdef __cplusplus
}
#endif
