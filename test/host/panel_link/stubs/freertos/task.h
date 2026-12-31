// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: see ../run.sh.
#pragma once
#include "FreeRTOS.h"
typedef void* TaskHandle_t;
#ifdef __cplusplus
extern "C" {
#endif
BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*fn)(void*), const char* name, uint32_t stack, void* arg, UBaseType_t prio, TaskHandle_t* out,
                                           BaseType_t core, UBaseType_t caps);
void vTaskDeleteWithCaps(TaskHandle_t t);
void vTaskDelay(TickType_t t);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
#ifdef __cplusplus
}
#endif
