// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_interview.cpp's do_interview, cut out at build time (see CMakeLists.txt) against a fake pool and radio: the
// device's record has its model before an alarm zone enrols (a zone may send its status the moment it is enrolled, and
// a frame of a device without a model is not decoded), what was looked up without that model is forgotten, and the zone's
// status is read once after that.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "zap_common.h"
#include "../../esp_zb_ias_enroll.h"
#include "../../esp_zb_interview_merge.h"

static const char* TAG = "esp_zb_iv";
__attribute__((format(printf, 2, 3))) static void log_line(const char*, const char*, ...) {}
#define ESP_LOGW(tag, ...) log_line(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) log_line(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) log_line(tag, __VA_ARGS__)

static std::vector<std::string> g_log;
static ZapDevice g_dev;                  // the pool: one device
static bool g_awake = true;              // answers the Basic read
static bool g_repair = false;            // what the enrolment ends with

static uint8_t  s_logical_type = 2, s_ep_list[8] = {1}, s_ep_count = 1, s_n_in = 2, s_n_out = 0;
static uint16_t s_node_mfg_code = 0, s_profile_id = 0x0104, s_device_id = 0x0402;
static uint16_t s_in_clusters[ZAP_CLUSTERS_PER_EP] = {0x0000, 0x0500}, s_out_clusters[ZAP_CLUSTERS_PER_EP] = {};
[[maybe_unused]] static bool s_basic_send_failed = false;
static bool req_node_desc(uint16_t) { return true; }
static bool req_active_ep(uint16_t) { return true; }
static bool req_simple_desc(uint16_t, uint8_t) { return true; }
static bool read_basic(ZapDevice* d, uint16_t) {
    if (!g_awake) return false;
    std::strcpy(d->model_id, "TS0205");
    std::strcpy(d->manufacturer_name, "_TZ3210_up3pngle");
    return true;
}
static uint32_t esp_zigbee_backend_wall_clock_s() { return 0; }
static void zhac_adapter_register_endpoint(uint64_t, uint8_t, uint16_t, uint16_t, const uint16_t*, uint8_t, const uint16_t*, uint8_t) {}
static int zhac_adapter_app_version(uint64_t) { return -1; }
static bool zhac_adapter_has_def(uint64_t, const char* m, const char*) { return m != nullptr; }
static void zhac_adapter_invalidate_def_cache(uint64_t) { g_log.push_back(std::string("forget, pool model '") + g_dev.model_id + "'"); }
static uint8_t zhac_adapter_power_source_override(const char*, const char*) { return 0; }
static bool zigbee_pool_with_device(uint64_t, void (*fn)(ZapDevice*, void*), void* ctx) { fn(&g_dev, ctx); return true; }
static bool zigbee_pool_snapshot(uint64_t, ZapDevice* out) { *out = g_dev; return true; }
static void zigbee_pool_mark_dirty() {}
constexpr int ZAP_PERSIST_HIGH = 1;
static uint8_t g_saved_flags = 0;
static void zap_store_mark_dirty(const ZapDevice* d, int) { g_saved_flags = d->flags; g_log.push_back("save"); }
static void zigbee_configure_enqueue(uint64_t) { g_log.push_back("configure"); }
static bool enroll_ias(const ZapDevice&, uint64_t, uint16_t, bool awake) {
    g_log.push_back(std::string("enrol, pool model '") + g_dev.model_id + "'");
    return g_repair || !awake;
}
[[maybe_unused]] static void read_zone_status(uint16_t, uint8_t ep) {
    g_log.push_back("status " + std::to_string(ep) + ", pool model '" + g_dev.model_id + "'");
}

#include "do_interview.inc"

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (ok) return;
    g_fail++;
    for (const auto& l : g_log) std::printf("       %s\n", l.c_str());
}
static bool run(bool awake, bool repair) {
    g_dev = ZapDevice{};
    g_dev.ieee_addr = 1;
    g_awake = awake;
    g_repair = repair;
    g_saved_flags = 0;
    g_log.clear();
    return do_interview(1, 0x1234);
}

int main() {
    using Log = std::vector<std::string>;
    expect("a new smoke sensor: its model is in the pool before the zone enrols, then its status is read",
           run(true, false) && g_log == Log{"forget, pool model 'TS0205'", "enrol, pool model 'TS0205'", "status 1, pool model 'TS0205'", "save", "configure"} &&
               !(g_dev.flags & ZAP_DEV_FIX_CIE));
    expect("a zone that did not enrol: no status read now, the repair flag is set and saved",
           run(true, true) && g_log == Log{"forget, pool model 'TS0205'", "enrol, pool model 'TS0205'", "save", "configure"} &&
               (g_dev.flags & ZAP_DEV_FIX_CIE) && (g_saved_flags & ZAP_DEV_FIX_CIE));
    expect("asleep, no identity: nothing read or saved, the repair does it later",
           !run(false, false) && g_log == Log{"enrol, pool model ''"} && (g_dev.flags & ZAP_DEV_FIX_CIE));
    std::printf("%s (%d failed)\n", g_fail ? "FAILED" : "OK", g_fail);
    return g_fail ? 1 : 0;
}
