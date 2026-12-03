// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: the test runs the task's steps itself; xTaskCreate only records what it was asked.
#pragma once
#include "FreeRTOS.h"
typedef void* TaskHandle_t;
typedef void (*TaskFunction_t)(void*);
extern const char* g_task_name;
extern unsigned    g_task_stack, g_task_prio;
inline BaseType_t xTaskCreate(TaskFunction_t, const char* n, unsigned stack, void*, unsigned prio, TaskHandle_t*) {
    g_task_name = n; g_task_stack = stack; g_task_prio = prio;
    return pdPASS;
}
inline void vTaskDelay(TickType_t ms) { OUTSIDE_LOCK("vTaskDelay"); g_now_us += static_cast<uint64_t>(ms) * 1000; }
