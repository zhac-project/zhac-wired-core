// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host check of the device update commands (main/ws_bridge.cpp, R10): the real commands are in slice_tu.cpp; here are their
// neighbours: the counted allocator, the reply sink, the update worker's request, the table entry, the engine's session,
// the options store and the settings, recorded.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <ArduinoJson.h>
#include "esp_heap_caps.h"
#include "device_ota_core.h"
#include "ota_feed.h"
#include "remote_client.h"

void h_ota_get(int fd, uint32_t id, JsonDocument& doc);
void h_ota_check(int fd, uint32_t id, JsonDocument& doc);
void h_ota_start(int fd, uint32_t id, JsonDocument& doc);
void h_ota_policy_set(int fd, uint32_t id, JsonDocument& doc);
void h_options_set(int fd, uint32_t id, JsonDocument& doc);
void h_settings_set(int fd, uint32_t id, JsonDocument& doc);

static int g_fail = 0, g_checks = 0;
#define CHECK(c, m) do { g_checks++; if (!(c)) { std::printf("FAIL: %s (line %d)\n", (m), __LINE__); g_fail++; } } while (0)

// heap_caps: every call counted; call number g_fail_at (1-based) fails, 0 = none
static int g_allocs = 0, g_fail_at = 0;
static bool fails() { return ++g_allocs == g_fail_at; }
void* heap_caps_malloc(size_t n, uint32_t) { return fails() ? nullptr : std::malloc(n); }
void* heap_caps_realloc(void* p, size_t n, uint32_t) { return fails() ? nullptr : std::realloc(p, n); }
void heap_caps_free(void* p) { std::free(p); }
int64_t esp_timer_get_time(void) { return 10000LL * 1000000; }   // uptime 10000 s

static std::vector<std::string> g_replies;
void ws_server_reply(int, const char* buf, size_t len) { g_replies.emplace_back(buf, len); }

static constexpr uint64_t kIeee = 0x00158D0007A1B2C3ULL;
static const char* kIeeeS = "0x00158D0007A1B2C3";

// The table: one device the hub has heard ask, with an update on offer from SONOFF's list
static otafeed::Info g_info;
static bool g_known = true;
bool ota_info_get(uint64_t ieee, OtaInfo* out) {
    if (!g_known || ieee != kIeee) return false;
    *out = g_info;
    return true;
}
static devota::Session g_session;
devota::Session device_ota_session() { return g_session; }

// The worker's request: what it was given, and what it answers (nullptr: queued)
struct Req { Job job; uint64_t ieee; };
static std::vector<Req> g_reqs;
static const char* g_answer = nullptr;
const char* ota_feed_request(Job job, uint64_t ieee) { g_reqs.push_back({job, ieee}); return g_answer; }

// The options store and the settings
struct Opt { uint64_t ieee; std::string json; };
static std::vector<Opt> g_opts;
static bool g_opts_ok = true;
bool device_options_set(uint64_t ieee, const char* json, size_t len) { g_opts.push_back({ieee, std::string(json, len)}); return g_opts_ok; }
static std::vector<std::string> g_settings;
bool system_apply_settings(const char* json, size_t len) { g_settings.emplace_back(json, len); return true; }

using Cmd = void (*)(int, uint32_t, JsonDocument&);
static std::string run(Cmd f, const char* req, int fd = 1) {   // the one reply to a request of id 5
    JsonDocument doc;
    deserializeJson(doc, req);
    g_replies.clear();
    f(fd, 5, doc);
    return g_replies.size() == 1 ? g_replies[0] : "(" + std::to_string(g_replies.size()) + " replies)";
}
static JsonDocument json_of(const std::string& s) {
    JsonDocument d;
    deserializeJson(d, s);
    return d;
}
static std::string err(const char* e) { return std::string(R"({"id":5,"ok":false,"err":")") + e + "\"}"; }
static const std::string kOk = R"({"id":5,"ok":true})";

int main() {
    g_info.ieee = kIeee;
    g_info.ident = true;
    g_info.manuf = 0x1286;
    g_info.type = 1;
    g_info.cur_ver = 0x00010002;
    g_info.seen_s = 9910;
    g_info.has_avail = true;
    g_info.avail.manuf = 0x1286;
    g_info.avail.type = 1;
    g_info.avail.version = 0x00010003;
    g_info.avail.size = 300000;
    g_info.check = otafeed::Check::Ok;
    g_info.checked_s = 9990;
    const std::string get = std::string(R"({"args":{"ieee":")") + kIeeeS + R"("}})";

    // ── device.ota.get ──
    {
        const JsonDocument d = json_of(run(h_ota_get, get.c_str()));
        CHECK(d["id"] == 5 && d["ok"] == true, "get: the envelope");
        const JsonObjectConst o = d["data"];
        CHECK(o["current"]["file_version"] == 0x00010002 && o["current"]["seen_s"] == 90 && o["current"]["manuf"] == 0x1286,
              "get: what the device runs");
        CHECK(o["available"]["file_version"] == 0x00010003 && o["available"]["source"] == "SONOFF" && o["available"]["size"] == 300000,
              "get: the update and its list");
        CHECK(o["check"]["state"] == "ok" && o["check"]["age_s"] == 10 && o["policy"] == "manual", "get: the check and the policy");
        CHECK(o["session"].isNull() && !o["session"].isUnbound(), "get: session null while the engine is idle");

        g_session.state = devota::State::Fetching;
        g_session.ieee = kIeee;
        g_session.h.manuf = 0x1286;
        g_session.h.image_type = 1;
        g_session.h.file_version = 0x00010003;
        g_session.h.total = 300000;
        g_session.since = 9970;
        const JsonDocument f = json_of(run(h_ota_get, get.c_str()));
        CHECK(f["data"]["session"]["state"] == "fetching" && f["data"]["session"]["ieee"] == kIeeeS &&
                  f["data"]["session"]["elapsed_s"] == 30 && f["data"]["session"]["pct"] == 0,
              "get: the engine's session while the image downloads");
        const std::string other = R"({"args":{"ieee":"0x00158D0000000002"}})";
        const JsonDocument x = json_of(run(h_ota_get, other.c_str()));
        CHECK(x["ok"] == true && x["data"]["current"].isNull() && x["data"]["available"].isNull() && x["data"]["session"]["ieee"] == kIeeeS,
              "get: a device the hub knows nothing of: empty, and the session is still another device's");
        g_session = devota::Session{};

        CHECK(run(h_ota_get, "{}") == err("bad ieee") && run(h_ota_get, R"({"args":{"ieee":""}})") == err("bad ieee") &&
                  run(h_ota_get, R"({"args":{"ieee":"zz"}})") == err("bad ieee"),
              "get: no ieee, an empty or a bad one");

        // whichever allocation fails, the answer is the whole reply or an error, never a cut one
        g_allocs = 0;
        g_fail_at = 0;
        const std::string whole = run(h_ota_get, get.c_str());
        const int total = g_allocs;
        CHECK(total > 1, "get: allocations in the document and in the reply");
        int cut = 0;
        for (int k = 1; k <= total; k++) {
            g_allocs = 0;
            g_fail_at = k;
            const std::string r = run(h_ota_get, get.c_str());
            if (r != whole && r != err("oom")) cut++;
        }
        g_fail_at = 0;
        CHECK(cut == 0, "get: out of memory answers oom, never cut JSON");
    }

    // ── device.ota.check and device.ota.start ──
    {
        g_reqs.clear();
        CHECK(run(h_ota_check, get.c_str()) == kOk && g_reqs.size() == 1 && g_reqs[0].job == Job::Check && g_reqs[0].ieee == kIeee,
              "check: queued, the worker is asked to check this device");
        CHECK(run(h_ota_start, get.c_str()) == kOk && g_reqs.size() == 2 && g_reqs[1].job == Job::Start && g_reqs[1].ieee == kIeee,
              "start: queued, the worker is asked to start this device");
        for (const char* code : {"no_source", "busy", "clock_not_set", "hub_busy", "radio_down", "no_update", "too_many"}) {
            g_answer = code;
            const std::string what = std::string("the worker's refusal ") + code + " is the answer, for check and start";
            CHECK(run(h_ota_check, get.c_str()) == err(code) && run(h_ota_start, get.c_str()) == err(code), what.c_str());
        }
        g_answer = nullptr;
        g_reqs.clear();
        CHECK(run(h_ota_check, "{}") == err("bad ieee") && run(h_ota_start, R"({"args":{"ieee":"0x0"}})") == err("bad ieee") &&
                  g_reqs.empty(),
              "check and start: no ieee or 0: refused, the worker is not asked");
    }

    // ── device.ota.policy.set ──
    {
        g_opts.clear();
        auto set = [&](const char* args) { return run(h_ota_policy_set, (std::string(R"({"args":{"ieee":")") + kIeeeS + "\"," + args + "}}").c_str()); };
        CHECK(set(R"("policy":"manual")") == kOk && g_opts.size() == 1 && g_opts[0].ieee == kIeee &&
                  g_opts[0].json == R"({"ota_policy":"manual"})",
              "policy.set manual: the options get ota_policy manual");
        CHECK(set(R"("policy":"auto","start":"02:00","end":"05:00")") == kOk && g_opts.size() == 2 &&
                  g_opts[1].json == R"({"ota_policy":"auto","ota_start":120,"ota_end":300})",
              "policy.set auto 02:00 to 05:00: the hub converts to minutes");
        CHECK(set(R"("policy":"auto","start":"22:30","end":"24:00")") == kOk && g_opts[2].json == R"({"ota_policy":"auto","ota_start":1350,"ota_end":1440})",
              "policy.set auto to 24:00");
        const size_t n = g_opts.size();
        CHECK(set(R"("policy":"sometimes")") == err("bad_policy") && set(R"("start":"02:00","end":"05:00")") == err("bad_policy") &&
                  set(R"("policy":null)") == err("bad_policy"),
              "policy.set: an unknown, a missing or a null policy is bad_policy");
        CHECK(set(R"("policy":"auto")") == err("bad_window") && set(R"("policy":"auto","start":"02:00","end":"02:00")") == err("bad_window") &&
                  set(R"("policy":"auto","start":"2:00","end":"05:00")") == err("bad_window") &&
                  set(R"("policy":"auto","start":"24:00","end":"05:00")") == err("bad_window") &&
                  set(R"("policy":"auto","start":120,"end":300)") == err("bad_window"),
              "policy.set: a missing, empty, misspelled or numeric window is bad_window");
        CHECK(g_opts.size() == n, "policy.set: a refused request never reaches the options");
        CHECK(run(h_ota_policy_set, R"({"args":{"policy":"manual"}})") == err("bad ieee") && g_opts.size() == n, "policy.set: no ieee");
        g_opts_ok = false;
        CHECK(set(R"("policy":"manual")") == err("options apply failed"), "policy.set: the options store refusing (not a paired device, or no save) is told");
        g_opts_ok = true;
    }

    // ── device.options.set: the update policy is for the hub's own page ──
    {
        const int kLan = 1, kCloud = REMOTE_VIRTUAL_FD;
        auto opt = [&](const char* body, int fd) {
            return run(h_options_set, (std::string(R"({"args":{"ieee":")") + kIeeeS + "\"," + body + "}}").c_str(), fd);
        };
        g_opts.clear();
        const std::string refused = err("local_only");
        CHECK(opt(R"("ota_policy":"auto","ota_start":120,"ota_end":300)", kCloud) == refused && g_opts.empty(),
              "options.set from the cloud link: the update policy is refused local_only, nothing stored");
        CHECK(opt(R"("ota_policy":"manual")", kCloud) == refused && opt(R"("ota_start":120)", kCloud) == refused &&
                  opt(R"("ota_end":300)", kCloud) == refused && g_opts.empty(),
              "options.set from the cloud link: any one of the three keys is refused, manual too");
        CHECK(opt(R"("ota_policy":"auto","ota_start":120,"ota_end":300)", kLan) == kOk && g_opts.size() == 1 &&
                  g_opts[0].json.find("ota_policy") != std::string::npos,
              "options.set from the hub's page: the update policy is stored");
        CHECK(opt(R"("transition":2)", kCloud) == kOk && g_opts.size() == 2 && g_opts[1].json.find("transition") != std::string::npos,
              "options.set from the cloud link: the other options still go through");
        CHECK(opt(R"("transition":2,"ota_policy":null)", kCloud) == refused && opt(R"("ota_start":null)", kCloud) == refused &&
                  opt(R"("ota_end":null)", kCloud) == refused && g_opts.size() == 2,
              "options.set from the cloud link: a null policy key counts as present, refused local_only with the rest");
    }

    // ── settings.set: the lists not confirmed yet are for the hub's own page ──
    {
        const int kLan = 1, kCloud = REMOTE_VIRTUAL_FD;
        g_settings.clear();
        CHECK(run(h_settings_set, R"({"args":{"ota_extra_feeds":true}})", kCloud) == err("local_only") && g_settings.empty(),
              "settings.set from the cloud link: ota_extra_feeds is refused local_only, nothing applied");
        CHECK(run(h_settings_set, R"({"args":{"ota_extra_feeds":false,"metrics_enabled":true}})", kCloud) == err("local_only") &&
                  g_settings.empty(),
              "settings.set from the cloud link: off is refused too, and the rest of the request with it");
        CHECK(run(h_settings_set, R"({"args":{"ota_extra_feeds":true}})", kLan) == kOk && g_settings.size() == 1 &&
                  g_settings[0] == R"({"ota_extra_feeds":true})",
              "settings.set from the hub's page: ota_extra_feeds is applied");
        CHECK(run(h_settings_set, R"({"args":{"metrics_enabled":true}})", kCloud) == kOk && g_settings.size() == 2,
              "settings.set from the cloud link: the other settings still go through");
        CHECK(run(h_settings_set, R"({"args":{"ota_extra_feeds":null,"metrics_enabled":true}})", kCloud) == kOk && g_settings.size() == 3,
              "settings.set from the cloud link: a null counts as absent");
    }

    std::printf("%s (%d of %d checks failed)\n", g_fail ? "FAILED" : "all ok", g_fail, g_checks);
    return g_fail;
}
