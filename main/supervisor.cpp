// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// supervisor.cpp -- see supervisor.h.
#include "supervisor.h"

#include <atomic>

#include "esp_attr.h"   // __NOINIT_ATTR
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "esp_zigbee_backend.h"
#include "event_bus.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "supervisor_rule.h"
#include "sys_state.h"
#include "zhac_task.h"

static const char* TAG = "supervisor";

namespace {

namespace rule = supervisor_rule;
constexpr uint32_t kTickMs    = 5000;                 // also feeds the task watchdog (10 s)
constexpr uint32_t kProbeEvery = 6;                   // web-server probe every 30 s

httpd_handle_t         s_hd = nullptr;
std::atomic<int64_t>   s_httpd_seen_us{0};   // last time a queued probe ran on the httpd task
__NOINIT_ATTR uint32_t s_magic;
__NOINIT_ATTR uint32_t s_restarts;           // this supervisor's restarts in a row (supervisor_rule.h)
bool                   s_gave_up = false;

// Not a planned restart: the next boot reports an unexpected end, and this line
// survives in the log ring. A shutdown handler blocked on a lock the stalled
// task holds is caught by the task watchdog (this task is subscribed).
// After rule::kMaxRestarts in a row the hub keeps running instead and says why (review 2026-12-16 R15).
void stalled(const char* what) {
    if (!rule::may_restart(s_restarts)) {
        if (s_gave_up) return;
        s_gave_up = true;
        ESP_LOGE(TAG, "%s has not answered for %d s, after %u restarts in a row for a stall: not restarting again",
                 what, static_cast<int>(rule::kStallUs / 1000000), static_cast<unsigned>(s_restarts));
        sys_note_start_failure("supervisor: a stall came back after 3 restarts; the hub no longer restarts for it");
        return;
    }
    s_restarts++;
    ESP_LOGE(TAG, "%s has not answered for %d s -- restarting the hub (%u of %u in a row)", what,
             static_cast<int>(rule::kStallUs / 1000000), static_cast<unsigned>(s_restarts),
             static_cast<unsigned>(rule::kMaxRestarts));
    vTaskDelay(pdMS_TO_TICKS(200));   // let the line reach the log
    esp_restart();
}

void task_supervisor(void*) {
    esp_task_wdt_add(nullptr);
    s_httpd_seen_us.store(esp_timer_get_time());
    uint32_t rounds = 0;
    int64_t  pump_seen = 0;   // when the event pump's round count last moved; 0 while it has not run
    int64_t  last = esp_timer_get_time();
    for (uint32_t tick = 0;; tick++) {
        vTaskDelay(pdMS_TO_TICKS(kTickMs));
        esp_task_wdt_reset();
        const int64_t now = esp_timer_get_time();
        const bool paused = rule::paused(last, now);
        last = now;
        if (paused) {   // what was heard before it says nothing: from now on again
            s_httpd_seen_us.store(now);
            if (pump_seen) pump_seen = now;
            continue;
        }
        if (s_hd && tick % kProbeEvery == 0) {
            httpd_queue_work(s_hd, [](void*) { s_httpd_seen_us.store(esp_timer_get_time()); }, nullptr);
        }
        if (s_hd && rule::stalled(s_httpd_seen_us.load(), now)) stalled("the web server task");
        // 0 while the radio is not running (radio-less boot, no backend): nothing to watch.
        if (rule::stalled(esp_zigbee_backend_heartbeat_us(), now)) stalled("the Zigbee stack");
        // The pump runs every handler of rules, alarm, timers and browsers: one that never returns stops them all.
        if (const uint32_t r = event_bus_pump_rounds(); r != rounds) {
            rounds = r;
            pump_seen = now;
        }
        if (rule::stalled(pump_seen, now)) stalled("the event pump");
        // A boot that ran 10 minutes with every watched part answering ends the run (final review #5).
        int64_t longest = 0;
        for (const int64_t seen : {s_hd ? s_httpd_seen_us.load() : 0, esp_zigbee_backend_heartbeat_us(), pump_seen})
            if (seen && now - seen > longest) longest = now - seen;
        if (s_restarts && !s_gave_up && rule::run_over(now, longest)) s_restarts = 0;
    }
}

}  // namespace

void supervisor_start(httpd_handle_t hd) {
    static bool started = false;
    if (started) return;
    started = true;
    s_hd = hd;
    const esp_reset_reason_t why = esp_reset_reason();   // a power-on or a dip clears the count (final review #6)
    s_restarts = rule::count_at_boot(s_magic, s_restarts, why == ESP_RST_POWERON || why == ESP_RST_BROWNOUT);
    s_magic = rule::kMagic;
    if (s_restarts) ESP_LOGW(TAG, "started after %u restart(s) in a row for a stall", static_cast<unsigned>(s_restarts));
    // 4 KB: esp_restart() runs the store flush handlers on this stack.
    if (zhac_task_create(task_supervisor, "TaskSupervisor", 4096, nullptr, 1, nullptr) != pdPASS)
        ESP_LOGE(TAG, "supervisor task not started");
}
