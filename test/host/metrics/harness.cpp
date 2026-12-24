// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// GET /metrics (main/api_metrics.cpp); see run.sh.
#include <cstdio>
#include <regex>
#include <set>
#include <sstream>
#include <string>

#include "api_metrics.h"
#include "auth.h"
#include "eth.h"
#include "metrics/metrics.h"
#include "metrics/metrics_macros.h"

bool g_oom = false;
static bool s_on = false;
static httpd_uri_t s_uri{};

bool     sys_metrics_enabled() { return s_on; }
bool     radio_ok() { return true; }
void     eth_get_status(NetStatus* out) { out->link_up = true; }
bool     mqtt_gw_is_connected() { return false; }
int      ws_server_client_count() { return 3; }
uint16_t pool_count_active() { return 30; }
esp_err_t auth_register_uri(httpd_handle_t, const httpd_uri_t* u) { s_uri = *u; return ESP_OK; }

static int s_fails = 0;
static void check(bool ok, const char* what) {
    if (!ok) { ++s_fails; printf("FAIL %s\n", what); }
}
static httpd_req_t get() { httpd_req_t r; s_uri.handler(&r); return r; }
static bool has(const httpd_req_t& r, const char* line) { return ("\n" + r.body).find("\n" + std::string(line) + "\n") != std::string::npos; }

int main() {
    metrics::init();
    int hd = 0;
    check(!api_metrics_register(nullptr), "no server, no route");
    check(api_metrics_register(&hd) && std::string(s_uri.uri) == "/metrics", "registered behind the sign-in gate");

    _METRIC_COUNTER_INC(METRIC_ZB_RX_FRAMES_TOTAL, 7);
    httpd_req_t r = get();
    check(r.status == "404 Not Found" && r.body.find("zhac_") == std::string::npos, "off in Settings: 404, no numbers");

    s_on = true;
    { metrics::timer_record(metrics::MetricId::METRIC_ZHC_DECODE, 500); }
    r = get();
    check(r.status == "200 OK" && r.type.rfind("text/plain; version=0.0.4", 0) == 0, "on: 200 in the Prometheus text format");
    check(has(r, "zhac_uptime_seconds 3723"), "uptime");
    check(has(r, "zhac_device_count 30"), "devices");
    check(has(r, "zhac_ws_clients 3"), "open pages");
    check(has(r, "zhac_mqtt_connected 0"), "MQTT");
    check(has(r, "zhac_link_up 1") && has(r, "zhac_zigbee_ok 1"), "network and radio");
    check(has(r, "zhac_zb_rx_frames_total 7"), "an engine counter");
    check(has(r, "zhac_zhc_decode_us_sum 500"), "an engine timer");
    check(has(r, "zhac_heap_internal_free_bytes_last 380000"), "the heap is read at the request");
    check(has(r, "zhac_lua_queue_drops_total 0"), "the last metric: the text is whole");
    check(r.body.find("hap_") == std::string::npos && r.body.find("znp_") == std::string::npos, "nothing of the two-chip hub");

    // Every line: a comment, or a name and one number. HELP and TYPE at most once a name.
    const std::regex sample("[a-z_][a-z0-9_]* -?[0-9]+"), comment("# (HELP|TYPE) [a-z_][a-z0-9_]* .+");
    std::set<std::string> seen;
    std::istringstream in(r.body);
    for (std::string l; std::getline(in, l);) {
        if (l[0] == '#') {
            check(std::regex_match(l, comment), l.c_str());
            check(seen.insert(l.substr(0, l.find(' ', 7))).second, ("twice: " + l).c_str());
        } else {
            check(std::regex_match(l, sample), l.c_str());
            check(seen.insert(l.substr(0, l.find(' '))).second, ("twice: " + l).c_str());
        }
    }
    check(!r.body.empty() && r.body.back() == '\n', "ends with a line break");

    g_oom = true;
    check(get().status == "500", "no memory: 500");
    printf("%zu bytes, %d failed\n", r.body.size(), s_fails);
    return s_fails;
}
