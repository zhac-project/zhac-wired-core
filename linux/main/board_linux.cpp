// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// What a board has and a computer does not: LED, button, pins, sound chip, image slots, watchdog.
#include "ArduinoJson.h"
#include "esp_core_dump.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hub_random.h"
#include "kept.h"
#include "ota_update.h"
#include "pair_button.h"
#include "status_led.h"
#include "storage.h"
#include "user_io.h"
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <unistd.h>
#include <vector>

// hub_random.h: the kernel's generator.
bool hub_random_ok() { return true; }
void hub_random_free_adc() {}

// status_led.h, pair_button.h
void status_led_start() {}
bool status_led_present() { return false; }
void status_led_attention(StatusLedAttn, uint32_t) {}
bool pair_button_present() { return false; }
bool pair_button_watch(bool) { return false; }

// user_io.h: no pins yet.
static bool none(char* err, size_t cap) {
    snprintf(err, cap, "this hub has no pins");
    return false;
}
void user_io_early_init() {}
void user_io_attach_device() {}
void user_io_start() {}
bool user_io_apply(const UserIoConfig& c, char* err, size_t cap) { return c.count == 0 || none(err, cap); }
const UserIoCaps& user_io_caps() { static const UserIoCaps c{}; return c; }
bool user_io_adc_in_mv() { return false; }
void user_io_snapshot(UserIoState* out) { *out = {}; }
bool user_io_write(const char*, UserIoMode, double, char* err, size_t cap) { return none(err, cap); }
int  user_io_toggle(const char*, char* err, size_t cap) { none(err, cap); return -1; }
bool user_io_read(const char*, int32_t*, int32_t*, char* err, size_t cap) { return none(err, cap); }
bool user_io_strip(const char*, const uint32_t*, size_t, char* err, size_t cap) { return none(err, cap); }
bool user_io_strip_fill(const char*, uint32_t, char* err, size_t cap) { return none(err, cap); }

// ota_update.h: the program is replaced by the package, the container image or the system, not by the hub itself.
static std::mutex s_slot_m;
static bool s_slot;
void ota_update_init() {}
bool ota_update_boot_guard() { return false; }
bool ota_update_safe_mode() { return false; }
bool ota_update_image_settled() { return true; }
const char* ota_update_state() { return "valid"; }
const char* ota_update_rollback_reason() { return nullptr; }
bool ota_update_store_unconfirmed() { return false; }
bool ota_update_rolled_back() { return false; }
bool ota_update_start(const char*, bool, const char** err) { *err = "updated_by_system"; return false; }
bool ota_update_slot_claim() { std::lock_guard<std::mutex> l(s_slot_m); return s_slot ? false : (s_slot = true); }
void ota_update_slot_release() { std::lock_guard<std::mutex> l(s_slot_m); s_slot = false; }

// Restart: the shutdown handlers write what is pending, then the service manager starts the program again. A minute for
// that: one of them may wait for a part that hangs.
void end_in_a_minute() {
    signal(SIGALRM, [](int) { _exit(75); });
    alarm(60);
}
static std::mutex s_handlers_m;
static std::vector<shutdown_handler_t>& s_handlers = *new std::vector<shutdown_handler_t>;
[[noreturn]] void hub_shutdown(int code) {
    end_in_a_minute();
    static std::mutex once;   // "Restart hub" and SIGTERM together: the second waits for the end the first one makes
    once.lock();
    std::vector<shutdown_handler_t> run;
    {
        std::lock_guard<std::mutex> l(s_handlers_m);
        run.swap(s_handlers);
    }
    for (auto it = run.rbegin(); it != run.rend(); ++it) (*it)();
    storage_save();
    syncfs(open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));   // what a script or the log of the hub has open
    fflush(stdout);
    _exit(code);
}
static std::atomic<size_t> s_mem_low{SIZE_MAX};
extern "C" {
esp_err_t esp_register_shutdown_handler(shutdown_handler_t h) {
    std::lock_guard<std::mutex> l(s_handlers_m);
    s_handlers.push_back(h);
    return ESP_OK;
}
void esp_restart(void) {   // 75 = "start me again" (the unit, run.sh and Docker do)
    kept_write(ESP_RST_SW);
    hub_shutdown(75);
}

// Shown on the status page: the computer's memory in place of the chip's. The callers keep 32 bits: 4 GB is the most shown.
static uint64_t meminfo(const char* fmt) {
    unsigned long kb = 0;
    char line[96];
    if (FILE* f = fopen("/proc/meminfo", "re")) {
        while (!kb && fgets(line, sizeof line, f)) sscanf(line, fmt, &kb);
        fclose(f);
    }
    return uint64_t{kb} * 1024;
}
static size_t shown(uint64_t bytes) { return std::min<uint64_t>(bytes, UINT32_MAX); }
bool esp_psram_is_initialized(void) { return true; }
size_t esp_psram_get_size(void) { return shown(meminfo("MemTotal: %lu")); }
uint32_t __wrap_esp_log_timestamp(void) { return esp_timer_get_time() / 1000; }   // IDF counts from the computer's start
size_t __wrap_heap_caps_get_free_size(uint32_t) {
    const size_t now = shown(meminfo("MemAvailable: %lu"));
    for (size_t low = s_mem_low; now < low && !s_mem_low.compare_exchange_weak(low, now);) {}
    return now;
}
size_t __wrap_heap_caps_get_minimum_free_size(uint32_t caps) { __wrap_heap_caps_get_free_size(caps); return s_mem_low; }
size_t __wrap_heap_caps_get_largest_free_block(uint32_t caps) { return __wrap_heap_caps_get_free_size(caps); }
esp_err_t esp_flash_get_size(esp_flash_t*, uint32_t* out) { *out = 0; return ESP_OK; }
esp_err_t esp_flash_read(esp_flash_t*, void*, uint32_t, uint32_t) { return ESP_ERR_NOT_SUPPORTED; }

// The chip's task watchdog: the main thread looks every ten seconds (zhacd.cpp). Three minutes, where a board has ten
// seconds: a card can take long to write. Looks are counted, not time: a hub that was paused is not one that hangs.
static std::mutex s_wdt_m;
static std::map<TaskHandle_t, int> s_wdt;   // looks since each was heard last
esp_err_t esp_task_wdt_add(TaskHandle_t t) {
    std::lock_guard<std::mutex> l(s_wdt_m);
    s_wdt[t ? t : xTaskGetCurrentTaskHandle()] = 0;
    return ESP_OK;
}
esp_err_t esp_task_wdt_reset(void) {
    std::lock_guard<std::mutex> l(s_wdt_m);
    const auto it = s_wdt.find(xTaskGetCurrentTaskHandle());
    if (it == s_wdt.end()) return ESP_ERR_NOT_FOUND;   // never added: not watched
    it->second = 0;
    return ESP_OK;
}

// Crashes belong to systemd-coredump.
esp_err_t esp_core_dump_image_check(void) { return ESP_ERR_NOT_FOUND; }
esp_err_t esp_core_dump_image_get(size_t*, size_t*) { return ESP_ERR_NOT_FOUND; }
esp_err_t esp_core_dump_image_erase(void) { return ESP_OK; }
esp_err_t esp_core_dump_get_summary(esp_core_dump_summary_t*) { return ESP_ERR_NOT_FOUND; }
esp_err_t esp_core_dump_get_panic_reason(char*, size_t) { return ESP_ERR_NOT_FOUND; }
}

const char* silent_task() {
    std::lock_guard<std::mutex> l(s_wdt_m);
    for (auto& [task, looks] : s_wdt)
        if (++looks > 18) return pcTaskGetName(task);
    return nullptr;
}

void linux_memory(JsonObject d) {
    long pages = 0;
    if (FILE* f = fopen("/proc/self/statm", "re")) {
        if (fscanf(f, "%*d %ld", &pages) != 1) pages = 0;
        fclose(f);
    }
    d["hub_mem"]   = pages * sysconf(_SC_PAGE_SIZE);
    d["mem_free"]  = meminfo("MemAvailable: %lu");
    d["mem_total"] = meminfo("MemTotal: %lu");
}
