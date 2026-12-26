// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// api_rules.cpp — rule REST surface.
//
//   GET    /api/rules                  — list (id, name, dsl, enabled, trigger_type)
//   POST   /api/rules                  — create {"name","dsl"} → returns {"id":N}
//   PUT    /api/rules/<id>             — update {"name","dsl","base"?}
//   DELETE /api/rules/<id>             — delete rule
//   POST   /api/rules/<id>/enable      — toggle {"enabled":bool}
//
// The changes go through rule_* (ws_bridge.h), as the WebSocket commands do.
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
#include "rule_store.h"
#include "ws_bridge.h"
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

// DELETE and enable refused: a bad argument, no such rule, or flash did not take the change.
static esp_err_t send_change_refused(httpd_req_t* req, const char* why) {
    httpd_resp_send_err(req, std::strcmp(why, "rule not found") == 0 ? HTTPD_404_NOT_FOUND
                             : std::strcmp(why, "enabled must be true or false") == 0 ? HTTPD_400_BAD_REQUEST
                                                                     : HTTPD_500_INTERNAL_SERVER_ERROR, why);
    return ESP_FAIL;
}

// A save refused. The parser's message quotes the rule text, which may hold quotes and backslashes: built as a
// document, never pasted into a format (review F30).
static esp_err_t send_save_refused(httpd_req_t* req, const char* why) {
    JsonDocument d;
    d["ok"]  = false;
    d["err"] = why;
    return send_json(req, std::strcmp(why, "changed") == 0 ? "409 Conflict" : "400 Bad Request", d);
}

// The longest rule text (500 bytes) and name still fit with every byte written as \u00XX.
static constexpr size_t kRequestMax = 4096;

// The request's JSON body. False: the answer is sent.
static bool read_request(httpd_req_t* req, JsonDocument& doc) {
    if (req->content_len > kRequestMax) {
        httpd_resp_send_err(req, HTTPD_413_CONTENT_TOO_LARGE, "the request is too long");
        return false;
    }
    char* buf = static_cast<char*>(heap_caps_malloc(kRequestMax + 1, MALLOC_CAP_SPIRAM));
    if (!buf) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); return false; }
    const int n = http_read_body(req, buf, kRequestMax + 1);
    const char* why = n <= 0 ? "no body" : deserializeJson(doc, buf, n) ? "bad json" : nullptr;
    heap_caps_free(buf);   // the document has its own copy
    if (why) httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, why);
    return !why;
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
    JsonDocument doc;
    if (!read_request(req, doc)) return ESP_FAIL;
    uint16_t new_id = 0;
    bool on = false;
    EditLock lock(g_edit_mutex);   // rule_create's (ws_bridge.h)
    if (const char* why = rule_create(doc, &new_id, &on)) return send_save_refused(req, why);
    httpd_resp_set_type(req, "application/json");
    char r[64];
    const int rl = snprintf(r, sizeof(r), "{\"ok\":true,\"id\":%u,\"enabled\":%s}", (unsigned)new_id, on ? "true" : "false");
    return httpd_resp_send(req, r, rl);
}

// ── /api/rules/<id> handlers (PUT/DELETE) and /api/rules/<id>/enable ───
static esp_err_t handle_rules_item(httpd_req_t* req) {
    const char* uri = req->uri;
    const uint16_t id = parse_id_from_uri(uri, "/api/rules/");
    if (id == 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad id");
        return ESP_FAIL;
    }
    const bool enable = req->method == HTTP_POST && uri_ends_with(uri, "/enable");
    if (!enable && req->method != HTTP_PUT && req->method != HTTP_DELETE) {
        httpd_resp_send_err(req, HTTPD_405_METHOD_NOT_ALLOWED, "use PUT/DELETE");
        return ESP_FAIL;
    }
    JsonDocument doc;
    if (req->method != HTTP_DELETE && !read_request(req, doc)) return ESP_FAIL;
    EditLock lock(g_edit_mutex);   // the rule_* functions' (ws_bridge.h)
    if (req->method == HTTP_PUT) {
        if (const char* why = rule_update(id, doc)) return send_save_refused(req, why);
    } else if (const char* why = enable ? rule_enable(id, doc) : rule_delete(id)) {
        return send_change_refused(req, why);
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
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
