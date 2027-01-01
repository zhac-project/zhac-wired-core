// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The glue around hublink::Core. One mutex guards the core; no NVS, socket or mDNS call is made under it. The group's key
// is a secret: it is in NVS and in the answer to `code`, and never in a log.
#include "hub_link.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "ArduinoJson.h"
#include "esp_attr.h"   // EXT_RAM_BSS_ATTR
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mdns.h"
#include "nvs.h"

#include "auth.h"
#include "event_bus.h"
#include "http_body.h"
#include "hub_link_core.h"
#include "hub_link_post.h"
#include "sec_headers.h"
#include "simple_rules.h"
#include "sys_state.h"
#include "task_stacks.h"
#include "zhac_task.h"

namespace {

using hublink::Err;
using hublink::Job;

constexpr char TAG[] = "hub_link";
constexpr char kNs[] = "zhac_hubs", kKey[] = "group";
constexpr char kService[] = "_zhac-hub", kProto[] = "_tcp";
constexpr uint32_t kSearchMs = 2000;   // hubs answer mDNS within a second
constexpr uint16_t kPort = 80;         // of this hub's page

EXT_RAM_BSS_ATTR hublink::Core s_core;   // ~8 KB
SemaphoreHandle_t s_mu = nullptr;        // the core
SemaphoreHandle_t s_save_mu = nullptr;   // the two below, and the order of the writes
hublink::Stored   s_stored;
bool              s_unsaved = false;
TaskHandle_t      s_task = nullptr;      // null in safe mode

struct Lock {
    explicit Lock(SemaphoreHandle_t m = s_mu) : m_(m) { xSemaphoreTake(m_, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(m_); }
    SemaphoreHandle_t m_;
};

int64_t now_ms() { return esp_timer_get_time() / 1000; }

void wake() { if (s_task) xTaskNotifyGive(s_task); }

// What changed goes to NVS. False: it did not; the task's next pass tries again.
bool save() {
    Lock order(s_save_mu);
    {
        Lock l;
        if (s_core.take_changed(&s_stored)) s_unsaved = true;
    }
    if (!s_unsaved) return true;
    nvs_handle_t h;
    esp_err_t e = nvs_open(kNs, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = s_stored.ver ? nvs_set_blob(h, kKey, &s_stored, hublink::stored_size(s_stored)) : nvs_erase_key(h, kKey);
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e != ESP_OK) ESP_LOGE(TAG, "the neighbour hubs were not saved: %s", esp_err_to_name(e));
    s_unsaved = e != ESP_OK;
    return !s_unsaved;
}

// ── the core's hooks, under s_mu ──

void raise(const char* name, uint8_t hop) {
    Event ev{};
    ev.type = EventType::RULE_EVENT;
    auto* p = reinterpret_cast<RuleEventPayload*>(ev.data);
    snprintf(p->name, sizeof p->name, "%s", name);
    p->origin = RULE_ORIGIN_NEIGHBOUR;
    p->hop = hop;
    ESP_LOGI(TAG, "event %s", name);
    event_bus_publish(ev);   // waits for nothing
}

void log(bool warning, const char* text) {
    if (warning) ESP_LOGW(TAG, "%s", text);
    else ESP_LOGI(TAG, "%s", text);
}

// ── the rules' hooks, on the caller's task ──

bool rule_check(const char* hub, char* err, size_t cap) {
    Lock l;
    return s_core.check(hub, err, cap);
}

bool rule_run(const char* hub, const char* event, uint8_t hop) {
    char why[96] = "not in safe mode";
    bool ok = false;
    if (s_task) {
        Lock l;
        ok = s_core.send(hub, event, hop, now_ms(), why, sizeof why);
    }
    if (ok) wake();
    else ESP_LOGW(TAG, "hub.event %s %s: %s", hub, event, why);
    return ok;
}

// ── mDNS, the task only ──

mdns_search_once_t* s_search = nullptr;

// This hub in mDNS, only while it is in a group.
void advertise() {
    static char have[24] = "";
    char want[24] = "", id[13], tag[9];
    {
        Lock l;
        if (s_core.in_group()) {
            s_core.advert(id, tag);
            snprintf(want, sizeof want, "%s %s", id, tag);
        }
    }
    if (!strcmp(have, want)) return;
    if (have[0]) mdns_service_remove(kService, kProto);
    if (want[0]) {
        char name[20];
        snprintf(name, sizeof name, "zhac-%s", id);
        mdns_txt_item_t txt[] = {{"id", id}, {"grp", tag}};
        const esp_err_t e = mdns_service_add(name, kService, kProto, kPort, txt, std::size(txt));
        if (e != ESP_OK) ESP_LOGW(TAG, "not shown in mDNS (%s): the other hubs need this one's address typed in", esp_err_to_name(e));
    }
    memcpy(have, want, sizeof have);
}

const char* txt_value(const mdns_result_t* r, const char* key) {
    for (size_t i = 0; i < r->txt_count; i++)
        if (r->txt[i].key && !strcmp(r->txt[i].key, key)) return r->txt[i].value ? r->txt[i].value : "";
    return "";
}

// Takes the answers once the search is over. It runs beside the events: a search takes seconds, a door event cannot wait.
void search_poll() {
    mdns_result_t* res = nullptr;
    uint8_t count = 0;
    if (s_search && !mdns_query_async_get_results(s_search, 0, &res, &count)) return;
    if (s_search) mdns_query_async_delete(s_search);
    s_search = nullptr;
    char id[13], tag[9];
    {
        Lock l;
        s_core.advert(id, tag);
    }
    hublink::Found f[2 * hublink::kPeersMax];
    size_t n = 0;
    for (const mdns_result_t* r = res; r; r = r->next) {
        hublink::Id from;
        if (strcmp(txt_value(r, "grp"), tag) || !hublink::parse_id(txt_value(r, "id"), &from)) continue;
        for (const mdns_ip_addr_t* a = r->addr; a && n < std::size(f); a = a->next)
            if (a->addr.type == ESP_IPADDR_TYPE_V4) f[n++] = {from, {a->addr.u_addr.ip4.addr, r->port ? r->port : kPort}};
    }
    mdns_query_results_free(res);
    Lock l;
    s_core.found(f, n);
}

void task(void*) {
    EXT_RAM_BSS_ATTR static Job  job;
    EXT_RAM_BSS_ATTR static char answer[hublink::kMsgMax];
    for (;;) {
        advertise();
        {
            Lock l;
            s_core.next(now_ms(), &job);
        }
        save();
        switch (job.kind) {
        case Job::WAIT:
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(s_search ? std::min<int64_t>(job.wait_ms, 200) : job.wait_ms) + 1);
            break;
        case Job::SEARCH:
            // One left from before another group does as well: the answers are matched to the group when they are taken.
            if (!s_search)
                s_search = mdns_query_async_new(nullptr, kService, kProto, MDNS_TYPE_PTR, kSearchMs, 2 * hublink::kPeersMax, nullptr);
            if (!s_search) search_poll();   // no mDNS: nothing found
            break;
        case Job::HELLO:
        case Job::EVENT: {
            size_t n;
            const int status = hub_link_post(job.at.ip, job.at.port, job.body, answer, sizeof answer, &n);
            Lock l;
            s_core.done(job, status, answer, n, now_ms());
            break;
        }
        }
        if (s_search) search_poll();
    }
}

void on_ip(void*, esp_event_base_t, int32_t, void*) {   // an address, the first or another one: the neighbours ask back
    {
        Lock l;
        s_core.search();
    }
    wake();
}

// ── routes ──

// The peer's IPv4 address, 0 for another one: hubs talk IPv4 to each other.
uint32_t peer_ip(httpd_req_t* req) {
    sockaddr_in6 a{};
    socklen_t n = sizeof a;
    if (getpeername(httpd_req_to_sockfd(req), reinterpret_cast<sockaddr*>(&a), &n)) return 0;
    if (a.sin6_family == AF_INET) return reinterpret_cast<sockaddr_in*>(&a)->sin_addr.s_addr;
    static constexpr uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    uint32_t ip = 0;
    if (!memcmp(a.sin6_addr.s6_addr, kMapped, sizeof kMapped)) memcpy(&ip, a.sin6_addr.s6_addr + 12, sizeof ip);
    return ip;
}

esp_err_t reply(httpd_req_t* req, const char* status, const char* body) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

esp_err_t reply_error(httpd_req_t* req, const char* word) {   // a word the page translates
    char out[48];
    snprintf(out, sizeof out, "{\"error\":\"%s\"}", word);
    return reply(req, "400 Bad Request", out);
}

esp_err_t reply_safe_mode(httpd_req_t* req) {
    return reply(req, "503 Service Unavailable", "{\"error\":\"safe_mode\"}");
}

esp_err_t handle_get(httpd_req_t* req) {
    if (!s_task) return reply_safe_mode(req);
    char* out = static_cast<char*>(std::malloc(hublink::kStateMax));
    if (!out) return reply(req, "500 Internal Server Error", "{\"error\":\"oom\"}");
    {
        Lock l;
        s_core.state_json(out, hublink::kStateMax, now_ms());
    }
    const esp_err_t e = reply(req, HTTPD_200, out);
    std::free(out);
    return e;
}

// {"op":"create","name"}, join (code, name), rename (name), add (ip), remove (name), leave, search: the answer is GET's.
// {"op":"code"}: {"code"}.
esp_err_t handle_post(httpd_req_t* req) {
    if (!s_task) return reply_safe_mode(req);
    char body[192];
    const int n = http_read_body(req, body, sizeof body);
    JsonDocument d;
    if (n <= 0 || deserializeJson(d, body, static_cast<size_t>(n))) return reply_error(req, "bad_request");
    const char *op = d["op"] | "", *name = d["name"] | "";
    auto is = [&](const char* s) { return !strcmp(op, s); };
    char code[hublink::kCodeMax] = "";
    Err e = Err::NONE;
    {
        Lock l;
        if (is("create"))      e = s_core.create(name);
        else if (is("join"))   e = s_core.join(d["code"] | "", name);
        else if (is("rename")) e = s_core.rename(name);
        else if (is("add"))    e = s_core.add(d["ip"] | "");
        else if (is("remove")) e = s_core.remove(name);
        else if (is("search")) e = s_core.search();
        else if (is("leave"))  s_core.leave();
        else if (is("code"))   e = s_core.code(code);
        else op = nullptr;
    }
    if (!op) return reply_error(req, "bad_request");
    if (e != Err::NONE) return reply_error(req, hublink::err_word(e));
    const bool saved = save();
    wake();
    if (!saved) return reply_error(req, "not_saved");
    if (!code[0]) return handle_get(req);
    char out[hublink::kCodeMax + 16];
    snprintf(out, sizeof out, "{\"code\":\"%s\"}", code);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return reply(req, HTTPD_200, out);
}

esp_err_t handle_link(httpd_req_t* req) {
    sec_headers(req);
    if (!auth_request_allowed(req)) return auth_reply_cross_site(req);
    if (!s_task) return reply_safe_mode(req);
    char body[hublink::kMsgMax], out[hublink::kMsgMax] = "{\"error\":\"bad\"}";
    const int n = http_read_body(req, body, sizeof body);
    int status = 400;
    if (n > 0) {
        Lock l;
        status = s_core.handle(body, static_cast<size_t>(n), peer_ip(req), now_ms(), out, sizeof out);
    }
    wake();   // it may ask back
    return reply(req, status == 200 ? HTTPD_200 : status == 403 ? "403 Forbidden" : status == 409 ? "409 Conflict" :
                 status == 500 ? HTTPD_500 : HTTPD_400, out);
}

}  // namespace

void hub_link_init() {
    s_mu = xSemaphoreCreateMutex();
    s_save_mu = xSemaphoreCreateMutex();
    if (!s_mu || !s_save_mu) abort();   // the first start-up steps: no memory for 200 bytes is no hub
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof s_stored;
        if (nvs_get_blob(h, kKey, &s_stored, &n) != ESP_OK || (n != sizeof s_stored && n != hublink::kStoredShort)) s_stored = {};
        nvs_close(h);
    }
    s_core.begin({[](void* p, size_t n) { esp_fill_random(p, n); }, raise, log}, s_stored, kPort);
    simple_rules_set_hub_hooks(rule_check, rule_run);
}

void hub_link_start() {
    if (zhac_task_create(task, "HubLink", zhac::stack::kHubLink, nullptr, 3, &s_task) != pdPASS) {
        s_task = nullptr;
        sys_note_start_failure("hub_link: task not started");
        return;
    }
    esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_ip, nullptr);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, nullptr);
    on_ip(nullptr, nullptr, 0, nullptr);   // the address may be there already
}

void hub_link_register(httpd_handle_t hd) {
    httpd_uri_t u{};
    u.uri = "/api/hubs"; u.method = HTTP_GET; u.handler = handle_get;
    auth_register_uri(hd, &u);
    u.method = HTTP_POST; u.handler = handle_post;
    auth_register_uri(hd, &u);
    u.uri = "/api/hub-link"; u.handler = handle_link;
    httpd_register_uri_handler(hd, &u);
}
