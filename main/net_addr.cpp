// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "net_addr.h"

#include <atomic>
#include <cstring>
#include <mutex>

#include "esp_log.h"
#include "eth.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"

namespace {

constexpr const char* TAG = "net_addr";

std::mutex            s_mu;   // s_core, s_task; never held over a flash or network call
NetAddrCore           s_core;
bool                  s_task = false;
std::atomic<uint32_t> s_waits_for{0};   // looked at by every signed-in request, 0 nearly always

struct Text { char s[16]; };
Text text(uint32_t ip) {
    Text t{};
    if (ip) inet_ntop(AF_INET, &ip, t.s, sizeof(t.s));
    return t;
}

NetAddr load() {
    NetAddr a;
    nvs_handle_t h;
    if (nvs_open(TAG, NVS_READONLY, &h) != ESP_OK) return {};
    size_t len = sizeof(a);
    char err[128];
    const bool ok = nvs_get_blob(h, "cfg", &a, &len) == ESP_OK && len == sizeof(a) && net_addr_ok(a, err, sizeof(err));
    nvs_close(h);
    return ok ? a : NetAddr{};
}

bool store(const NetAddr& a) {
    nvs_handle_t h;
    if (nvs_open(TAG, NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = nvs_set_blob(h, "cfg", &a, sizeof(a)) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

// Runs only while there is something to watch: a hub with an address from its router has no such task.
void net_addr_task(void*) {
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        const bool link = eth_link_up();
        uint32_t gw;
        bool     from_router;
        {
            std::lock_guard<std::mutex> l(s_mu);
            gw          = s_core.asks_gateway() ? s_core.on.gw : 0;
            from_router = !s_core.on.ip;
        }
        const bool    answers = link && gw && eth_host_answers(gw);
        const NetAddr lease   = from_router ? eth_address() : NetAddr{};
        NetAddrCore::Do   d;
        NetAddrCore::Note note;
        NetAddr on, saved;
        bool done;
        {
            std::lock_guard<std::mutex> l(s_mu);
            d     = s_core.tick(link, answers, lease);
            on    = s_core.on;
            saved = s_core.saved;
            note  = s_core.note;
            done  = !d.save && s_core.idle();
            if (done) s_task = false;
            s_waits_for = s_core.waits_for();
        }
        if (d.use) {
            ESP_LOGW(TAG, "address %s%s", on.ip ? text(on.ip).s : "from the router",
                     note == NetAddrCore::Note::NONE ? "" : " (the one asked for did not work)");
            eth_use(on);
        }
        if (d.save) {
            ESP_LOGI(TAG, "kept: %s", saved.ip ? text(saved.ip).s : "from the router");
            if (!store(saved)) {
                ESP_LOGE(TAG, "not stored: it lasts until the next restart");
                std::lock_guard<std::mutex> l(s_mu);
                s_core.note = NetAddrCore::Note::NOT_STORED;
            }
        }
        if (done) vTaskDelete(nullptr);
    }
}

// 6 KB like the other tasks that commit NVS, in internal RAM for the same reason.
void start_task_locked() {
    if (s_task || s_core.idle()) return;
    s_task = xTaskCreate(net_addr_task, "net_addr", 6144, nullptr, 2, nullptr) == pdPASS;
    if (!s_task) ESP_LOGE(TAG, "task not started: the address does not change");
}

void put(JsonObject o, const NetAddr& a) {
    o["mode"] = a.ip ? "fixed" : "dhcp";
    if (!a.ip) return;
    // Copied: a char[N] would be kept by pointer.
    o["ip"]      = static_cast<const char*>(text(a.ip).s);
    o["netmask"] = static_cast<const char*>(text(a.mask).s);
    o["gateway"] = static_cast<const char*>(text(a.gw).s);
    o["dns"]     = static_cast<const char*>(text(a.dns).s);
}

}  // namespace

void net_addr_boot() {
    const NetAddr a = load();
    if (!a.ip) return;
    std::lock_guard<std::mutex> l(s_mu);
    s_core.start(a);
    eth_use(a);
    ESP_LOGI(TAG, "fixed address %s", text(a.ip).s);
    start_task_locked();
}

bool net_addr_differs(const NetAddr& next) {
    std::lock_guard<std::mutex> l(s_mu);
    return !(next == s_core.saved && next == s_core.on);
}

void net_addr_set(const NetAddr& next) {
    std::lock_guard<std::mutex> l(s_mu);
    s_core.set(next);
    s_waits_for = 0;
    start_task_locked();
}

void net_addr_signed_in(int fd) {
    if (!s_waits_for) return;
    sockaddr_in6 sa{};
    socklen_t len = sizeof(sa);
    if (fd < 0 || getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &len) != 0) return;
    uint32_t ip = 0;
    if (sa.sin6_family == AF_INET) ip = reinterpret_cast<const sockaddr_in*>(&sa)->sin_addr.s_addr;
    else if (IN6_IS_ADDR_V4MAPPED(&sa.sin6_addr)) std::memcpy(&ip, &sa.sin6_addr.s6_addr[12], sizeof(ip));
    std::lock_guard<std::mutex> l(s_mu);
    s_core.seen(ip);
}

void net_addr_state(JsonObject out) {
    static constexpr const char* kNotes[] = {"", "not_opened", "no_gateway", "no_lease", "moved", "not_stored"};
    NetAddrCore c;
    {
        std::lock_guard<std::mutex> l(s_mu);
        c = s_core;
    }
    put(out, c.saved);
    const NetAddr now = eth_address();
    JsonObject n = out["now"].to<JsonObject>();
    put(n, now);
    n["mode"] = c.on.ip ? "fixed" : "dhcp";
    if (const int left = c.trial_left()) {
        put(out["trial"].to<JsonObject>(), c.on);
        out["trial"]["left"] = left;
    }
    out["note"] = kNotes[static_cast<uint8_t>(c.note)];
}
