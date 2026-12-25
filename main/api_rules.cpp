// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// api_rules.cpp — rule REST surface.
//
//   GET    /api/rules                  — list (id, name, dsl, enabled, trigger_type)
//   POST   /api/rules                  — create {"name","dsl"} → returns {"id":N}
//   PUT    /api/rules/<id>             — update {"name","dsl"}
//   DELETE /api/rules/<id>             — delete rule
//   POST   /api/rules/<id>/enable      — toggle {"enabled":bool}
//
// Direct in-process calls into simple_rules + rule_store. No HAP.
// On parse error, the response includes the dsl_parser-formatted
// message in `err` so the SPA can show what the user mistyped.
#include "auth.h"
#include "http_body.h"
#include "edit_lock.h"
#include "api_rules.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "ArduinoJson.h"
#include "simple_rules.h"
#include "rule_store.h"
#include "zap_common.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

static const char* TAG = "api_rules";

// Pull a numeric id out of "/api/rules/<id>" or "/api/rules/<id>/enable".
// Exactly 1-5 digits worth 1-65535, then the end, '/' or a query; anything
// else is 0 (not found). strtoul + a 16-bit cast let "65537" address rule 1
// and accepted signs, spaces and trailing junk (review F34).
static uint16_t parse_id_from_uri(const char* uri, const char* prefix) {
    const size_t pl = std::strlen(prefix);
    if (std::strncmp(uri, prefix, pl) != 0) return 0;
    uint32_t id = 0;
    const char* p = uri + pl;
    int digits = 0;
    for (; *p >= '0' && *p <= '9'; p++) {
        if (++digits > 5) return 0;
        id = id * 10 + static_cast<uint32_t>(*p - '0');
    }
    if (digits == 0 || id == 0 || id > 0xFFFF) return 0;
    if (*p != '\0' && *p != '/' && *p != '?') return 0;
    return static_cast<uint16_t>(id);
}

// The parser's message quotes the rule text, which may hold quotes and
// backslashes: built as a document, never pasted into a format (review F30).
static JsonDocument dsl_error_doc() {
    JsonDocument d;
    d["ok"]  = false;
    d["err"] = dsl_last_error();
    return d;
}

// DELETE and enable refused: the rule is not there, or flash did not take the change.
static esp_err_t send_change_refused(httpd_req_t* req) {
    const char* why = dsl_last_error();
    httpd_resp_send_err(req, std::strcmp(why, "rule not found") == 0 ? HTTPD_404_NOT_FOUND
                                                                     : HTTPD_500_INTERNAL_SERVER_ERROR, why);
    return ESP_FAIL;
}

static esp_err_t send_json(httpd_req_t* req, const char* status, const JsonDocument& doc) {
    const size_t cap = measureJson(doc) + 1;
    char* buf = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM));
    if (!buf) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return ESP_FAIL; }
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    const esp_err_t e = httpd_resp_send(req, buf, serializeJson(doc, buf, cap));
    heap_caps_free(buf);
    return e;
}

static bool uri_ends_with(const char* uri, const char* suffix) {
    size_t ul = std::strlen(uri), sl = std::strlen(suffix);
    return ul >= sl && std::strcmp(uri + ul - sl, suffix) == 0;
}

// ── GET /api/rules — chunked list ───────────────────────────────────────
static esp_err_t handle_get_rules(httpd_req_t* req) {
    // 256 slots x 536 B = 137 KB. Until review 2026-09 (WC-02) this was a
    // local array on the 12 KB httpd worker stack: the frame overflowed on
    // entry, on an unauthenticated route, in both wired-core and mono-core.
    // Same allocation as cmd_rule_list in ws_bridge.cpp: PSRAM first, the
    // internal heap only as a fallback, and nothing on the stack.
    auto* slots = static_cast<RuleSlot*>(
        heap_caps_malloc(sizeof(RuleSlot) * ZAP_MAX_RULES, MALLOC_CAP_SPIRAM));
    if (!slots) slots = static_cast<RuleSlot*>(malloc(sizeof(RuleSlot) * ZAP_MAX_RULES));
    if (!slots) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr_chunk(req, "[");

    uint16_t cnt = rule_store_load_all(slots, ZAP_MAX_RULES);
    bool first = true;
    for (uint16_t i = 0; i < cnt; i++) {
        const RuleSlot& s = slots[i];
        JsonDocument doc;
        doc["id"]           = s.rule_id;
        doc["enabled"]      = (bool)s.enabled;
        doc["trigger_type"] = s.trigger_type;
        doc["rule_type"]    = s.rule_type;
        doc["name"]         = s.name;
        // src is bounded by src_len, not always NUL-terminated.
        char dsl[501];
        size_t n = s.src_len < sizeof(dsl) - 1 ? s.src_len : sizeof(dsl) - 1;
        std::memcpy(dsl, s.src, n);
        dsl[n] = '\0';
        doc["dsl"] = dsl;

        // Sized to the row: a permitted name and DSL can outgrow a fixed
        // 768 bytes once escaped, and the row went out cut off (review F30).
        const size_t cap = measureJson(doc) + 1;
        char* buf = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM));
        if (!buf) continue;
        const size_t bn = serializeJson(doc, buf, cap);
        if (!first) httpd_resp_sendstr_chunk(req, ",");
        first = false;
        httpd_resp_send_chunk(req, buf, bn);
        heap_caps_free(buf);
    }
    httpd_resp_sendstr_chunk(req, "]");
    httpd_resp_sendstr_chunk(req, nullptr);
    free(slots);
    return ESP_OK;
}

// ── POST /api/rules — create ────────────────────────────────────────────
static esp_err_t handle_post_rules(httpd_req_t* req) {
    char body[640];
    int n = http_read_body(req, body, sizeof(body));
    if (n <= 0) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body"); return ESP_FAIL; }
    body[n] = '\0';

    JsonDocument doc;
    if (deserializeJson(doc, body, n)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad json");
        return ESP_FAIL;
    }
    const char* name = doc["name"] | "";
    const char* dsl  = doc["dsl"]  | (const char*)nullptr;
    if (!dsl || dsl[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing dsl");
        return ESP_FAIL;
    }
    // As WS rule.create: absent or null is On; false creates it Off in one step (review 2026-10-28 R-08).
    const JsonVariantConst en = doc["enabled"];
    if (!en.isNull() && !en.is<bool>()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "enabled must be true or false");
        return ESP_FAIL;
    }
    const bool on = en.isNull() || en.as<bool>();
    uint16_t new_id = 0;
    EditLock lock(g_edit_mutex);   // as every rule save (edit_lock.h)
    bool ok = simple_rules_add(name, dsl, &new_id, on);
    httpd_resp_set_type(req, "application/json");
    if (ok) {
        char r[64];
        int rl = snprintf(r, sizeof(r), "{\"ok\":true,\"id\":%u,\"enabled\":%s}", (unsigned)new_id, on ? "true" : "false");
        return httpd_resp_send(req, r, rl);
    }
    return send_json(req, "400 Bad Request", dsl_error_doc());
}

// ── /api/rules/<id> handlers (PUT/DELETE) and /api/rules/<id>/enable ───
static esp_err_t handle_rules_item(httpd_req_t* req) {
    const char* uri = req->uri;
    uint16_t id = parse_id_from_uri(uri, "/api/rules/");
    if (id == 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad id");
        return ESP_FAIL;
    }

    // /api/rules/<id>/enable  → POST {"enabled":bool}
    if (req->method == HTTP_POST && uri_ends_with(uri, "/enable")) {
        char body[64];
        int n = http_read_body(req, body, sizeof(body));
        if (n <= 0) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body"); return ESP_FAIL; }
        body[n] = '\0';
        JsonDocument doc;
        if (deserializeJson(doc, body, n)) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad json"); return ESP_FAIL;
        }
        const JsonVariantConst en = doc["enabled"];   // as WS rule.enable
        if (!en.isNull() && !en.is<bool>()) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "enabled must be true or false");
            return ESP_FAIL;
        }
        EditLock lock(g_edit_mutex);   // a rule change like the others (edit_lock.h)
        bool ok = simple_rules_enable(id, en.as<bool>());
        httpd_resp_set_type(req, "application/json");
        return ok
            ? httpd_resp_sendstr(req, "{\"ok\":true}")
            : send_change_refused(req);
    }

    // PUT /api/rules/<id>
    if (req->method == HTTP_PUT) {
        char body[640];
        int n = http_read_body(req, body, sizeof(body));
        if (n <= 0) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no body"); return ESP_FAIL; }
        body[n] = '\0';
        JsonDocument doc;
        if (deserializeJson(doc, body, n)) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad json"); return ESP_FAIL;
        }
        const char* name = doc["name"] | "";
        const char* dsl  = doc["dsl"]  | (const char*)nullptr;
        if (!dsl) { httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing dsl"); return ESP_FAIL; }
        EditLock lock(g_edit_mutex);
        bool ok = simple_rules_update(id, name, dsl);
        httpd_resp_set_type(req, "application/json");
        if (ok) return httpd_resp_sendstr(req, "{\"ok\":true}");
        return send_json(req, "400 Bad Request", dsl_error_doc());
    }

    // DELETE /api/rules/<id>
    if (req->method == HTTP_DELETE) {
        EditLock lock(g_edit_mutex);
        bool ok = simple_rules_delete(id);
        httpd_resp_set_type(req, "application/json");
        return ok
            ? httpd_resp_sendstr(req, "{\"ok\":true}")
            : send_change_refused(req);
    }

    httpd_resp_send_err(req, HTTPD_405_METHOD_NOT_ALLOWED, "use PUT/DELETE");
    return ESP_FAIL;
}

bool api_rules_register(httpd_handle_t hd) {
    if (!hd) return false;
    httpd_uri_t u{};

    u.uri = "/api/rules"; u.method = HTTP_GET;  u.handler = handle_get_rules;
    auth_register_uri(hd, &u);
    u.uri = "/api/rules"; u.method = HTTP_POST; u.handler = handle_post_rules;
    auth_register_uri(hd, &u);

    // Wildcard. Specific suffix /enable is detected inside the handler.
    u.uri = "/api/rules/*"; u.handler = handle_rules_item;
    u.method = HTTP_PUT;    auth_register_uri(hd, &u);
    u.method = HTTP_DELETE; auth_register_uri(hd, &u);
    u.method = HTTP_POST;   auth_register_uri(hd, &u);

    ESP_LOGI(TAG, "/api/rules CRUD + /enable registered");
    return true;
}
