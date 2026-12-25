// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_groups.cpp's membership query, cut out at build time (see CMakeLists.txt), against stubs of the stack's lock
// and send. The frame leaves with the lock free: esp_zb_af_send sleeps up to 4 s while the stack's buffers are spent,
// and the stack needs the lock to free them.
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../../esp_zb_zcl_frame.h"

struct Sem { int count; };
using SemaphoreHandle_t = Sem*;
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
static SemaphoreHandle_t xSemaphoreCreateBinary() { static Sem s{0}; return &s; }
static SemaphoreHandle_t xSemaphoreCreateMutex() { static Sem s{1}; return &s; }
static int  xSemaphoreTake(SemaphoreHandle_t s, uint32_t) { return s->count ? s->count--, 1 : 0; }
static void xSemaphoreGive(SemaphoreHandle_t s) { s->count = 1; }
static const char* TAG = "esp_zb_grp";
__attribute__((format(printf, 2, 3))) static void log_line(const char*, const char*, ...) {}
#define ESP_LOGW(tag, ...) log_line(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) log_line(tag, __VA_ARGS__)
namespace zb_lock {
static int  g_held = 0;
static bool g_ok = true;   // false: the stack's lock could not be taken
struct Guard {
    Guard() { g_held++; }
    ~Guard() { g_held--; }
    explicit operator bool() const { return g_ok; }
};
}  // namespace zb_lock
static uint8_t zcl_seq_next() { static uint8_t s = 40; return ++s; }

bool zb_groups_feed_zcl(uint16_t nwk, uint16_t cluster_id, uint8_t src_ep, const uint8_t* zcl, uint8_t zcl_len);
enum class Air { ANSWERS, SILENT, NO_BUFFER };
static Air  g_air = Air::ANSWERS;
static int  g_sends = 0, g_held_at_send = 0;
static uint8_t g_late[8];
static bool esp_zb_af_send(uint16_t nwk, uint8_t ep, uint16_t cluster, const uint8_t* f, size_t) {
    g_sends++;
    g_held_at_send = zb_lock::g_held;
    if (g_air == Air::NO_BUFFER) return false;
    const uint8_t rsp[] = {0x09, f[1], 0x02, 0xFF, 1, 101, 0, 0};   // capacity, one group: 101
    std::memcpy(g_late, rsp, sizeof(rsp));
    // The answer may come before the send returns.
    if (g_air == Air::ANSWERS) zb_groups_feed_zcl(nwk, cluster, ep, rsp, sizeof(rsp) - 1);
    return true;
}

#include "group_query.inc"

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

int main() {
    uint16_t gids[16];
    uint8_t  n = 0;
    expect("the device's answer is read", zigbee_zcl_get_group_membership(0x1234, 3, gids, 16, &n) && n == 1 && gids[0] == 101);
    expect("  and the frame left with the stack lock free", g_sends == 1 && g_held_at_send == 0);

    g_air = Air::NO_BUFFER;
    expect("not sent: no answer, not \"in no groups\"", !zigbee_zcl_get_group_membership(0x1234, 3, gids, 16, &n));

    g_air = Air::SILENT;
    expect("no answer in time: false", !zigbee_zcl_get_group_membership(0x1234, 3, gids, 16, &n));
    expect("  and one that comes later is nobody's", !zb_groups_feed_zcl(0x1234, 0x0004, 3, g_late, 7));

    g_sends = 0;
    zb_lock::g_ok = false;
    expect("the lock could not be taken: nothing is sent", !zigbee_zcl_get_group_membership(0x1234, 3, gids, 16, &n) && g_sends == 0);
    zb_lock::g_ok = true;
    g_air = Air::ANSWERS;
    expect("the next query works", zigbee_zcl_get_group_membership(0x1234, 3, gids, 16, &n) && n == 1);

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\ngroup query OK\n", g_fail);
    return g_fail;
}
