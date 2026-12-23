// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host check of the device's row in device.list and in the device.added / device.renamed pushes (see run.sh). A push is
// laid over the row a page or a remote client holds, so a push with an empty name took the name away.
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>
#include <ArduinoJson.h>
#include "esp_heap_caps.h"     // device_get's stub: allocations can fail
#include "esp_log.h"
#include "devlist_page.h"
#include "json_buf.h"
#include "psram_json.h"
#include "link_settings.h"
#include "event_bus.h"
#include "zhc_adapter.h"
#include "zigbee_pool.h"
#include "esp_zb_linkstat.h"

static int g_fail = 0, g_checks = 0;
#define CHECK(c, m) do { g_checks++; if (!(c)) { std::printf("FAIL: %s (line %d)\n", (m), __LINE__); g_fail++; } } while (0)

static int g_allocs_left = -1;   // >= 0: so many more allocations succeed
static bool fails() { return g_allocs_left == 0 || (g_allocs_left > 0 && g_allocs_left-- == 0); }
void* heap_caps_malloc(size_t n, uint32_t) { return fails() ? nullptr : std::malloc(n); }
void* heap_caps_realloc(void* p, size_t n, uint32_t) { return fails() ? nullptr : std::realloc(p, n); }
void heap_caps_free(void* p) { std::free(p); }

// The pool.
static std::vector<ZapDevice> g_pool;
static int g_lock_depth = 0;
void zigbee_pool_lock() { g_lock_depth++; }
void zigbee_pool_unlock() { g_lock_depth--; }
ZapDevice* pool_all() { return g_pool.data(); }
uint16_t pool_count() { return static_cast<uint16_t>(g_pool.size()); }
bool zigbee_pool_snapshot(uint64_t ieee, ZapDevice* out) {
    for (const ZapDevice& d : g_pool) if (d.ieee_addr == ieee) { *out = d; return true; }
    return false;
}

// The adapter and the link statistics.
static const char kLongModel[]  = "TS0601_illuminance_temperature_humidity_sensor_2";   // the longest registered one
static const char kLongVendor[] = "Dongguan Pinjia Technology Co.,LTD.";
static uint64_t g_offline = 0, g_weak = 0;
bool zhac_adapter_resolve_labels(const char* model_id, const char*, char* v, size_t vcap, char* m, size_t mcap, uint64_t) {
    if (std::strcmp(model_id, "TS0601")) return false;   // no definition: the device's own strings
    std::snprintf(v, vcap, "%s", kLongVendor);
    std::snprintf(m, mcap, "%s", kLongModel);
    return true;
}
bool zhac_adapter_device_offline(uint64_t ieee) { return ieee == g_offline; }
uint8_t esp_zb_linkstat_flags(uint64_t ieee) { return ieee == g_weak ? uint8_t(zblink::kLqi) : uint8_t(0); }

// The senders.
static constexpr int REMOTE_VIRTUAL_FD = -100;
static std::vector<std::string> g_replies;
void ws_server_reply(int, const char* buf, size_t len) { g_replies.emplace_back(buf, len); }
static int  g_tabs = 0;
static bool g_link = true;
int  ws_server_client_count() { return g_tabs; }
bool remote_client_is_running() { return g_link; }
struct Push { std::string event, data; };
static std::vector<Push> g_pushes;
static void ws_push(const char* event, JsonDocument& data) {
    CHECK(g_lock_depth == 0, "a push goes out with the pool lock released");
    std::string s;
    serializeJson(data, s);
    g_pushes.push_back({event, s});
}
[[maybe_unused]] static void push_event(const char* event, const char* payload, size_t len) { g_pushes.push_back({event, std::string(payload, len)}); }

[[maybe_unused]] static const char* TAG = "ws_bridge";
#include "ws_slice.inc"

static ZapDevice dev(uint64_t ieee, const char* name) {
    ZapDevice d{};
    d.ieee_addr = ieee;
    d.nwk_addr = 0x1234;
    d.protocol = PROTO_ZIGBEE;
    d.endpoint_count = 1;
    d.last_seen = 1760000000;
    d.link_quality = 180;
    d.battery_pct = 87;
    std::snprintf(d.friendly_name, sizeof(d.friendly_name), "%s", name);
    std::snprintf(d.model_id, sizeof(d.model_id), "TS0601");
    std::snprintf(d.manufacturer_name, sizeof(d.manufacturer_name), "_TZE200_abc");
    return d;
}

static std::string ask(int fd, const char* cursor = nullptr) {
    g_replies.clear();
    JsonDocument doc;
    if (cursor) doc["args"]["cursor"] = cursor;
    cmd_device_list(fd, 4294967295u, doc);
    CHECK(g_lock_depth == 0, "the pool lock is given back");
    return g_replies.size() == 1 ? g_replies[0] : std::string();
}
static std::string text(JsonVariantConst v) { std::string s; serializeJson(v, s); return s; }
static void join(uint64_t ieee) {   // as every publisher sends it: the address, the rest zero
    Event e{};
    e.type = EventType::DEVICE_JOIN;
    std::memcpy(e.data, &ieee, sizeof(ieee));
    g_pushes.clear();
    on_device_join(e);
}

int main() {
    const uint64_t kLamp = 0x00158D0000000001ull, kPlug = 0x00158D0000000002ull, kGone = 0x00158D0000000003ull, kAlarm = 0x4;
    const char* name = "Kitchen \"main\" \\ Кухня";
    g_pool = {dev(kLamp, name), dev(kGone, "Old lamp"), dev(kPlug, "Plug"), dev(kAlarm, "Alarm")};
    zap_dev_mark_removed(&g_pool[1]);
    std::snprintf(g_pool[2].model_id, sizeof(g_pool[2].model_id), "SP 120");   // no definition
    g_pool[3].protocol = PROTO_LOCAL;
    g_offline = kPlug;
    g_weak = kLamp;

    // ── The rows of the page's list ──
    JsonDocument page;
    CHECK(!deserializeJson(page, ask(5)) && page["id"] == 4294967295u && page["ok"] == true && page["data"].size() == 3,
          "device.list for the page: a bare array of the devices the hub has");
    JsonVariantConst lamp = page["data"][0], plug = page["data"][1], alarm = page["data"][2];
    CHECK(lamp["ieee"] == "0x00158D0000000001" && lamp["friendly"] == name && lamp["name"] == name, "a name with quotes, a backslash and Cyrillic");
    CHECK(lamp["model"] == kLongModel && lamp["vendor"] == kLongVendor && lamp["known"] == true && lamp["model_id"] == "TS0601" &&
          lamp["manufacturer"] == "_TZE200_abc", "the definition's labels whole, beside the device's own strings");
    CHECK(plug["model"] == "SP 120" && plug["vendor"] == "_TZE200_abc" && plug["known"] == false, "no definition: the device's own strings");
    CHECK(plug["offline"] == true && !lamp["offline"].is<bool>(), "offline only where it is");
    CHECK(lamp["weak"][0] == "lqi" && !plug["weak"].is<JsonArrayConst>(), "weak only where it is");
    CHECK(alarm["local"] == true && !lamp["local"].is<bool>(), "local only on the hub's own devices");

    // ── The remote link's page has the same rows ──
    JsonDocument cloud;
    CHECK(!deserializeJson(cloud, ask(REMOTE_VIRTUAL_FD)) && cloud["data"]["items"].size() == 3 && cloud["data"]["next_cursor"].isNull(),
          "device.list for the remote link: one page, no next_cursor");
    for (JsonVariantConst row : page["data"].as<JsonArrayConst>()) {
        bool same = false;
        for (JsonVariantConst r : cloud["data"]["items"].as<JsonArrayConst>()) same = same || text(r) == text(row);
        CHECK(same, "the remote link's row is the page's: offline, local and weak too");
    }

    // ── A known device announces itself (the power is back): the push has its name, not an empty one ──
    join(kLamp);
    CHECK(g_pushes.size() == 1 && g_pushes[0].event == "device.added" && g_pushes[0].data == text(lamp), "device.added is the device's list row");
    join(kGone);
    CHECK(g_pushes.empty(), "a device that left is not announced");
    join(0x99);
    CHECK(g_pushes.empty(), "nor one the hub does not have");
    g_link = false;
    join(kLamp);
    CHECK(g_pushes.empty(), "nobody listens: nothing is built");
    g_link = true;

    // ── A rename ──
    std::snprintf(g_pool[0].friendly_name, sizeof(g_pool[0].friendly_name), "Hall");
    g_pushes.clear();
    ws_push_device("device.renamed", kLamp);
    JsonDocument p;
    CHECK(g_pushes.size() == 1 && g_pushes[0].event == "device.renamed" && !deserializeJson(p, g_pushes[0].data) && p["name"] == "Hall" &&
          p["friendly"] == "Hall" && p["ieee"] == "0x00158D0000000001", "device.renamed carries the new name");

    // ── 200 devices in pages of 8 KB: each once, in IEEE order ──
    g_pool.clear();
    const std::string quotes(sizeof(ZapDevice::friendly_name) - 1, '"');   // escaping doubles them
    for (uint64_t i = 1; i <= 200; i++) g_pool.push_back(dev(i * 7919 % 211, i % 2 ? quotes.c_str() : "Lamp"));
    std::vector<uint64_t> got;
    std::string cursor;
    size_t pages = 0, longest = 0;
    do {
        const std::string r = ask(REMOTE_VIRTUAL_FD, cursor.empty() ? nullptr : cursor.c_str());
        longest = std::max(longest, r.size());
        JsonDocument d;
        if (deserializeJson(d, r) || d["data"]["items"].size() == 0) { CHECK(false, "a page is JSON with rows"); break; }
        for (JsonVariantConst row : d["data"]["items"].as<JsonArrayConst>()) got.push_back(std::strtoull(row["ieee"], nullptr, 16));
        cursor = d["data"]["next_cursor"] | "";
    } while (!cursor.empty() && ++pages < 100);
    std::vector<uint64_t> want;
    for (const ZapDevice& d : g_pool) want.push_back(d.ieee_addr);
    std::sort(want.begin(), want.end());
    CHECK(got == want, "every device once, in IEEE order");
    CHECK(longest < 8192 && longest > 7000, "each page fits the remote link's frame, and is not far from full");

    // ── Out of memory, wherever it strikes: an error, never a list with devices missing (a remote client would drop them) ──
    bool honest = true;
    int n = 0;
    for (;; n++) {
        g_allocs_left = n;
        const std::string r = ask(REMOTE_VIRTUAL_FD);
        g_allocs_left = -1;
        JsonDocument d;
        if (deserializeJson(d, r)) { honest = false; break; }
        if (d["ok"] == true) { honest = d["data"]["items"].size() > 10 && !d["data"]["next_cursor"].isNull(); break; }
    }
    CHECK(honest && n > 2, "no memory for a page: an error");

    std::printf("device_row: %s (%d checks, %d failed)\n", g_fail ? "FAILED" : "ALL PASSED", g_checks, g_fail);
    return g_fail != 0;
}
