// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: see ../run.sh.
#pragma once
#include "FreeRTOS.h"
typedef void* SemaphoreHandle_t;
#ifdef __cplusplus
extern "C" {
#endif
SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t m, TickType_t t);
BaseType_t xSemaphoreGive(SemaphoreHandle_t m);
SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t n);
void vSemaphoreDelete(SemaphoreHandle_t m);
#ifdef __cplusplus
}
#endif
