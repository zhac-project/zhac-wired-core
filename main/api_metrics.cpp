// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "api_metrics.h"
#include "sdkconfig.h"

#if CONFIG_METRICS_ENABLED

#include <cinttypes>
#include <cstdio>

#include "auth.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "eth.h"
#include "metrics/metrics.h"
#include "metrics/metrics_export_prometheus.h"
#include "mqtt_gw.h"
#include "radio_state.h"
#include "sys_state.h"
#include "ws_server.h"
#include "zigbee_pool.h"

static const char* TAG = "api_metrics";

static esp_err_t handle_get_metrics(httpd_req_t* req) {
    if (!sys_metrics_enabled()) {
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_sendstr(req, "Metrics are off. Turn on Metrics in Settings > Misc.\n");
    }
    constexpr size_t CAP = 16384;   // the whole text is about 7 KB (test/host/metrics prints it)
    char* buf = static_cast<char*>(heap_caps_malloc(CAP, MALLOC_CAP_SPIRAM));
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");

    NetStatus net{};
    eth_get_status(&net);
    size_t n = snprintf(buf, CAP,
        "# HELP zhac_uptime_seconds Seconds since the hub started\n# TYPE zhac_uptime_seconds counter\nzhac_uptime_seconds %" PRId64 "\n"
        "# HELP zhac_device_count Paired devices\n# TYPE zhac_device_count gauge\nzhac_device_count %u\n"
        "# HELP zhac_zigbee_ok 1 while the Zigbee radio works\n# TYPE zhac_zigbee_ok gauge\nzhac_zigbee_ok %d\n"
        "# HELP zhac_link_up 1 while the network cable has a link\n# TYPE zhac_link_up gauge\nzhac_link_up %d\n"
        "# HELP zhac_mqtt_connected 1 while the MQTT broker is connected\n# TYPE zhac_mqtt_connected gauge\nzhac_mqtt_connected %d\n"
        "# HELP zhac_ws_clients Open web pages\n# TYPE zhac_ws_clients gauge\nzhac_ws_clients %d\n",
        esp_timer_get_time() / 1000000, (unsigned)pool_count_active(), radio_ok(), net.link_up, mqtt_gw_is_connected(),
        ws_server_client_count());
    metrics::update_memory_snapshot();
    n += metrics::prometheus_format(buf + n, CAP - n, "zhac");

    esp_err_t err;
    if (n >= CAP - 1) {   // the formatter cuts what does not fit: never send half a document as whole
        ESP_LOGE(TAG, "/metrics does not fit %u B", (unsigned)CAP);
        err = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "metrics too large");
    } else {
        httpd_resp_set_type(req, "text/plain; version=0.0.4; charset=utf-8");
        err = httpd_resp_send(req, buf, n);
    }
    heap_caps_free(buf);
    return err;
}

bool api_metrics_register(httpd_handle_t hd) {
    if (!hd) return false;
    httpd_uri_t u{};
    u.uri = "/metrics"; u.method = HTTP_GET;
    u.handler = handle_get_metrics;
    const esp_err_t e = auth_register_uri(hd, &u);
    if (e != ESP_OK) ESP_LOGE(TAG, "register failed: %s", esp_err_to_name(e));
    return e == ESP_OK;
}

#else

bool api_metrics_register(httpd_handle_t) { return false; }

#endif
