// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// esp_timer over the software timers of components/freertos: a millisecond is fine enough here.
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"
#include <algorithm>
#include <chrono>
#include <new>

struct esp_timer {
    TimerHandle_t t;
    esp_timer_cb_t cb;
    void* arg;
};

static TickType_t ticks(uint64_t us) { return std::max<TickType_t>(1, (TickType_t)((us + 999) / 1000 / portTICK_PERIOD_MS)); }

static esp_err_t start(esp_timer_handle_t h, uint64_t us, bool repeat) {
    if (!h) return ESP_ERR_INVALID_ARG;
    if (xTimerIsTimerActive(h->t)) return ESP_ERR_INVALID_STATE;
    vTimerSetReloadMode(h->t, repeat);
    xTimerChangePeriod(h->t, ticks(us), 0);   // starts it as well
    return ESP_OK;
}

extern "C" {

int64_t esp_timer_get_time(void) {
    static const auto t0 = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
}

esp_err_t esp_timer_create(const esp_timer_create_args_t* a, esp_timer_handle_t* out) {
    if (!a || !a->callback || !out) return ESP_ERR_INVALID_ARG;
    auto* h = new (std::nothrow) esp_timer{nullptr, a->callback, a->arg};
    if (!h) return ESP_ERR_NO_MEM;
    h->t = xTimerCreate(a->name ? a->name : "esp_timer", 1, pdFALSE, h, [](TimerHandle_t t) {
        const auto* e = static_cast<esp_timer*>(pvTimerGetTimerID(t));
        e->cb(e->arg);
    });
    if (!h->t) { delete h; return ESP_ERR_NO_MEM; }
    *out = h;
    return ESP_OK;
}
esp_err_t esp_timer_start_once(esp_timer_handle_t h, uint64_t us) { return start(h, us, false); }
esp_err_t esp_timer_start_periodic(esp_timer_handle_t h, uint64_t us) { return start(h, us, true); }
esp_err_t esp_timer_restart(esp_timer_handle_t h, uint64_t us) {
    if (!h) return ESP_ERR_INVALID_ARG;
    if (!xTimerIsTimerActive(h->t)) return ESP_ERR_INVALID_STATE;
    xTimerChangePeriod(h->t, ticks(us), 0);
    return ESP_OK;
}
esp_err_t esp_timer_stop(esp_timer_handle_t h) {
    if (!h) return ESP_ERR_INVALID_ARG;
    if (!xTimerIsTimerActive(h->t)) return ESP_ERR_INVALID_STATE;
    xTimerStop(h->t, 0);
    return ESP_OK;
}
esp_err_t esp_timer_delete(esp_timer_handle_t h) {
    if (!h) return ESP_ERR_INVALID_ARG;
    if (xTimerIsTimerActive(h->t)) return ESP_ERR_INVALID_STATE;
    xTimerDelete(h->t, 0);
    xTimerPendFunctionCall([](void* p, uint32_t) { delete static_cast<esp_timer*>(p); }, h, 0, 0);   // after a callback that still runs
    return ESP_OK;
}
bool esp_timer_is_active(esp_timer_handle_t h) { return h && xTimerIsTimerActive(h->t); }

}  // extern "C"
