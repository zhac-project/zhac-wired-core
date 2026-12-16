// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: the test runs the task's steps itself; xTaskCreate only records what it was asked (g_task_fail: it
// fails). vTaskDelay moves the clock and then runs g_on_delay, so a test can act while the restore waits; so does
// ulTaskNotifyTake (the task's wait). xTaskNotifyGive runs g_on_notify: what the woken task does before the hook
// looks again (R02); none = the task is busy.
#pragma once
#include <functional>
#include "FreeRTOS.h"
typedef void* TaskHandle_t;
typedef void (*TaskFunction_t)(void*);
extern const char* g_task_name;
extern unsigned    g_task_stack, g_task_prio;
extern bool        g_task_fail;
extern std::function<void()> g_on_delay, g_on_notify;
inline BaseType_t xTaskCreate(TaskFunction_t, const char* n, unsigned stack, void*, unsigned prio, TaskHandle_t* t) {
    g_task_name = n; g_task_stack = stack; g_task_prio = prio;
    if (g_task_fail) return pdFALSE;
    if (t) *t = reinterpret_cast<TaskHandle_t>(1);
    return pdPASS;
}
inline BaseType_t xTaskNotifyGive(TaskHandle_t) {
    OUTSIDE_LOCK("xTaskNotifyGive");
    if (g_on_notify) g_on_notify();
    return pdPASS;
}
inline void vTaskDelay(TickType_t ms) {
    OUTSIDE_LOCK("vTaskDelay");
    g_now_us += static_cast<uint64_t>(ms) * 1000;
    if (g_on_delay) g_on_delay();
}
inline uint32_t ulTaskNotifyTake(BaseType_t, TickType_t ms) {
    vTaskDelay(ms);
    return 0;
}
