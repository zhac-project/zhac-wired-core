// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zigbee_backend.cpp's coordinator endpoint registration, cut out at build time between "coord-endpoints begin"
// and "coord-endpoints end" (see CMakeLists.txt), against a stub of esp-zigbee-lib's AF: the hub registers endpoints
// 1 + 11 + 110 (W6-H4; 110 = Terncy's led_feedback_mode source endpoint), and when the stack refuses the set it falls
// back to 1 + 11, then to 1 alone, and says which endpoints it holds.
#include <cstdint>
#include <cstdio>
#include <vector>

// ── ESP-IDF, as far as the slice uses it ────────────────────────────────────
static const char* TAG = "esp_zigbee";
__attribute__((format(printf, 2, 3))) static void log_line(const char*, const char*, ...) {}
#define ESP_LOGW(tag, ...) log_line(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) log_line(tag, __VA_ARGS__)

// ── esp-zigbee-lib's AF, as far as the slice uses it (same names as ezbee/af.h, zcl/*.h) ──
using ezb_err_t = int;
using ezb_af_device_desc_t = int;
using ezb_af_ep_desc_t = int;
using ezb_zcl_cluster_desc_t = int;
constexpr int EZB_INVALID_AF_DEVICE_DESC = -1;
constexpr int EZB_INVALID_AF_EP_DESC = -1;
constexpr std::uint16_t EZB_AF_HA_PROFILE_ID = 0x0104;
enum { EZB_ZCL_CLUSTER_SERVER = 1, EZB_ZCL_CLUSTER_CLIENT = 2 };
struct ezb_af_ep_config_t { std::uint8_t ep_id; std::uint16_t app_profile_id, app_device_id; std::uint8_t app_device_version; };
struct ezb_zcl_groups_cluster_server_config_t { std::uint8_t name_support; };
struct ezb_zcl_ota_upgrade_cluster_server_config_t { std::uint8_t ota_upgrade_file_table_size; };
struct ezb_af_simple_desc_t { int unused; };

// The stack: endpoints created so far, the one device's endpoint list, what the last successful registration took,
// and how many endpoints the stack accepts at once (g_cap) however high the maximum is set.
static std::vector<std::uint8_t> g_ep_ids;      // ezb_af_ep_desc_t = index into this
static std::vector<std::uint8_t> g_dev_eps;     // endpoint ids on the device
static std::vector<std::uint8_t> g_registered;  // what the stack holds
static std::uint8_t g_max = 1;                  // ezb_af_dev_get_max_endpoint_num() before the hub raises it
static std::size_t  g_cap = 3;
static int          g_register_calls = 0;
static std::uint8_t g_alloc_fails_for = 0;      // endpoint id whose descriptor cannot be allocated
static std::uint8_t g_no_simple_desc_for = 0;   // endpoint id the stack registers but does not know afterwards
static ezb_af_device_desc_t ezb_af_create_device_desc() { g_dev_eps.clear(); return 0; }
static ezb_af_ep_desc_t ezb_af_create_endpoint_desc(const ezb_af_ep_config_t* c) {
    if (c->ep_id == g_alloc_fails_for) return EZB_INVALID_AF_EP_DESC;
    g_ep_ids.push_back(c->ep_id);
    return static_cast<int>(g_ep_ids.size() - 1);
}
static ezb_zcl_cluster_desc_t ezb_zcl_basic_create_cluster_desc(const void*, int) { return 0; }
static ezb_zcl_cluster_desc_t ezb_zcl_groups_create_cluster_desc(const ezb_zcl_groups_cluster_server_config_t*, int) { return 0; }
static ezb_zcl_cluster_desc_t ezb_zcl_ota_upgrade_create_cluster_desc(const ezb_zcl_ota_upgrade_cluster_server_config_t*, int) { return 0; }
static ezb_err_t ezb_af_endpoint_add_cluster_desc(ezb_af_ep_desc_t, ezb_zcl_cluster_desc_t) { return 0; }
static ezb_err_t ezb_af_device_add_endpoint_desc(ezb_af_device_desc_t, ezb_af_ep_desc_t ep) {
    g_dev_eps.push_back(g_ep_ids[static_cast<std::size_t>(ep)]);
    return 0;
}
static ezb_af_ep_desc_t ezb_af_device_remove_endpoint_desc(ezb_af_device_desc_t, std::uint8_t ep_id) {
    for (auto it = g_dev_eps.begin(); it != g_dev_eps.end(); ++it) {
        if (*it == ep_id) { g_dev_eps.erase(it); break; }
    }
    return 0;
}
static std::uint8_t ezb_af_dev_get_max_endpoint_num() { return g_max; }
static ezb_err_t ezb_af_dev_set_max_endpoint_num(std::uint8_t n) { g_max = n; return 0; }
static ezb_err_t ezb_af_device_desc_register(ezb_af_device_desc_t) {
    g_register_calls++;
    if (g_dev_eps.size() > g_max || g_dev_eps.size() > g_cap) return 1;
    g_registered = g_dev_eps;
    return 0;
}
static const ezb_af_simple_desc_t* ezb_af_get_simple_desc(std::uint8_t ep) {
    static const ezb_af_simple_desc_t d{};
    if (ep == g_no_simple_desc_for) return nullptr;
    for (std::uint8_t r : g_registered) {
        if (r == ep) return &d;
    }
    return nullptr;
}

#include "coord_endpoints.inc"

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

static void boot(std::size_t cap, std::uint8_t alloc_fails = 0, std::uint8_t no_simple = 0) {
    g_ep_ids.clear();
    g_registered.clear();
    g_max = 1;
    g_cap = cap;
    g_register_calls = 0;
    g_alloc_fails_for = alloc_fails;
    g_no_simple_desc_for = no_simple;
    register_coordinator_endpoint();
}
static bool holds(std::initializer_list<std::uint8_t> eps) { return g_registered == std::vector<std::uint8_t>(eps); }

int main() {
    boot(3);
    expect("the stack takes three: endpoints 1, 11 and 110", holds({1, 11, 110}));
    expect("  both optional endpoints are reported registered",
           esp_zb_endpoint11_registered() && esp_zb_endpoint110_registered());
    expect("  the maximum was raised to 3 and one registration was enough", g_max == 3 && g_register_calls == 1);

    boot(2);
    expect("the stack takes two: endpoints 1 + 11 (110 dropped)", holds({1, 11}));
    expect("  11 registered, 110 not", esp_zb_endpoint11_registered() && !esp_zb_endpoint110_registered());
    expect("  two registrations (1+11+110 refused, then 1+11)", g_register_calls == 2);

    boot(1);
    expect("the stack takes one: endpoint 1 alone", holds({1}));
    expect("  neither optional endpoint is reported registered",
           !esp_zb_endpoint11_registered() && !esp_zb_endpoint110_registered());
    expect("  three registrations (1+11+110, 1+11, 1)", g_register_calls == 3);

    boot(3, /*alloc_fails=*/110);
    expect("no descriptor for 110: endpoints 1 + 11 in one registration",
           holds({1, 11}) && g_register_calls == 1 && esp_zb_endpoint11_registered() && !esp_zb_endpoint110_registered());

    boot(3, /*alloc_fails=*/11);
    expect("no descriptor for 11: endpoints 1 + 110, 11 not reported",
           holds({1, 110}) && !esp_zb_endpoint11_registered() && esp_zb_endpoint110_registered());

    boot(3, 0, /*no_simple=*/110);
    expect("a 110 the stack does not know afterwards is not reported registered",
           esp_zb_endpoint11_registered() && !esp_zb_endpoint110_registered());

    std::printf("%s (%d failed)\n", g_fail ? "FAILED" : "passed", g_fail);
    return g_fail;
}
