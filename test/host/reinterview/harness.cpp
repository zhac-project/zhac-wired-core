// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Fakes for zb_interview_trigger(): a one-device pool, the join queue, the device's values and what the adapter knows of
// its definition. See run.sh.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "device_shadow.h"
#include "esp_zb_interview_merge.h"
#include "zap_common.h"
#include "zhc_adapter.h"

#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(...) ((void)0)

static const uint64_t kDev = 0xA4C1380000000001ull, kAbsent = 0xA4C1380000000002ull;
static ZapDevice g_dev;
static bool      g_queued = false;

bool zigbee_pool_snapshot(uint64_t ieee, ZapDevice* out) {
    if (ieee != g_dev.ieee_addr) return false;
    *out = g_dev;
    return true;
}
bool zigbee_pool_with_device(uint64_t ieee, void (*fn)(ZapDevice*, void*), void* ctx) {
    if (ieee != g_dev.ieee_addr) return false;
    fn(&g_dev, ctx);
    return true;
}

// The values the hub holds, each with the time it last came (0: not since the hub started), and the keys the adapter
// says the device still has (its rule: zhc_adapter's test_adapter_glue.cpp).
struct Held {
    std::string key;
    uint32_t    ts;
    bool operator==(const Held&) const = default;
};
static std::vector<Held> g_values;
static const std::vector<std::string> kKnown = {"system_mode", "local_temperature", "sensor"};
static bool g_no_memory = false;
static int  g_bad = 0;   // calls for another device or identity

ShadowAttr* device_shadow_copy_attrs(uint64_t ieee, uint16_t* count) {
    *count = 0;
    if (ieee != kDev) g_bad++;
    if (g_no_memory || g_values.empty()) return nullptr;
    auto* a = static_cast<ShadowAttr*>(std::calloc(g_values.size(), sizeof(ShadowAttr)));
    for (const Held& h : g_values) {
        std::snprintf(a[*count].key, ATTR_KEY_MAX, "%s", h.key.c_str());
        a[(*count)++].ts = h.ts;
    }
    return a;
}
bool device_shadow_remove_attr(uint64_t ieee, const char* key) {
    if (ieee != kDev) g_bad++;
    return std::erase_if(g_values, [key](const Held& h) { return h.key == key; }) > 0;
}
void device_shadow_clear_attrs(uint64_t) { g_values.clear(); }
extern "C" bool zhac_adapter_key_known(uint64_t ieee, const char* model, const char* maker, const char* key) {
    if (ieee != kDev || std::strcmp(model, "TS0601") || std::strcmp(maker, "_TZE200_aoclfnxz")) g_bad++;
    for (const std::string& k : kKnown) if (k == key) return true;
    return false;
}

#include "join_req.inc"

using BaseType_t = int;
#undef pdTRUE
#define pdTRUE 1
static int*                  s_join_q = nullptr;
static bool                  g_full   = false;
static JoinReq               g_sent{};
static std::atomic<uint32_t> s_join_seq{0};
static std::atomic<uint64_t> s_active_ieee{0};
static std::atomic<bool>     s_preempt{false};
static BaseType_t send_front(const JoinReq* r) {
    if (g_full) return 0;
    g_sent   = *r;
    g_queued = true;
    return pdTRUE;
}
#undef xQueueSendToFront
#define xQueueSendToFront(q, r, wait) send_front(r)

#include "slice.inc"

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}
// After an update in which `state` became `system_mode` (Moes BHT-002); the device has sent its temperature and battery
// since the hub started.
static const std::vector<Held> kHeld = {{"state", 0},     {"system_mode", 0},   {"local_temperature", 900}, {"sensor", 0},
                                        {"battery", 900}, {"_last_seen", 900},  {"on_at", 2}};
static const std::vector<Held> kKept = {{"system_mode", 0}, {"local_temperature", 900}, {"sensor", 0},
                                        {"battery", 900},   {"_last_seen", 900},        {"on_at", 2}};
static void reset() {
    g_dev = ZapDevice{};
    g_dev.ieee_addr          = kDev;
    g_dev.nwk_addr           = 0x1234;
    g_dev.interview_state    = static_cast<uint8_t>(InterviewState::IDENTITY_READY);
    g_dev.support_state      = static_cast<uint8_t>(SupportState::MATCHED);
    g_dev.configure_state    = static_cast<uint8_t>(ConfigureState::DONE);
    g_dev.configure_attempts = 5;
    std::strcpy(g_dev.friendly_name, "Hall");
    std::strcpy(g_dev.model_id, "TS0601");
    std::strcpy(g_dev.manufacturer_name, "_TZE200_aoclfnxz");
    g_values = kHeld;
    g_queued = false;
}
static bool untouched() {
    return !g_queued && g_values == kHeld && g_dev.configure_state == static_cast<uint8_t>(ConfigureState::DONE);
}

int main() {
    reset();
    expect("before the radio is up: refused, nothing changed", !zb_interview_trigger(kDev) && untouched());

    int q = 0;
    s_join_q = &q;
    expect("unknown device: refused", !zb_interview_trigger(kAbsent) && untouched());
    g_dev.protocol = PROTO_LOCAL;
    expect("one of the hub's own devices (REST takes any address): refused, nothing changed",
           !zb_interview_trigger(kDev) && untouched());
    g_dev.protocol = PROTO_ZIGBEE;
    g_full = true;
    expect("full queue: refused, nothing changed", !zb_interview_trigger(kDev) && untouched());
    g_full = false;

    reset();
    expect("a device in the pool: accepted", zb_interview_trigger(kDev));
    expect("forgotten: what its definition gave up and has not come since the hub started", g_values == kKept);
    expect("its own values, by its own definition", g_bad == 0);
    expect("queued with its address", g_queued && g_sent.ieee == kDev && g_sent.nwk == 0x1234 && g_sent.attempts_done == 0);
    expect("configured again after the interview (the worker skips a DONE device): its values are read again",
           g_dev.configure_state == static_cast<uint8_t>(ConfigureState::PENDING) && g_dev.configure_attempts == 0);
    expect("the record stays: name, identity, match", std::strcmp(g_dev.friendly_name, "Hall") == 0 &&
           g_dev.interview_state == static_cast<uint8_t>(InterviewState::IDENTITY_READY) &&
           g_dev.support_state == static_cast<uint8_t>(SupportState::MATCHED));

    reset();
    g_no_memory = true;
    expect("no memory for the list of values: interviewed all the same, nothing forgotten",
           zb_interview_trigger(kDev) && g_queued && g_values == kHeld);

    std::printf("%s (%d failed)\n", g_fail ? "FAILED" : "passed", g_fail);
    return g_fail;
}
