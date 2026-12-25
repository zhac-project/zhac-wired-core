// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_interview.cpp's interview task and what fills its queue (announces, frames of unidentified devices), cut out
// at build time (see CMakeLists.txt) against a fake queue, pool and radio. A device that announces itself while its
// last attempt runs is interviewed again, at its new address; an old device nobody could identify does not push a new
// pairing aside.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <vector>

#include "zap_common.h"
#include "../../esp_zb_iv_requeue.h"

// ── ESP-IDF and FreeRTOS, as far as the slices use them ─────────────────────
#define pdTRUE 1
using BaseType_t = int;
#define portMAX_DELAY 0xFFFFFFFFu
#define pdMS_TO_TICKS(ms) (ms)
static const char* TAG = "esp_zb_iv";
__attribute__((format(printf, 2, 3))) static void log_line(const char*, const char*, ...) {}
#define ESP_LOGW(tag, ...) log_line(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) log_line(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) log_line(tag, __VA_ARGS__)
static int64_t g_now_us = 1000 * 1000000LL;
static int64_t esp_timer_get_time() { return g_now_us; }

#include "interview_types.inc"   // JoinReq, IvSeen, the last-attempt flag

constexpr int      kMaxAttempts  = 10;
constexpr uint32_t kRetryDelayMs = 30000;
using QueueHandle_t = std::deque<JoinReq>*;
struct Idle {};   // the task waits on an empty queue: the end of a run
constexpr size_t kQueueLen = 16;
static std::deque<JoinReq> g_q;
static QueueHandle_t s_join_q = &g_q;
static int xQueueReceive(QueueHandle_t q, JoinReq* r, uint32_t) {
    if (q->empty()) throw Idle{};
    *r = q->front();
    q->pop_front();
    return pdTRUE;
}
static int xQueueSend(QueueHandle_t q, const JoinReq* r, uint32_t) { return q->size() < kQueueLen ? q->push_back(*r), 1 : 0; }
static int xQueueSendToFront(QueueHandle_t q, const JoinReq* r, uint32_t) { return q->size() < kQueueLen ? q->push_front(*r), 1 : 0; }
static size_t uxQueueMessagesWaiting(QueueHandle_t q) { return q->size(); }
static size_t uxQueueSpacesAvailable(QueueHandle_t q) { return kQueueLen - q->size(); }
using SemaphoreHandle_t = int*;
static int s_wake_dummy;
static SemaphoreHandle_t s_wake_sem = &s_wake_dummy;
static std::function<void()> g_in_wait;   // what happens in the 30 s between two attempts
static int xSemaphoreTake(SemaphoreHandle_t, uint32_t ms) { if (ms && g_in_wait) g_in_wait(); return 0; }
static void xSemaphoreGive(SemaphoreHandle_t) {}
enum class EventType { DEVICE_JOIN };
struct Event { EventType type; uint8_t data[8]; };
static int g_joins = 0;
static void event_bus_publish(const Event&) { g_joins++; }

// ── The pool and the radio ──────────────────────────────────────────────────
static std::map<uint64_t, ZapDevice> g_pool;
static bool zigbee_pool_with_device(uint64_t ieee, void (*fn)(ZapDevice*, void*), void* ctx) {
    const auto it = g_pool.find(ieee);
    return it != g_pool.end() && (fn(&it->second, ctx), true);
}
static bool zigbee_pool_snapshot(uint64_t ieee, ZapDevice* out) {
    const auto it = g_pool.find(ieee);
    return it != g_pool.end() && (*out = it->second, true);
}
static bool pool_upsert(uint64_t ieee, uint16_t nwk) { g_pool[ieee].ieee_addr = ieee; g_pool[ieee].nwk_addr = nwk; return true; }
static bool forgotten(const JoinReq&) { return false; }
static std::atomic<uint32_t> s_join_seq{0};
static volatile uint64_t s_active_ieee = 0;
static volatile bool     s_preempt = false;
static IvRequeue s_requeue;
static bool      s_requeue_full_said = false;
struct Call { uint64_t ieee; uint16_t nwk; };
static std::vector<Call> g_calls;
static std::function<bool(int n)> g_interview;   // the n-th attempt since reset (1..): true = identified
static bool do_interview(uint64_t ieee, uint16_t nwk) {
    g_calls.push_back({ieee, nwk});
    const bool ok = g_interview && g_interview(static_cast<int>(g_calls.size()));
    g_pool[ieee].interview_state = static_cast<uint8_t>(ok ? InterviewState::IDENTITY_READY : InterviewState::IDENTITY_PENDING);
    return ok;
}

void zb_interview_enqueue(uint64_t ieee, uint16_t nwk, bool front);
#include "interview_task.inc"

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}
static void reset() {
    g_q.clear();
    g_calls.clear();
    g_pool.clear();
    g_interview = nullptr;
    g_in_wait = nullptr;
    g_joins = 0;
    s_active_ieee = 0;
    s_requeue = IvRequeue{};
}
static void add(uint64_t ieee, uint16_t nwk, InterviewState iv) {
    pool_upsert(ieee, nwk);
    g_pool[ieee].interview_state = static_cast<uint8_t>(iv);
}
// zb_interview_on_announce for a device without identity: the pool has its new address first.
static void announce(uint64_t ieee, uint16_t nwk) {
    if (g_pool.count(ieee)) g_pool[ieee].nwk_addr = nwk;
    wake_if_active(ieee);
    zb_interview_enqueue(ieee, nwk, true);
}
static void run() { try { task_interview(nullptr); } catch (const Idle&) {} }
static bool all_at(size_t from, uint16_t nwk) {
    for (size_t i = from; i < g_calls.size(); i++) if (g_calls[i].nwk != nwk) return false;
    return true;
}

int main() {
    constexpr uint64_t OLD = 0x00158d0000000001ull, NEW = 0x00158d0000000002ull;

    // A frame gives a device that slept through its interview one attempt; it is paired again meanwhile.
    reset();
    add(OLD, 0x1111, InterviewState::IDENTITY_PENDING);
    zb_interview_note_traffic(OLD);
    run();
    expect("a frame of an unidentified device: one attempt, no news", g_calls.size() == 1 && g_joins == 0);
    reset();
    add(OLD, 0x1111, InterviewState::IDENTITY_PENDING);
    bool cut = false;
    g_interview = [&](int n) {
        if (n == 1) { for (int i = 0; i < 3; i++) announce(OLD, 0x2222); cut = s_preempt; }   // devices announce in bursts
        return false;
    };
    zb_interview_note_traffic(OLD);
    run();
    expect("announced during that attempt: interviewed again, all ten attempts, once", g_calls.size() == 1 + kMaxAttempts);
    expect("  at its new address", all_at(1, 0x2222));
    expect("  and the stale attempt was cut short", cut);

    // The same for the tenth attempt of an ordinary interview.
    reset();
    g_interview = [&](int n) { if (n == kMaxAttempts) { announce(NEW, 0x2222); announce(NEW, 0x2222); } return n == kMaxAttempts + 1; };
    announce(NEW, 0x1111);
    run();
    expect("announced during the tenth attempt: interviewed again, at its new address",
           g_calls.size() == kMaxAttempts + 1 && all_at(kMaxAttempts, 0x2222));

    // Before it, the attempts that follow take the new address: no second interview.
    reset();
    g_interview = [&](int n) { if (n < kMaxAttempts) announce(NEW, 0x1111 + n); return false; };
    announce(NEW, 0x1111);
    run();
    expect("announced during earlier attempts: no second interview", g_calls.size() == kMaxAttempts && g_joins == 1);
    reset();
    int waits = 0;
    g_in_wait = [&] { if (++waits == kMaxAttempts - 1) announce(NEW, 0x2222); };
    announce(NEW, 0x1111);
    run();
    expect("announced just before the tenth attempt: that one is at the new address",
           g_calls.size() == kMaxAttempts && g_calls.back().nwk == 0x2222);

    // Old unidentified devices keep talking while a new one is being paired.
    reset();
    add(OLD, 0x1111, InterviewState::IDENTITY_PENDING);
    g_interview = [&](int n) { zb_interview_note_traffic(OLD); return n == 3; };
    announce(NEW, 0x2222);
    zb_interview_note_traffic(OLD);
    run();
    bool only_new = true;
    for (const Call& c : g_calls) only_new = only_new && c.ieee == NEW;
    expect("an old unidentified device's frames do not push a new pairing aside", only_new && g_calls.size() == 3);
    g_interview = nullptr;
    zb_interview_note_traffic(OLD);
    run();
    expect("  its next frame after that gets its attempt", g_calls.size() == 4 && g_calls.back().ieee == OLD);

    // An imported device that was never interviewed keeps its place: it is queued behind.
    reset();
    add(OLD, 0x1111, InterviewState::NONE);
    g_interview = [&](int n) { if (n == 1) zb_interview_note_traffic(OLD); return true; };
    announce(NEW, 0x2222);
    run();
    expect("a never-interviewed device is queued behind the running one", g_calls.size() == 2 && g_calls.back().ieee == OLD);

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\ninterview task OK\n", g_fail);
    return g_fail;
}
