// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// FreeRTOS on Linux threads: the kernel functions the hub and the ESP-IDF parts it uses call, behind IDF's own
// headers. Every task is a real pthread and they run in parallel. IDF's Linux simulator runs one task at a time and
// drives them with signals: its guide warns that printf from two tasks may deadlock and that a task blocked in the
// system (select, read) still counts as ready.
//
// Differences from the chips, on purpose:
//  - priorities and core numbers are kept for display only; the Linux scheduler shares the time;
//  - the stack is at least 512 KB (only touched pages cost memory), so the "never used" figure is the whole stack;
//  - "static" objects live on the heap, the caller's buffer stays unused;
//  - there are no interrupts: the FromISR calls are the plain ones without a wait.
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <vector>

using Clock = std::chrono::steady_clock;
using Lock = std::unique_lock<std::mutex>;

namespace {

[[noreturn]] void die(const char* what) {
    fprintf(stderr, "rtos: %s (task %s)\n", what, pcTaskGetName(nullptr));
    abort();
}

const Clock::time_point s_start = Clock::now();

// For a new object whose handle goes into a plain variable: who reads the handle there sees the whole object (ARM).
template <class T>
T* whole(T* made) {
    std::atomic_thread_fence(std::memory_order_release);
    return made;
}

// Waits until ready() or the ticks (milliseconds) ran out. portMAX_DELAY as the chips' 32-bit value counts as forever too.
template <class Ready>
bool wait(std::condition_variable& cv, Lock& lk, TickType_t ticks, Ready ready) {
    if (ticks >= UINT32_MAX) { cv.wait(lk, ready); return true; }
    if (ticks == 0) return ready();
    return cv.wait_until(lk, Clock::now() + std::chrono::milliseconds(ticks * portTICK_PERIOD_MS), ready);
}

}  // namespace

// ── Tasks ────────────────────────────────────────────────────────────

struct tskTaskControlBlock {
    pthread_t thread{};
    TaskFunction_t fn = nullptr;
    void* arg = nullptr;
    char name[configMAX_TASK_NAME_LEN]{};
    UBaseType_t prio = 0, number = 0;
    size_t stack = 0;
    std::mutex m;                    // the fields below
    std::condition_variable cv;
    uint32_t value = 0;
    bool pending = false, suspended = false;
};

namespace {

// Never destroyed: tasks still run while the process exits.
std::mutex& s_tasks_m = *new std::mutex;
std::vector<TaskHandle_t>& s_tasks = *new std::vector<TaskHandle_t>;
UBaseType_t s_next_number = 1;

void forget(TaskHandle_t t) {
    {
        Lock lk(s_tasks_m);
        std::erase(s_tasks, t);
    }
    delete t;
}

// Takes the task off the list when its thread ends, however it ends (vTaskDelete, cancel, a foreign thread's return).
struct Self {
    TaskHandle_t t = nullptr;
    ~Self() { if (t) forget(t); }
};
thread_local Self tl_self;

TaskHandle_t adopt(const char* name) {   // a thread xTaskCreate did not make (main, a library's)
    auto* t = new tskTaskControlBlock;
    t->thread = pthread_self();
    snprintf(t->name, sizeof t->name, "%s", name);
    tl_self.t = t;
    Lock lk(s_tasks_m);
    t->number = s_next_number++;
    s_tasks.push_back(t);
    return t;
}

TaskHandle_t self() { return tl_self.t ? tl_self.t : adopt("main"); }

void* task_entry(void* p) {
    auto* t = static_cast<TaskHandle_t>(p);
    tl_self.t = t;
    pthread_setname_np(pthread_self(), t->name);
    t->fn(t->arg);
    die("a task function returned");   // as FreeRTOS does: a task must end with vTaskDelete
}

uint64_t cpu_us(pthread_t th) {
    clockid_t c;
    timespec ts{};
    if (pthread_getcpuclockid(th, &c) != 0 || clock_gettime(c, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000u;
}

char s_idle_mark;
const TaskHandle_t s_idle = reinterpret_cast<TaskHandle_t>(&s_idle_mark);   // only ever compared

void fill(TaskHandle_t t, TaskStatus_t* s) {
    *s = {};
    s->xHandle = t;
    s->pcTaskName = t->name;
    s->xTaskNumber = t->number;
    s->eCurrentState = t == tl_self.t ? eRunning : eBlocked;
    s->uxCurrentPriority = s->uxBasePriority = t->prio;
    s->ulRunTimeCounter = (configRUN_TIME_COUNTER_TYPE)cpu_us(t->thread);
    s->usStackHighWaterMark = (configSTACK_DEPTH_TYPE)std::min<size_t>(t->stack, UINT16_MAX);
}

}  // namespace

extern "C" {

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char* const name, const uint32_t stack, void* const arg,
                                   UBaseType_t prio, TaskHandle_t* const out, const BaseType_t) {
    auto* t = new (std::nothrow) tskTaskControlBlock;
    if (!t) return errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
    t->fn = fn;
    t->arg = arg;
    t->prio = prio;
    t->stack = std::max<size_t>(stack, 512 * 1024);
    snprintf(t->name, sizeof t->name, "%s", name ? name : "");
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, t->stack);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    Lock lk(s_tasks_m);              // held over the start: `thread` and *out are set before the task can end
    if (out) *out = t;
    const int e = pthread_create(&t->thread, &a, task_entry, t);
    pthread_attr_destroy(&a);
    if (e) {
        if (out) *out = nullptr;
        delete t;
        return errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
    }
    t->number = s_next_number++;
    s_tasks.push_back(t);
    return pdPASS;
}

BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char* const name, const configSTACK_DEPTH_TYPE stack,
                                           void* const arg, UBaseType_t prio, TaskHandle_t* const out,
                                           const BaseType_t core, UBaseType_t) {
    return xTaskCreatePinnedToCore(fn, name, stack, arg, prio, out, core);
}

TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t fn, const char* const name, const uint32_t stack, void* const arg,
                                           UBaseType_t prio, StackType_t* const, StaticTask_t* const, const BaseType_t core) {
    TaskHandle_t t = nullptr;
    xTaskCreatePinnedToCore(fn, name, stack, arg, prio, &t, core);
    return t;
}

void vTaskDelete(TaskHandle_t t) {
    if (!t || t == tl_self.t) pthread_exit(nullptr);
    Lock lk(s_tasks_m);              // a task on the list is not freed before this lock is
    if (std::find(s_tasks.begin(), s_tasks.end(), t) != s_tasks.end()) pthread_cancel(t->thread);   // ends it where it waits
}
void vTaskDeleteWithCaps(TaskHandle_t t) { vTaskDelete(t); }

void vTaskDelay(const TickType_t ticks) {
    const timespec ts{(time_t)(ticks * portTICK_PERIOD_MS / 1000), (long)(ticks * portTICK_PERIOD_MS % 1000) * 1000000L};
    timespec left = ts;
    while (clock_nanosleep(CLOCK_MONOTONIC, 0, &left, &left) == EINTR) {}
}

BaseType_t xTaskDelayUntil(TickType_t* const prev, const TickType_t step) {
    const TickType_t now = xTaskGetTickCount();
    *prev += step;
    if (*prev <= now) return pdFALSE;
    vTaskDelay(*prev - now);
    return pdTRUE;
}

TickType_t xTaskGetTickCount(void) {
    return (TickType_t)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - s_start).count() / portTICK_PERIOD_MS;
}
TickType_t xTaskGetTickCountFromISR(void) { return xTaskGetTickCount(); }

TaskHandle_t xTaskGetCurrentTaskHandle(void) { return self(); }
char* pcTaskGetName(TaskHandle_t t) { return (t ? t : self())->name; }
UBaseType_t uxTaskPriorityGet(const TaskHandle_t t) { return (t ? t : self())->prio; }
BaseType_t xTaskGetCoreID(TaskHandle_t) { return 0; }
BaseType_t xTaskGetSchedulerState(void) { return taskSCHEDULER_RUNNING; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t) { return (t ? t : self())->stack; }
// Linux has its own idle task. This one's run time is what the hub left of all processors, for the CPU figure of the
// status page (sys_metrics.h): one figure for the whole computer, so there is no second core.
TaskHandle_t xTaskGetIdleTaskHandleForCore(BaseType_t core) { return core == 0 ? s_idle : nullptr; }

void vTaskSuspend(TaskHandle_t t) {
    if (t && t != self()) die("vTaskSuspend of another task is not supported");
    t = self();
    Lock lk(t->m);
    t->suspended = true;
    t->cv.wait(lk, [t] { return !t->suspended; });
}
void vTaskResume(TaskHandle_t t) {
    Lock lk(t->m);
    t->suspended = false;
    t->cv.notify_all();
}

UBaseType_t uxTaskGetNumberOfTasks(void) {
    Lock lk(s_tasks_m);
    return s_tasks.size();
}
UBaseType_t uxTaskGetSystemState(TaskStatus_t* const arr, const UBaseType_t n, configRUN_TIME_COUNTER_TYPE* const total) {
    self();
    Lock lk(s_tasks_m);
    if (total) *total = (configRUN_TIME_COUNTER_TYPE)ulPortGetRunTime();
    if (s_tasks.size() > n) return 0;   // as FreeRTOS: too small an array gets nothing
    for (size_t i = 0; i < s_tasks.size(); i++) fill(s_tasks[i], &arr[i]);
    return s_tasks.size();
}
void vTaskGetInfo(TaskHandle_t t, TaskStatus_t* s, BaseType_t, eTaskState) {
    if (t != s_idle) return fill(t ? t : self(), s);
    *s = {};
    timespec ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    const long cores = std::max(1L, sysconf(_SC_NPROCESSORS_ONLN));
    s->ulRunTimeCounter = (configRUN_TIME_COUNTER_TYPE)(ulPortGetRunTime() - (ts.tv_sec * 1000000L + ts.tv_nsec / 1000) / cores);
}

unsigned long ulPortGetRunTime(void) {   // microseconds since the start: a task's share is its processor time over this
    return (unsigned long)std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - s_start).count();
}

// ── Notifications ────────────────────────────────────────────────────

BaseType_t xTaskGenericNotify(TaskHandle_t t, UBaseType_t, uint32_t v, eNotifyAction act, uint32_t* prev) {
    Lock lk(t->m);
    if (prev) *prev = t->value;
    const bool was = t->pending;
    BaseType_t ok = pdPASS;
    switch (act) {
        case eNoAction: break;
        case eSetBits: t->value |= v; break;
        case eIncrement: t->value++; break;
        case eSetValueWithOverwrite: t->value = v; break;
        case eSetValueWithoutOverwrite: if (was) ok = pdFAIL; else t->value = v; break;
    }
    t->pending = true;
    t->cv.notify_all();
    return ok;
}
BaseType_t xTaskGenericNotifyFromISR(TaskHandle_t t, UBaseType_t i, uint32_t v, eNotifyAction act, uint32_t* prev, BaseType_t* woken) {
    if (woken) *woken = pdFALSE;
    return xTaskGenericNotify(t, i, v, act, prev);
}
void vTaskGenericNotifyGiveFromISR(TaskHandle_t t, UBaseType_t i, BaseType_t* woken) {
    xTaskGenericNotifyFromISR(t, i, 0, eIncrement, nullptr, woken);
}

BaseType_t xTaskGenericNotifyWait(UBaseType_t, uint32_t clear_in, uint32_t clear_out, uint32_t* out, TickType_t ticks) {
    TaskHandle_t t = self();
    Lock lk(t->m);
    if (!t->pending) t->value &= ~clear_in;
    const bool ok = wait(t->cv, lk, ticks, [t] { return t->pending; });
    if (out) *out = t->value;
    if (ok) t->value &= ~clear_out;
    t->pending = false;
    return ok ? pdTRUE : pdFALSE;
}

uint32_t ulTaskGenericNotifyTake(UBaseType_t, BaseType_t clear, TickType_t ticks) {
    TaskHandle_t t = self();
    Lock lk(t->m);
    wait(t->cv, lk, ticks, [t] { return t->value != 0; });
    const uint32_t v = t->value;
    if (v) t->value = clear ? 0 : v - 1;
    t->pending = false;
    return v;
}

BaseType_t xTaskGenericNotifyStateClear(TaskHandle_t t, UBaseType_t) {
    if (!t) t = self();
    Lock lk(t->m);
    const bool was = t->pending;
    t->pending = false;
    return was ? pdPASS : pdFAIL;
}
uint32_t ulTaskGenericNotifyValueClear(TaskHandle_t t, UBaseType_t, uint32_t bits) {
    if (!t) t = self();
    Lock lk(t->m);
    const uint32_t v = t->value;
    t->value &= ~bits;
    return v;
}

// ── Critical sections ────────────────────────────────────────────────
// One lock for all of them, as the headers' portENTER_CRITICAL drops the spinlock it is given. They are a few lines long.

static pthread_mutex_t s_critical = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
void vPortEnterCritical(void) { pthread_mutex_lock(&s_critical); }
void vPortExitCritical(void) { pthread_mutex_unlock(&s_critical); }
void vPortDisableInterrupts(void) { vPortEnterCritical(); }
void vPortEnableInterrupts(void) { vPortExitCritical(); }
BaseType_t xPortSetInterruptMask(void) { vPortEnterCritical(); return 0; }
void vPortClearInterruptMask(BaseType_t) { vPortExitCritical(); }
BaseType_t xPortCheckIfInISR(void) { return pdFALSE; }
void vPortYield(void) { sched_yield(); }
void vPortYieldFromISR(void) {}
void* pvPortMalloc(size_t n) { return malloc(n); }
void vPortFree(void* p) { free(p); }

}  // extern "C"

// ── Queues, semaphores, mutexes ──────────────────────────────────────

struct QueueDefinition {
    std::mutex m;
    std::condition_variable not_empty, not_full;
    size_t len = 0, item = 0, count = 0, head = 0;
    uint8_t* data = nullptr;
    bool mutex = false;                 // mutex or recursive mutex: `count` 1 = free
    TaskHandle_t holder = nullptr;
    unsigned depth = 0;                 // recursive takes
    ~QueueDefinition() { free(data); }
};

static bool take(QueueHandle_t q, void* out, TickType_t ticks, bool peek) {
    TaskHandle_t me = q->mutex ? self() : nullptr;
    Lock lk(q->m);
    if (!wait(q->not_empty, lk, ticks, [q] { return q->count != 0; })) return false;
    if (q->item && out) memcpy(out, q->data + q->head * q->item, q->item);
    if (peek) {
        q->not_empty.notify_one();      // the item stays: another reader may go on
        return true;
    }
    q->head = q->len ? (q->head + 1) % q->len : 0;
    q->count--;
    if (q->mutex) q->holder = me;
    q->not_full.notify_one();
    return true;
}

extern "C" {

QueueHandle_t xQueueGenericCreate(const UBaseType_t len, const UBaseType_t item, const uint8_t type) {
    auto* q = new (std::nothrow) QueueDefinition;
    if (!q) return nullptr;
    q->len = len;
    q->item = item;
    q->mutex = type == queueQUEUE_TYPE_MUTEX || type == queueQUEUE_TYPE_RECURSIVE_MUTEX;
    if (q->mutex) q->count = 1;
    if (len && item && !(q->data = static_cast<uint8_t*>(malloc(len * item)))) {
        delete q;
        return nullptr;
    }
    return whole(q);
}
QueueHandle_t xQueueGenericCreateStatic(const UBaseType_t len, const UBaseType_t item, uint8_t*, StaticQueue_t*, const uint8_t type) {
    return xQueueGenericCreate(len, item, type);
}
QueueHandle_t xQueueCreateMutex(const uint8_t type) { return xQueueGenericCreate(1, 0, type); }
QueueHandle_t xQueueCreateMutexStatic(const uint8_t type, StaticQueue_t*) { return xQueueCreateMutex(type); }
QueueHandle_t xQueueCreateCountingSemaphore(const UBaseType_t max, const UBaseType_t initial) {
    QueueHandle_t q = xQueueGenericCreate(max, 0, queueQUEUE_TYPE_COUNTING_SEMAPHORE);
    if (q) q->count = initial;
    return whole(q);
}
QueueHandle_t xQueueCreateCountingSemaphoreStatic(const UBaseType_t max, const UBaseType_t initial, StaticQueue_t*) {
    return xQueueCreateCountingSemaphore(max, initial);
}
QueueHandle_t xQueueCreateWithCaps(UBaseType_t len, UBaseType_t item, UBaseType_t) {
    return xQueueGenericCreate(len, item, queueQUEUE_TYPE_BASE);
}
SemaphoreHandle_t xSemaphoreCreateGenericWithCaps(UBaseType_t max, UBaseType_t initial, const uint8_t type, UBaseType_t) {
    if (type == queueQUEUE_TYPE_COUNTING_SEMAPHORE) return xQueueCreateCountingSemaphore(max, initial);
    return xQueueGenericCreate(1, 0, type);
}
void vQueueDelete(QueueHandle_t q) { delete q; }
void vQueueDeleteWithCaps(QueueHandle_t q) { delete q; }
void vSemaphoreDeleteWithCaps(SemaphoreHandle_t q) { delete q; }

BaseType_t xQueueGenericSend(QueueHandle_t q, const void* const v, TickType_t ticks, const BaseType_t where) {
    TaskHandle_t me = q->mutex ? self() : nullptr;
    Lock lk(q->m);
    if (q->mutex) {
        if (q->count) return errQUEUE_FULL;                                   // already free
        if (q->holder != me) die("a mutex given by a task that does not hold it");
        q->holder = nullptr;
    } else if (where == queueOVERWRITE) {
        if (q->count == q->len) q->count--;                                   // length 1: the old item is replaced
    } else if (!wait(q->not_full, lk, ticks, [q] { return q->count < q->len; })) {
        return errQUEUE_FULL;
    }
    if (q->item) {
        if (where == queueSEND_TO_FRONT) q->head = (q->head + q->len - 1) % q->len;
        const size_t at = where == queueSEND_TO_FRONT ? q->head : (q->head + q->count) % q->len;
        memcpy(q->data + at * q->item, v, q->item);
    }
    q->count++;
    q->not_empty.notify_one();
    return pdPASS;
}
BaseType_t xQueueGenericSendFromISR(QueueHandle_t q, const void* const v, BaseType_t* const woken, const BaseType_t where) {
    if (woken) *woken = pdFALSE;
    return xQueueGenericSend(q, v, 0, where);
}
BaseType_t xQueueGiveFromISR(QueueHandle_t q, BaseType_t* const woken) {
    return xQueueGenericSendFromISR(q, nullptr, woken, queueSEND_TO_BACK);
}

BaseType_t xQueueReceive(QueueHandle_t q, void* const out, TickType_t ticks) { return take(q, out, ticks, false) ? pdTRUE : pdFALSE; }
BaseType_t xQueuePeek(QueueHandle_t q, void* const out, TickType_t ticks) { return take(q, out, ticks, true) ? pdTRUE : pdFALSE; }
BaseType_t xQueueSemaphoreTake(QueueHandle_t q, TickType_t ticks) { return take(q, nullptr, ticks, false) ? pdTRUE : pdFALSE; }
BaseType_t xQueueReceiveFromISR(QueueHandle_t q, void* const out, BaseType_t* const woken) {
    if (woken) *woken = pdFALSE;
    return take(q, out, 0, false) ? pdTRUE : pdFALSE;
}

BaseType_t xQueueTakeMutexRecursive(QueueHandle_t q, TickType_t ticks) {
    TaskHandle_t me = self();
    {
        Lock lk(q->m);
        if (q->holder == me) { q->depth++; return pdTRUE; }
    }
    if (!take(q, nullptr, ticks, false)) return pdFALSE;
    Lock lk(q->m);
    q->depth = 1;
    return pdTRUE;
}
BaseType_t xQueueGiveMutexRecursive(QueueHandle_t q) {
    TaskHandle_t me = self();
    Lock lk(q->m);
    if (q->holder != me) return pdFALSE;
    if (--q->depth) return pdTRUE;
    q->holder = nullptr;
    q->count++;
    q->not_empty.notify_one();
    return pdTRUE;
}

UBaseType_t uxQueueMessagesWaiting(const QueueHandle_t q) { Lock lk(q->m); return q->count; }
UBaseType_t uxQueueMessagesWaitingFromISR(const QueueHandle_t q) { return uxQueueMessagesWaiting(q); }
UBaseType_t uxQueueSpacesAvailable(const QueueHandle_t q) { Lock lk(q->m); return q->len - q->count; }
TaskHandle_t xQueueGetMutexHolder(QueueHandle_t q) { Lock lk(q->m); return q->holder; }
TaskHandle_t xQueueGetMutexHolderFromISR(QueueHandle_t q) { return xQueueGetMutexHolder(q); }
BaseType_t xQueueGenericReset(QueueHandle_t q, BaseType_t) {
    Lock lk(q->m);
    q->count = q->head = 0;
    q->not_full.notify_all();
    return pdPASS;
}

}  // extern "C"

// ── Event groups ─────────────────────────────────────────────────────

struct EventGroupDef_t {
    std::mutex m;
    std::condition_variable cv;
    EventBits_t bits = 0;
    struct Waiter { EventBits_t want; bool all; bool done; EventBits_t got; };
    std::vector<Waiter*> waiters;
};

extern "C" {

EventGroupHandle_t xEventGroupCreate(void) { return whole(new (std::nothrow) EventGroupDef_t); }
EventGroupHandle_t xEventGroupCreateStatic(StaticEventGroup_t*) { return xEventGroupCreate(); }
EventGroupHandle_t xEventGroupCreateWithCaps(UBaseType_t) { return xEventGroupCreate(); }
void vEventGroupDelete(EventGroupHandle_t e) { delete e; }
void vEventGroupDeleteWithCaps(EventGroupHandle_t e) { delete e; }

EventBits_t xEventGroupSetBits(EventGroupHandle_t e, const EventBits_t bits) {
    Lock lk(e->m);
    e->bits |= bits;
    EventBits_t clear = 0;
    for (auto* w : e->waiters) {        // each waiter sees these bits, then the ones it asked to clear go: as FreeRTOS
        const EventBits_t want = w->want & 0x00FFFFFF;
        if (w->done || (w->all ? (e->bits & want) != want : (e->bits & want) == 0)) continue;
        w->done = true;
        w->got = e->bits;
        if (w->want & 0x01000000) clear |= want;
    }
    e->bits &= ~clear;
    e->cv.notify_all();
    return e->bits;
}
EventBits_t xEventGroupClearBits(EventGroupHandle_t e, const EventBits_t bits) {
    Lock lk(e->m);
    const EventBits_t was = e->bits;
    e->bits &= ~bits;
    return was;
}
EventBits_t xEventGroupGetBitsFromISR(EventGroupHandle_t e) { return xEventGroupClearBits(e, 0); }

EventBits_t xEventGroupWaitBits(EventGroupHandle_t e, const EventBits_t want, const BaseType_t clear, const BaseType_t all, TickType_t ticks) {
    Lock lk(e->m);
    const EventBits_t now = e->bits;
    if (all ? (now & want) == want : (now & want) != 0) {
        if (clear) e->bits &= ~want;
        return now;
    }
    if (!ticks) return now;
    EventGroupDef_t::Waiter w{want | (clear ? 0x01000000u : 0u), all != pdFALSE, false, 0};
    struct Entry {                      // off the list also when the task is cancelled while it waits
        std::vector<EventGroupDef_t::Waiter*>& v;
        EventGroupDef_t::Waiter* w;
        ~Entry() { std::erase(v, w); }
    };
    e->waiters.push_back(&w);
    Entry entry{e->waiters, &w};
    return wait(e->cv, lk, ticks, [&w] { return w.done; }) ? w.got : e->bits;
}

}  // extern "C"

// ── Software timers ──────────────────────────────────────────────────

struct tmrTimerControl {
    char name[configMAX_TASK_NAME_LEN]{};
    TickType_t period = 0;
    bool reload = false, active = false, dead = false;
    void* id = nullptr;
    TimerCallbackFunction_t cb = nullptr;
    Clock::time_point due{};
};

namespace {

struct TimerService {
    std::mutex m;
    std::condition_variable cv;
    std::vector<TimerHandle_t> timers;
    TimerHandle_t running = nullptr;    // its callback runs now: a delete leaves freeing it to the timer task
    struct Call { PendedFunction_t fn; void* a; uint32_t b; };
    std::vector<Call> calls;            // xTimerPendFunctionCall
    TaskHandle_t task = nullptr;
};
TimerService& s_tmr = *new TimerService;

void arm(TimerHandle_t t) {
    t->active = true;
    t->due = Clock::now() + std::chrono::milliseconds(t->period * portTICK_PERIOD_MS);
}

void timer_task(void*) {
    Lock lk(s_tmr.m);
    for (;;) {
        if (!s_tmr.calls.empty()) {
            const auto c = s_tmr.calls.front();
            s_tmr.calls.erase(s_tmr.calls.begin());
            lk.unlock();
            c.fn(c.a, c.b);
            lk.lock();
            continue;
        }
        TimerHandle_t next = nullptr;
        for (auto* t : s_tmr.timers)
            if (t->active && (!next || t->due < next->due)) next = t;
        if (!next) { s_tmr.cv.wait(lk); continue; }
        if (Clock::now() < next->due) { s_tmr.cv.wait_until(lk, next->due); continue; }
        if (next->reload) next->due += std::chrono::milliseconds(next->period * portTICK_PERIOD_MS);
        else next->active = false;
        s_tmr.running = next;
        lk.unlock();
        next->cb(next);
        lk.lock();
        s_tmr.running = nullptr;
        if (next->dead) delete next;
    }
}

void start_timer_task() {   // s_tmr.m held
    if (!s_tmr.task) xTaskCreatePinnedToCore(timer_task, "Tmr Svc", 0, nullptr, 1, &s_tmr.task, 0);
}

}  // namespace

extern "C" {

TimerHandle_t xTimerCreate(const char* const name, const TickType_t period, const BaseType_t reload, void* const id, TimerCallbackFunction_t cb) {
    auto* t = new (std::nothrow) tmrTimerControl;
    if (!t) return nullptr;
    snprintf(t->name, sizeof t->name, "%s", name ? name : "");
    t->period = period;
    t->reload = reload != pdFALSE;
    t->id = id;
    t->cb = cb;
    Lock lk(s_tmr.m);
    start_timer_task();
    s_tmr.timers.push_back(t);
    return t;
}
TimerHandle_t xTimerCreateStatic(const char* const name, const TickType_t period, const BaseType_t reload, void* const id,
                                 TimerCallbackFunction_t cb, StaticTimer_t*) {
    return xTimerCreate(name, period, reload, id, cb);
}

BaseType_t xTimerGenericCommand(TimerHandle_t t, const BaseType_t cmd, const TickType_t value, BaseType_t* const woken, const TickType_t) {
    if (woken) *woken = pdFALSE;
    Lock lk(s_tmr.m);
    switch (cmd) {
        case tmrCOMMAND_START: case tmrCOMMAND_RESET: case tmrCOMMAND_START_DONT_TRACE:
        case tmrCOMMAND_START_FROM_ISR: case tmrCOMMAND_RESET_FROM_ISR: arm(t); break;
        case tmrCOMMAND_STOP: case tmrCOMMAND_STOP_FROM_ISR: t->active = false; break;
        case tmrCOMMAND_CHANGE_PERIOD: case tmrCOMMAND_CHANGE_PERIOD_FROM_ISR: t->period = value; arm(t); break;
        case tmrCOMMAND_DELETE:
            std::erase(s_tmr.timers, t);
            if (s_tmr.running == t) t->dead = true;
            else delete t;
            break;
        default: return pdFAIL;
    }
    s_tmr.cv.notify_all();
    return pdPASS;
}

BaseType_t xTimerPendFunctionCall(PendedFunction_t fn, void* a, uint32_t b, TickType_t) {
    Lock lk(s_tmr.m);
    start_timer_task();
    s_tmr.calls.push_back({fn, a, b});
    s_tmr.cv.notify_all();
    return pdPASS;
}

BaseType_t xTimerIsTimerActive(TimerHandle_t t) { Lock lk(s_tmr.m); return t->active ? pdTRUE : pdFALSE; }
void* pvTimerGetTimerID(const TimerHandle_t t) { Lock lk(s_tmr.m); return t->id; }
void vTimerSetTimerID(TimerHandle_t t, void* id) { Lock lk(s_tmr.m); t->id = id; }
void vTimerSetReloadMode(TimerHandle_t t, const BaseType_t reload) { Lock lk(s_tmr.m); t->reload = reload != pdFALSE; }
const char* pcTimerGetName(TimerHandle_t t) { return t->name; }
TickType_t xTimerGetPeriod(TimerHandle_t t) { Lock lk(s_tmr.m); return t->period; }

}  // extern "C"
