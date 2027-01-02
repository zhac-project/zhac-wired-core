// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The WireGuard client's settings. PUT takes the server's client file as it is (text, not JSON); no answer ever holds
// the file or a key.
#include "api_vpn.h"

#include "sdkconfig.h"

#ifdef CONFIG_ZHAC_WIREGUARD

#include <cstdio>
#include <cstdlib>

#include "ArduinoJson.h"
#include "auth.h"
#include "http_body.h"
#include "mbedtls/platform_util.h"
#include "wg_conf.h"
#include "wireguard_vpn.h"

namespace {

esp_err_t reply(httpd_req_t* req, const char* status, const char* body) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

esp_err_t reply_error(httpd_req_t* req, const char* word) {   // a word the page translates
    char out[48];
    snprintf(out, sizeof out, "{\"error\":\"%s\"}", word);
    return reply(req, HTTPD_400, out);
}

esp_err_t reply_not_running(httpd_req_t* req) {
    return reply(req, "503 Service Unavailable", "{\"error\":\"not_running\"}");
}

esp_err_t handle_get(httpd_req_t* req) {
    if (!wireguard_vpn_running()) return reply_not_running(req);
    const WgStatus s = wireguard_vpn_status();
    JsonDocument d;
    d["state"] = s.state;
    if (s.port) {
        d["address"] = s.address;
        d["server"]  = s.host;
        d["port"]    = s.port;
    }
    char out[192];
    serializeJson(d, out, sizeof out);
    return reply(req, HTTPD_200, out);
}

esp_err_t handle_put(httpd_req_t* req) {
    if (!wireguard_vpn_running()) return reply_not_running(req);
    if (req->content_len > WgConf::kTextMax) return reply_error(req, "too_long");
    char* text = static_cast<char*>(std::malloc(WgConf::kTextMax + 1));
    if (!text) return reply(req, HTTPD_500, "{\"error\":\"oom\"}");
    const int n = http_read_body(req, text, WgConf::kTextMax + 1);
    const char* err = n > 0 ? wireguard_vpn_set(text, static_cast<size_t>(n)) : "bad_request";
    mbedtls_platform_zeroize(text, WgConf::kTextMax + 1);
    std::free(text);
    return err ? reply_error(req, err) : handle_get(req);
}

esp_err_t handle_delete(httpd_req_t* req) {
    if (!wireguard_vpn_running()) return reply_not_running(req);
    return wireguard_vpn_remove() ? handle_get(req) : reply_error(req, "not_saved");
}

}  // namespace

bool api_vpn_register(httpd_handle_t hd) {
    if (!hd) return false;
    httpd_uri_t u{};
    u.uri = "/api/vpn"; u.method = HTTP_GET; u.handler = handle_get;
    bool ok = auth_register_uri(hd, &u) == ESP_OK;
    u.method = HTTP_PUT; u.handler = handle_put;
    ok = auth_register_uri(hd, &u) == ESP_OK && ok;
    u.method = HTTP_DELETE; u.handler = handle_delete;
    ok = auth_register_uri(hd, &u) == ESP_OK && ok;
    return ok;
}

#else

bool api_vpn_register(httpd_handle_t) { return false; }

#endif
