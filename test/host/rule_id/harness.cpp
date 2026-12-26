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
                        HTTPD_413_CONTENT_TOO_LARGE = 413, HTTPD_500_INTERNAL_SERVER_ERROR = 500 };
struct httpd_req_t { const char* uri; httpd_method_t method; size_t content_len; };
#define MALLOC_CAP_SPIRAM 1
static void* heap_caps_malloc(size_t n, int) { return malloc(n); }
static void  heap_caps_free(void* p) { free(p); }

// One request at a time: its body, and what the handler answered.
static std::string g_body, g_resp;
static int g_status = 200;
static int http_read_body(httpd_req_t* r, char* buf, size_t cap) {   // as main/http_body.h: all of it or -1
    if (r->content_len == 0 || r->content_len >= cap) return -1;
    return snprintf(buf, cap, "%s", g_body.c_str());
}
static esp_err_t httpd_resp_set_type(httpd_req_t*, const char*) { return ESP_OK; }
static esp_err_t httpd_resp_set_status(httpd_req_t*, const char* s) { g_status = atoi(s); return ESP_OK; }
static esp_err_t httpd_resp_send(httpd_req_t*, const char* s, size_t n) { g_resp.assign(s, n); return ESP_OK; }
static esp_err_t httpd_resp_sendstr(httpd_req_t*, const char* s) { g_resp = s; return ESP_OK; }
static esp_err_t httpd_resp_send_err(httpd_req_t*, httpd_err_code_t c, const char* s) { g_status = c; g_resp = s; return ESP_OK; }

static const char* g_refusal = nullptr;   // why the next change is refused, nullptr = it is saved
static std::string g_dsl;                 // the rule text that reached the shared path
static const char* rule_create(JsonVariantConst a, uint16_t* id, bool* on) {
    g_dsl = a["dsl"] | "";
    *id = 12; *on = a["enabled"] | true;
    return g_refusal;
}
static const char* rule_update(uint16_t, JsonVariantConst a) { g_dsl = a["dsl"] | ""; return g_refusal; }
static const char* rule_enable(uint16_t, JsonVariantConst) { return g_refusal; }
static const char* rule_delete(uint16_t) { return g_refusal; }

#include "slice.inc"   // cut from main/api_rules.cpp

static std::string item(httpd_method_t m, const char* uri, const std::string& body) {
    g_body = body;
    g_status = 200;
    g_resp.clear();
    httpd_req_t r{uri, m, g_body.size()};
    std::strcmp(uri, "/api/rules") == 0 ? handle_post_rules(&r) : handle_rules_item(&r);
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

    answers("POST", item(HTTP_POST, "/api/rules", kPut), std::string("400 {\"ok\":false,\"err\":\"") + kNotSaved + "\"}");
    g_refusal = "changed";   // `base` is not the stored rule's fingerprint any more
    answers("PUT", item(HTTP_PUT, "/api/rules/3", kPut), "409 {\"ok\":false,\"err\":\"changed\"}");
    g_refusal = "enabled must be true or false";
    answers("enable", item(HTTP_POST, "/api/rules/3/enable", "{\"enabled\":1}"), std::string("400 ") + g_refusal);
    g_refusal = nullptr;
    answers("POST", item(HTTP_POST, "/api/rules", kPut), "200 {\"ok\":true,\"id\":12,\"enabled\":true}");

    // The longest rule text the hub keeps, every character escaped: a request of 3 KB is a request, not "no body".
    std::string body = "{\"name\":\"n\",\"dsl\":\"";
    for (int i = 0; i < 500; i++) body += "\\u0041";
    body += "\"}";
    answers("POST, a long rule", item(HTTP_POST, "/api/rules", body), "200 {\"ok\":true,\"id\":12,\"enabled\":true}");
    answers("... its text", g_dsl, std::string(500, 'A'));
    g_dsl.clear();
    answers("PUT, a long rule", item(HTTP_PUT, "/api/rules/3", body), "200 {\"ok\":true}");
    answers("... its text", g_dsl, std::string(500, 'A'));
    answers("PUT, too long", item(HTTP_PUT, "/api/rules/3", body + std::string(4096, ' ')).substr(0, 4), "413 ");
    answers("PUT, empty", item(HTTP_PUT, "/api/rules/3", ""), "400 no body");
    answers("POST, not JSON", item(HTTP_POST, "/api/rules", "{"), "400 bad json");

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nrule routes OK\n", g_fail);
    return g_fail;
}
