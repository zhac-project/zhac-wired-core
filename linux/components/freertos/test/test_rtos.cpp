// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// What the hub relies on in FreeRTOS, checked against rtos_pthread.cpp. Built with ThreadSanitizer by run.sh.
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include <atomic>
#include <cstdio>
#include <cstring>

static int s_fail, s_ok;
#define CHECK(x) do { if (x) s_ok++; else { s_fail++; printf("FAIL %s:%d  %s\n", __func__, __LINE__, #x); } } while (0)

static TickType_t since(TickType_t t) { return xTaskGetTickCount() - t; }

static void queues() {
    QueueHandle_t q = xQueueCreate(2, sizeof(int));
    int v = 1, out = 0;
    CHECK(xQueueSend(q, &v, 0) == pdTRUE);
    v = 2;
    CHECK(xQueueSend(q, &v, 0) == pdTRUE);
    v = 3;
    TickType_t t = xTaskGetTickCount();
    CHECK(xQueueSend(q, &v, pdMS_TO_TICKS(30)) == errQUEUE_FULL);
    CHECK(since(t) >= 30 && since(t) < 300);
    CHECK(uxQueueMessagesWaiting(q) == 2 && uxQueueSpacesAvailable(q) == 0);
    CHECK(xQueuePeek(q, &out, 0) == pdTRUE && out == 1);
    CHECK(xQueueReceive(q, &out, 0) == pdTRUE && out == 1);
    v = 9;
    CHECK(xQueueSendToFront(q, &v, 0) == pdTRUE);
    CHECK(xQueueReceive(q, &out, 0) == pdTRUE && out == 9);
    CHECK(xQueueReceive(q, &out, 0) == pdTRUE && out == 2);
    t = xTaskGetTickCount();
    CHECK(xQueueReceive(q, &out, pdMS_TO_TICKS(30)) == pdFALSE);
    CHECK(since(t) >= 30);
    vQueueDelete(q);

    q = xQueueCreate(1, sizeof(int));
    v = 5; xQueueOverwrite(q, &v);
    v = 6; xQueueOverwrite(q, &v);
    CHECK(uxQueueMessagesWaiting(q) == 1 && xQueueReceive(q, &out, 0) == pdTRUE && out == 6);
    vQueueDelete(q);

    q = xQueueCreateWithCaps(4, sizeof(int), 0);   // a producer that has to wait for the consumer
    xTaskCreate([](void* a) {
        for (int i = 0; i < 200; i++) xQueueSend((QueueHandle_t)a, &i, portMAX_DELAY);
        vTaskDelete(nullptr);
    }, "producer", 2048, q, 5, nullptr);
    int sum = 0;
    bool order = true;
    for (int i = 0; i < 200; i++) {
        CHECK(xQueueReceive(q, &out, pdMS_TO_TICKS(2000)) == pdTRUE);
        order &= out == i;
        sum += out;
    }
    CHECK(order && sum == 199 * 200 / 2);
    vQueueDeleteWithCaps(q);
}

static void mutexes() {
    SemaphoreHandle_t m = xSemaphoreCreateMutex();
    CHECK(xSemaphoreTake(m, 0) == pdTRUE);
    CHECK(xSemaphoreGetMutexHolder(m) == xTaskGetCurrentTaskHandle());
    CHECK(xSemaphoreTake(m, pdMS_TO_TICKS(20)) == pdFALSE);   // not recursive
    CHECK(xSemaphoreGive(m) == pdTRUE);
    CHECK(xSemaphoreGetMutexHolder(m) == nullptr);
    CHECK(xSemaphoreGive(m) == pdFALSE);                      // already free

    static int counter;   // plain int: ThreadSanitizer complains if the mutex does not protect it
    static SemaphoreHandle_t done;
    done = xSemaphoreCreateCounting(4, 0);
    counter = 0;
    for (int n = 0; n < 4; n++)
        xTaskCreate([](void* a) {
            for (int i = 0; i < 1000; i++) {
                xSemaphoreTake((SemaphoreHandle_t)a, portMAX_DELAY);
                counter++;
                xSemaphoreGive((SemaphoreHandle_t)a);
            }
            xSemaphoreGive(done);
            vTaskDelete(nullptr);
        }, "adder", 2048, m, 5, nullptr);
    for (int n = 0; n < 4; n++) CHECK(xSemaphoreTake(done, pdMS_TO_TICKS(5000)) == pdTRUE);
    CHECK(counter == 4000);
    CHECK(uxSemaphoreGetCount(done) == 0);
    vSemaphoreDelete(done);
    vSemaphoreDelete(m);

    SemaphoreHandle_t r = xSemaphoreCreateRecursiveMutex();
    CHECK(xSemaphoreTakeRecursive(r, 0) == pdTRUE && xSemaphoreTakeRecursive(r, 0) == pdTRUE);
    CHECK(xSemaphoreGiveRecursive(r) == pdTRUE);
    CHECK(xSemaphoreGetMutexHolder(r) == xTaskGetCurrentTaskHandle());   // still held once
    static std::atomic<int> got;
    got = -1;
    xTaskCreate([](void* a) {
        const bool early = xSemaphoreGiveRecursive((SemaphoreHandle_t)a) == pdTRUE;   // not the holder
        const bool ok = xSemaphoreTakeRecursive((SemaphoreHandle_t)a, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (ok) xSemaphoreGiveRecursive((SemaphoreHandle_t)a);
        got = early ? 2 : ok;
        vTaskDelete(nullptr);
    }, "other", 2048, r, 5, nullptr);
    vTaskDelay(pdMS_TO_TICKS(30));
    CHECK(got == -1);
    CHECK(xSemaphoreGiveRecursive(r) == pdTRUE);
    for (int i = 0; i < 100 && got == -1; i++) vTaskDelay(10);
    CHECK(got == 1);
    vTaskDelay(20);
    vSemaphoreDelete(r);

    SemaphoreHandle_t b = xSemaphoreCreateBinary();
    CHECK(xSemaphoreTake(b, 0) == pdFALSE);
    CHECK(xSemaphoreGive(b) == pdTRUE && xSemaphoreGive(b) == pdFALSE);
    CHECK(xSemaphoreTake(b, 0) == pdTRUE);
    vSemaphoreDelete(b);
    static StaticSemaphore_t buf;
    SemaphoreHandle_t st = xSemaphoreCreateMutexStatic(&buf);
    CHECK(st && xSemaphoreTake(st, 0) == pdTRUE && xSemaphoreGive(st) == pdTRUE);
    vSemaphoreDelete(st);
}

static void notifications() {
    static std::atomic<uint32_t> seen;
    seen = 0;
    TaskHandle_t h = nullptr;
    xTaskCreate([](void*) {
        seen += ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        uint32_t bits = 0;
        if (xTaskNotifyWait(0, UINT32_MAX, &bits, pdMS_TO_TICKS(2000)) == pdTRUE) seen += bits;
        if (xTaskNotifyWait(0, UINT32_MAX, &bits, pdMS_TO_TICKS(20)) == pdFALSE) seen += 1000;
        seen += 100000;
        vTaskSuspend(nullptr);   // deleted from outside, as esp_event does
    }, "taker", 2048, nullptr, 5, &h);
    vTaskDelay(20);
    CHECK(seen == 0);
    xTaskNotifyGive(h);
    while (seen < 1) vTaskDelay(1);
    xTaskNotify(h, 0x30, eSetBits);
    for (int i = 0; i < 300 && seen < 100000; i++) vTaskDelay(10);
    CHECK(seen == 1 + 0x30 + 1000 + 100000);
    CHECK(strcmp(pcTaskGetName(h), "taker") == 0);
    vTaskDelete(h);
    xTaskNotifyGive(xTaskGetCurrentTaskHandle());
    xTaskNotifyGive(xTaskGetCurrentTaskHandle());
    CHECK(ulTaskNotifyTake(pdFALSE, 0) == 2);   // counts down by one
    CHECK(ulTaskNotifyTake(pdTRUE, 0) == 1);
    CHECK(ulTaskNotifyTake(pdTRUE, 0) == 0);
}

static void event_groups() {
    EventGroupHandle_t e = xEventGroupCreate();
    CHECK(xEventGroupWaitBits(e, 3, pdTRUE, pdFALSE, 10) == 0);
    xTaskCreate([](void* a) {
        vTaskDelay(10); xEventGroupSetBits((EventGroupHandle_t)a, 1);
        vTaskDelay(10); xEventGroupSetBits((EventGroupHandle_t)a, 2);
        vTaskDelete(nullptr);
    }, "setter", 2048, e, 5, nullptr);
    CHECK((xEventGroupWaitBits(e, 3, pdTRUE, pdTRUE, pdMS_TO_TICKS(2000)) & 3) == 3);
    CHECK(xEventGroupGetBits(e) == 0);   // cleared on exit
    xEventGroupSetBits(e, 6);
    CHECK(xEventGroupWaitBits(e, 2, pdFALSE, pdFALSE, 0) == 6);
    CHECK(xEventGroupClearBits(e, 2) == 6 && xEventGroupGetBits(e) == 4);
    vEventGroupDelete(e);
}

static void timers() {
    static std::atomic<int> once, many;
    once = many = 0;
    TimerHandle_t a = xTimerCreate("once", 20, pdFALSE, (void*)7, [](TimerHandle_t t) { once += (int)(intptr_t)pvTimerGetTimerID(t); });
    TimerHandle_t b = xTimerCreate("many", 10, pdTRUE, nullptr, [](TimerHandle_t) { many++; });
    CHECK(xTimerIsTimerActive(a) == pdFALSE);
    CHECK(xTimerStart(a, 0) == pdPASS && xTimerStart(b, 0) == pdPASS);
    CHECK(xTimerIsTimerActive(a) == pdTRUE);
    vTaskDelay(125);
    CHECK(once == 7 && xTimerIsTimerActive(a) == pdFALSE);
    CHECK(many >= 8 && many <= 13);
    xTimerStop(b, 0);
    const int at = many;
    vTaskDelay(40);
    CHECK(many <= at + 1);
    xTimerChangePeriod(a, 60, 0);    // starts it too
    vTaskDelay(30);
    xTimerReset(a, 0);               // counts from here again
    vTaskDelay(45);
    CHECK(once == 7);
    vTaskDelay(40);
    CHECK(once == 14);
    // A timer that deletes itself in its own callback.
    TimerHandle_t c = xTimerCreate("self", 5, pdFALSE, nullptr, [](TimerHandle_t t) { xTimerDelete(t, 0); });
    xTimerStart(c, 0);
    vTaskDelay(30);
    xTimerDelete(a, 0);
    xTimerDelete(b, 0);

    // Deleted from outside while its callback runs, what it uses freed on the timer task afterwards (esp_timer_delete).
    static std::atomic<int> in, freed;
    in = freed = 0;
    int* mem = new int(5);
    TimerHandle_t d = xTimerCreate("late", 5, pdFALSE, mem, [](TimerHandle_t t) {
        in = 1;
        vTaskDelay(30);
        in = *static_cast<int*>(pvTimerGetTimerID(t));
    });
    xTimerStart(d, 0);
    while (!in) vTaskDelay(1);
    xTimerDelete(d, 0);
    xTimerPendFunctionCall([](void* p, uint32_t b) { delete static_cast<int*>(p); freed = b; }, mem, 3, 0);
    CHECK(freed == 0);
    vTaskDelay(60);
    CHECK(in == 5 && freed == 3);
}

static void task_list() {
    CHECK(uxTaskGetNumberOfTasks() >= 1);
    TaskStatus_t st[32];
    uint32_t dummy = 0;
    const UBaseType_t n = uxTaskGetSystemState(st, 32, nullptr);
    bool me = false;
    for (UBaseType_t i = 0; i < n; i++) me |= st[i].xHandle == xTaskGetCurrentTaskHandle();
    CHECK(me);
    volatile double x = 1;
    for (int i = 0; i < 3000000; i++) x = x * 1.0000001;
    TaskStatus_t mine{};
    vTaskGetInfo(nullptr, &mine, pdFALSE, eInvalid);
    CHECK(mine.ulRunTimeCounter > 0);   // microseconds of processor time
    TaskStatus_t idle0{}, idle1{};
    CHECK(xTaskGetIdleTaskHandleForCore(0) && !xTaskGetIdleTaskHandleForCore(1));
    const unsigned long run = ulPortGetRunTime();
    vTaskGetInfo(xTaskGetIdleTaskHandleForCore(0), &idle0, pdFALSE, eInvalid);
    vTaskDelay(100);
    vTaskGetInfo(xTaskGetIdleTaskHandleForCore(0), &idle1, pdFALSE, eInvalid);
    const long rest = idle1.ulRunTimeCounter - idle0.ulRunTimeCounter;   // asleep: nearly all of the time is idle
    CHECK(rest > 80000 && rest <= (long)(ulPortGetRunTime() - run));
    (void)dummy;
    TickType_t w = xTaskGetTickCount(), t = w;
    vTaskDelayUntil(&w, 20);
    vTaskDelayUntil(&w, 20);
    CHECK(since(t) >= 40 && since(t) < 200);
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    portENTER_CRITICAL(&mux);
    portENTER_CRITICAL(&mux);   // nests
    portEXIT_CRITICAL(&mux);
    portEXIT_CRITICAL(&mux);
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    queues();
    mutexes();
    notifications();
    event_groups();
    timers();
    task_list();
    printf("%d ok, %d failed\n", s_ok, s_fail);
    return s_fail ? 1 : 0;
}
