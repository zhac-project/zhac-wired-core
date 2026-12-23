// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Rule ids in REST paths (review F34): exactly a decimal 1-65535, then the end
// of the path, "/enable" or a query. Anything else is 0 = not found, so a
// malformed path can never address another rule (65537 used to mean rule 1).
// And a rule change that was refused: "not found" is 404, a change flash did not take is 500 with the reason.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <ArduinoJson.h>
#include "edit_lock.h"

typedef int esp_err_t;
constexpr esp_err_t ESP_OK = 0, ESP_FAIL = -1;
enum httpd_method_t { HTTP_POST, HTTP_PUT, HTTP_DELETE };
enum httpd_err_code_t { HTTPD_400_BAD_REQUEST = 400, HTTPD_404_NOT_FOUND = 404, HTTPD_405_METHOD_NOT_ALLOWED = 405,
                        HTTPD_500_INTERNAL_SERVER_ERROR = 500 };
struct httpd_req_t { const char* uri; httpd_method_t method; };
#define MALLOC_CAP_SPIRAM 1
static void* heap_caps_malloc(size_t n, int) { return malloc(n); }
static void  heap_caps_free(void* p) { free(p); }

// One request at a time: its body, and what the handler answered.
static std::string g_body, g_resp;
static int g_status = 200;
static int http_read_body(httpd_req_t*, char* buf, size_t cap) {
    return snprintf(buf, cap, "%s", g_body.c_str());
}
static esp_err_t httpd_resp_set_type(httpd_req_t*, const char*) { return ESP_OK; }
static esp_err_t httpd_resp_set_status(httpd_req_t*, const char* s) { g_status = atoi(s); return ESP_OK; }
static esp_err_t httpd_resp_send(httpd_req_t*, const char* s, size_t n) { g_resp.assign(s, n); return ESP_OK; }
static esp_err_t httpd_resp_sendstr(httpd_req_t*, const char* s) { g_resp = s; return ESP_OK; }
static esp_err_t httpd_resp_send_err(httpd_req_t*, httpd_err_code_t c, const char* s) { g_status = c; g_resp = s; return ESP_OK; }

static const char* g_refusal = nullptr;   // why the next change is refused, nullptr = it is saved
static bool simple_rules_update(uint16_t, const char*, const char*) { return !g_refusal; }
static bool simple_rules_enable(uint16_t, bool) { return !g_refusal; }
static bool simple_rules_delete(uint16_t) { return !g_refusal; }
static const char* dsl_last_error() { return g_refusal; }

#include "slice.inc"   // cut from main/api_rules.cpp

static std::string item(httpd_method_t m, const char* uri, const char* body) {
    g_body = body;
    g_status = 200;
    g_resp.clear();
    httpd_req_t r{uri, m};
    handle_rules_item(&r);
    return std::to_string(g_status) + " " + g_resp;
}

static int g_fail = 0;
static void expect(const char* uri, unsigned want) {
    const unsigned got = parse_id_from_uri(uri, "/api/rules/");
    std::printf("%s %-28s -> %u\n", got == want ? "ok  " : "FAIL", uri, got);
    if (got != want) g_fail++;
}

int main() {
    expect("/api/rules/1", 1);
    expect("/api/rules/42/enable", 42);
    expect("/api/rules/7?x=1", 7);
    expect("/api/rules/65535", 65535);
    expect("/api/rules/65536", 0);
    expect("/api/rules/65537", 0);
    expect("/api/rules/0", 0);
    expect("/api/rules/-1", 0);
    expect("/api/rules/+3", 0);
    expect("/api/rules/ 3", 0);
    expect("/api/rules/3abc", 0);
    expect("/api/rules/", 0);
    expect("/api/rules/99999999999999999999", 0);
    expect("/api/other/3", 0);
    auto answers = [](const char* what, const std::string& got, const std::string& want) {
        std::printf("%s %s -> %s\n", got == want ? "ok  " : "FAIL", what, got.c_str());
        if (got != want) g_fail++;
    };
    const char* kNotSaved = "Not saved: the hub's storage is full or did not answer.";
    const char* kPut = "{\"name\":\"n\",\"dsl\":\"ON a#b=1 DO log c ENDON\"}";
    answers("DELETE", item(HTTP_DELETE, "/api/rules/3", ""), "200 {\"ok\":true}");
    answers("enable", item(HTTP_POST, "/api/rules/3/enable", "{\"enabled\":true}"), "200 {\"ok\":true}");
    answers("PUT", item(HTTP_PUT, "/api/rules/3", kPut), "200 {\"ok\":true}");
    g_refusal = "rule not found";
    answers("DELETE", item(HTTP_DELETE, "/api/rules/3", ""), "404 rule not found");
    answers("enable", item(HTTP_POST, "/api/rules/3/enable", "{\"enabled\":true}"), "404 rule not found");
    g_refusal = kNotSaved;
    answers("DELETE", item(HTTP_DELETE, "/api/rules/3", ""), std::string("500 ") + kNotSaved);
    answers("enable", item(HTTP_POST, "/api/rules/3/enable", "{\"enabled\":true}"), std::string("500 ") + kNotSaved);
    answers("PUT", item(HTTP_PUT, "/api/rules/3", kPut), std::string("400 {\"ok\":false,\"err\":\"") + kNotSaved + "\"}");

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nrule routes OK\n", g_fail);
    return g_fail;
}
