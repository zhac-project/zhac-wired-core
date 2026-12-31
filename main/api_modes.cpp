// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// GET/PUT /api/modes: which modes the home has (Settings > Modes). Their values are set as any device's are.
#include "api_modes.h"

#include <cstdio>
#include <memory>
#include <new>
#include <string>

#include "auth.h"
#include "edit_lock.h"
#include "home_modes.h"
#include "http_body.h"

namespace {

constexpr size_t kBodyMax = 4096;

esp_err_t reply(httpd_req_t* req, const JsonDocument& doc) {
    std::string out;
    serializeJson(doc, out);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, out.data(), static_cast<ssize_t>(out.size()));
}

esp_err_t handle_get(httpd_req_t* req) {
    JsonDocument doc;
    doc["max"] = kHomeModesMax;
    home_modes_state(doc["modes"].to<JsonArray>());
    return reply(req, doc);
}

esp_err_t handle_put(httpd_req_t* req) {
    char err[128] = "out of memory";
    bool ok = false;
    const std::unique_ptr<HomeModes> next(new (std::nothrow) HomeModes);
    const std::unique_ptr<char[]>    body(new (std::nothrow) char[kBodyMax]);
    if (next && body) {
        const int n = http_read_body(req, body.get(), kBodyMax);
        if (n <= 0) std::snprintf(err, sizeof(err), "no body, or one over 4 KB");
        else if (home_modes_from_json(body.get(), static_cast<size_t>(n), next.get(), err, sizeof(err))) {
            EditLock lock(g_edit_mutex);
            ok = home_modes_apply(*next, err, sizeof(err));
        }
    }
    if (ok) return handle_get(req);
    JsonDocument doc;
    doc["error"] = err;
    httpd_resp_set_status(req, "400 Bad Request");
    reply(req, doc);
    return ESP_FAIL;
}

}  // namespace

bool api_modes_register(httpd_handle_t hd) {
    if (!hd) return false;
    httpd_uri_t u{};
    u.uri = "/api/modes"; u.method = HTTP_GET; u.handler = handle_get;
    auth_register_uri(hd, &u);
    u.method = HTTP_PUT; u.handler = handle_put;
    auth_register_uri(hd, &u);
    return true;
}
