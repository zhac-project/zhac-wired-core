// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host check of WS device.get (main/ws_bridge.cpp, z2m parity C2 fix round 1): a device may hold 255 keys of up to
// 47 characters with texts of up to 95 bytes, ~40 KB of JSON. The reply is that whole document, or an error when
// memory runs out -- never JSON cut at a fixed buffer. The real command is in slice_tu.cpp; here are its neighbours.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <ArduinoJson.h>
#include "esp_heap_caps.h"
#include "device_shadow.h"
#include "device_timer.h"
#include "zhc_adapter.h"
#include "zigbee_pool.h"

void h_device_get(int fd, uint32_t id, JsonDocument& doc);

static int g_fail = 0, g_checks = 0;
#define CHECK(c, m) do { g_checks++; if (!(c)) { std::printf("FAIL: %s (line %d)\n", (m), __LINE__); g_fail++; } } while (0)

// heap_caps: PSRAM allocations of g_fail_from bytes or more fail (0 = none); g_fail_all: every one fails.
static size_t g_fail_from = 0;
static bool   g_fail_all  = false;
static bool fails(size_t n) { return g_fail_all || (g_fail_from && n >= g_fail_from); }
void* heap_caps_malloc(size_t n, uint32_t) { return fails(n) ? nullptr : std::malloc(n); }
void* heap_caps_realloc(void* p, size_t n, uint32_t) { return fails(n) ? nullptr : std::realloc(p, n); }
void heap_caps_free(void* p) { std::free(p); }

static std::vector<std::string> g_replies;
void ws_server_reply(int, const char* buf, size_t len) { g_replies.emplace_back(buf, len); }

// The pool: one device.
static const uint64_t kIeee = 0x00158D0007A1B2C3ULL;
static ZapDevice g_dev{};
void zigbee_pool_lock() {}
void zigbee_pool_unlock() {}
ZapDevice* pool_find_by_ieee(uint64_t ieee) { return ieee == kIeee ? &g_dev : nullptr; }

// The shadow: g_attrs, handed out as device_shadow_copy_attrs does (a buffer the caller frees with free()).
static std::vector<ShadowAttr> g_attrs;
ShadowAttr* device_shadow_copy_attrs(uint64_t, uint16_t* count) {
    *count = static_cast<uint16_t>(g_attrs.size());
    if (g_attrs.empty()) return nullptr;
    auto* out = static_cast<ShadowAttr*>(std::malloc(g_attrs.size() * sizeof(ShadowAttr)));
    std::memcpy(out, g_attrs.data(), g_attrs.size() * sizeof(ShadowAttr));
    return out;
}
// Long texts (C10): a marker in the slot, the text in g_long by key (device_shadow_text's contract).
#include <map>
static std::map<std::string, std::string> g_long;
static std::map<std::string, bool> g_long_json;   // the decoder marked it JSON (C10 fix round 1)
// The attr.changed pushes (on_zcl_attr, slice_tu.cpp).
static std::vector<std::string> g_pushes;
void harness_push(const char*, const char* payload, size_t len, bool) { g_pushes.emplace_back(payload, len); }
#include "event_bus.h"
void h_on_zcl_attr(const Event& e);
bool device_shadow_text(uint64_t, const char* key, const char* str_val, ShadowText* out) {
    const size_t n = strnlen(str_val, ATTR_STR_MAX);
    if (n == kZclLongMarkLen && str_val[0] == kZclLongMark) {
        auto it = g_long.find(key);
        if (it == g_long.end()) return false;
        out->owned = strdup(it->second.c_str());
        out->s = out->owned;
        out->len = it->second.size();
        out->json = g_long_json[key];
        return true;
    }
    std::memcpy(out->small, str_val, n);
    out->small[n] = '\0';
    out->s = out->small;
    out->len = n;
    return true;
}
bool device_shadow_get_config(uint64_t, DeviceConfig*) { return false; }
uint16_t device_shadow_get_no_occupancy_since(uint64_t) { return 0; }
uint16_t device_shadow_get_transition_ds(uint64_t) { return 0xFFFF; }

// The adapter and the timers: a plain device with the exposes g_exposes, no gangs.
static std::string g_exposes = "[]";
// The definition labels, copied like the real one (cut at the caller's cap); empty = no definition. g_label_ieee =
// the device the last lookup was for.
static std::string g_label_vendor, g_label_model;
static uint64_t    g_label_ieee = 0;
bool zhac_adapter_resolve_labels(const char*, const char*, char* v, size_t vcap, char* m, size_t mcap, uint64_t ieee) {
    g_label_ieee = ieee;
    if (g_label_model.empty()) { v[0] = m[0] = 0; return false; }
    std::snprintf(v, vcap, "%s", g_label_vendor.c_str());
    std::snprintf(m, mcap, "%s", g_label_model.c_str());
    return true;
}
bool zhac_adapter_device_offline(uint64_t) { return false; }
uint16_t zhac_adapter_occupancy_timeout_default(const char*, const char*) { return 0; }
char* zhac_adapter_exposes_json(uint64_t, const char*, const char*, size_t* len) {
    auto* p = static_cast<char*>(heap_caps_malloc(g_exposes.size() + 1, MALLOC_CAP_SPIRAM));
    if (p) std::memcpy(p, g_exposes.c_str(), g_exposes.size() + 1);
    *len = p ? g_exposes.size() : 0;
    return p;
}
size_t device_timer_gangs(uint64_t, char (*)[ATTR_KEY_MAX], size_t, bool*) { return 0; }

static std::string key_of(int i) {   // 47 characters, all different
    char k[ATTR_KEY_MAX];
    std::snprintf(k, sizeof(k), "k%03d_%s", i, std::string(ATTR_KEY_MAX - 1 - 5, 'x').c_str());
    return k;
}

static std::string get() {
    g_replies.clear();
    JsonDocument doc;
    doc["args"]["ieee"] = "0x00158D0007A1B2C3";
    h_device_get(1, 42, doc);
    return g_replies.size() == 1 ? g_replies[0] : std::string("<" + std::to_string(g_replies.size()) + " replies>");
}

int main() {
    g_dev.ieee_addr = kIeee;
    std::snprintf(g_dev.friendly_name, sizeof(g_dev.friendly_name), "TRV");
    const std::string text(ATTR_STR_MAX - 1, 't');   // 95 bytes
    for (int i = 0; i < DEVICE_SHADOW_ATTR_MAX; i++) {
        ShadowAttr a{};
        std::snprintf(a.key, sizeof(a.key), "%s", key_of(i).c_str());
        a.val_type = VAL_STR;
        std::snprintf(a.str_val, sizeof(a.str_val), "%s", text.c_str());
        g_attrs.push_back(a);
    }

    // 320 keys (DEVICE_SHADOW_ATTR_MAX; 255 before W6-T2) of 47 characters with 95-byte texts: the whole document.
    {
        const std::string r = get();
        JsonDocument d;
        const bool parsed = !deserializeJson(d, r);
        CHECK(parsed, "a 320-key device: the reply is whole JSON");
        CHECK(parsed && d["id"] == 42 && d["ok"] == true, "  the answer to that request");
        CHECK(parsed && d["data"]["attrs"].size() == DEVICE_SHADOW_ATTR_MAX, "  with all 320 keys");
        CHECK(parsed && d["data"]["attrs"][key_of(DEVICE_SHADOW_ATTR_MAX - 1)] == text, "  and the last one whole");
        std::printf("device.get of a 320-key device: %zu bytes\n", r.size());
    }

    // Exposes over 2 KB (per-channel keys, settings, 60-value enums; round 2026-12-07 C4): on the page whole. They
    // went into a 2048-byte stack buffer, and a list that did not fit left the page with no exposes at all.
    {
        g_exposes = "[";
        for (int i = 0; i < 60; i++)
            g_exposes += (i ? ",{\"name\":\"" : "{\"name\":\"") + key_of(i) + "\",\"type\":\"binary\",\"access\":7}";
        g_exposes += "]";
        const std::string r = get();
        JsonDocument d;
        const bool parsed = !deserializeJson(d, r);
        CHECK(parsed && d["data"]["exposes"].size() == 60 && d["data"]["exposes"][59]["name"] == key_of(59),
              "exposes of 5 KB: all 60 rows on the page");
        std::printf("exposes on the page: %zu bytes\n", g_exposes.size());
        g_exposes = "[]";
    }

    // C10: a long text (its slot holds the marker) on the page whole; one whose text is gone, left out.
    {
        const std::vector<ShadowAttr> keep = g_attrs;
        g_attrs.clear();
        const std::string zones = "[" + std::string(900, 'z') + "]";
        g_long["native_zones"] = zones;
        for (const char* k : {"native_zones", "history"}) {
            ShadowAttr a{};
            std::snprintf(a.key, sizeof(a.key), "%s", k);
            a.val_type = VAL_STR;
            std::snprintf(a.str_val, sizeof(a.str_val), "%c%08x", kZclLongMark, 0x1234abcdu);
            g_attrs.push_back(a);
        }
        const std::string r = get();
        JsonDocument d;
        const bool parsed = !deserializeJson(d, r);
        CHECK(parsed && d["data"]["attrs"]["native_zones"] == zones, "a 902-byte text on the page whole");
        CHECK(parsed && !d["data"]["attrs"]["history"].is<const char*>() && d["data"]["attrs"].size() == 1,
              "  a text that is gone: left out, never its marker");
        // Fix round 1 (C10 ruling): a text the decoder marked JSON goes out as JSON (a z2m list / composite expose);
        // one that does not parse stays a string.
        g_long["native_zones"] = "[{\"zone_id\":1,\"name\":\"desk\"},{\"zone_id\":2}]";
        g_long_json["native_zones"] = true;
        g_long["history"] = "[1,2";
        g_long_json["history"] = true;
        const std::string rj = get();
        JsonDocument dj;
        const bool pj = !deserializeJson(dj, rj);
        CHECK(pj && dj["data"]["attrs"]["native_zones"].is<JsonArrayConst>() &&
                  dj["data"]["attrs"]["native_zones"][0]["name"] == "desk" && dj["data"]["attrs"]["native_zones"].size() == 2,
              "a JSON-marked text on the page as a JSON array");
        CHECK(pj && dj["data"]["attrs"]["history"] == "[1,2", "  JSON that does not parse: shown as its text");
        g_long.clear();
        g_long_json.clear();
        g_attrs = keep;
    }

    // Fix round 2 (N1): a device can forge the JSON mark. JSON whose strings (or keys) hold a control byte once
    // decoded goes out as its text -- the hub never emits a raw control byte; quotes and backslashes survive.
    {
        const std::vector<ShadowAttr> keep = g_attrs;
        g_attrs.clear();
        const std::map<std::string, std::string> texts = {
            {"ctl", "[\"a\\u0001b\"]"}, {"ctlkey", "{\"a\\u001e\":1}"}, {"quoted", "[\"q\\\"x\\\\y\"]"}};
        for (const auto& [k, v] : texts) {
            g_long[k] = v;
            g_long_json[k] = true;
            ShadowAttr a{};
            std::snprintf(a.key, sizeof(a.key), "%s", k.c_str());
            a.val_type = VAL_STR;
            std::snprintf(a.str_val, sizeof(a.str_val), "%c%08x", kZclLongMark, 0x1234abcdu);
            g_attrs.push_back(a);
        }
        const std::string r = get();
        bool clean = true;
        for (unsigned char c : r) clean &= c >= 0x20;
        JsonDocument d;
        const bool parsed = !deserializeJson(d, r);
        CHECK(clean, "no raw control byte anywhere in the reply");
        CHECK(parsed && d["data"]["attrs"]["ctl"] == texts.at("ctl") && d["data"]["attrs"]["ctlkey"] == texts.at("ctlkey"),
              "  JSON with a control character in a string or key: shown as its text");
        CHECK(parsed && d["data"]["attrs"]["quoted"][0] == "q\"x\\y", "  quotes and backslashes in JSON survive");

        // The attr.changed push (WS and the cloud) takes the same path.
        g_pushes.clear();
        auto push_of = [](const char* key) {
            Event e{};
            e.type = EventType::ZCL_ATTR;
            auto& z = *reinterpret_cast<ZclAttrEvent*>(e.data);
            z.ieee = kIeee;
            std::snprintf(z.key, sizeof(z.key), "%s", key);
            z.val_type = VAL_STR;
            std::snprintf(z.str_val, sizeof(z.str_val), "%c%08x", kZclLongMark, 0x1234abcdu);
            h_on_zcl_attr(e);
        };
        g_long["native_zones"] = "[{\"zone_id\":1}]";
        g_long_json["native_zones"] = true;
        push_of("native_zones");
        push_of("ctl");
        JsonDocument p0, p1;
        CHECK(g_pushes.size() == 2 && !deserializeJson(p0, g_pushes[0]) && p0["value"][0]["zone_id"] == 1,
              "attr.changed carries a JSON-marked text as JSON");
        bool pclean = g_pushes.size() == 2;
        for (unsigned char c : g_pushes.size() == 2 ? g_pushes[1] : std::string()) pclean &= c >= 0x20;
        CHECK(pclean && !deserializeJson(p1, g_pushes[1]) && p1["value"] == texts.at("ctl"),
              "  and one with a control character as its text, no raw control byte");
        g_long.clear();
        g_long_json.clear();
        g_attrs = keep;
    }

    // Task 66: the definition's model / vendor labels come whole (a z2m model is up to 48 characters, a vendor 35),
    // and the lookup is for this device (its ieee picks the definition by the kept application version).
    {
        const auto keep = g_attrs;
        g_attrs.clear();
        g_label_model  = "TS0601_illuminance_temperature_humidity_sensor_2";   // 48
        g_label_vendor = "Dongguan Pinjia Technology Co.,LTD.";                // 35
        JsonDocument d;
        const bool parsed = !deserializeJson(d, get());
        CHECK(parsed && d["data"]["model"] == g_label_model, "a 48-character model name: shown whole");
        CHECK(parsed && d["data"]["vendor"] == g_label_vendor, "a 35-character vendor name: shown whole");
        CHECK(g_label_ieee == kIeee, "the label lookup gets the device's ieee");
        g_label_model.clear();
        g_label_vendor.clear();
        g_attrs = keep;
    }

    // Out of memory: an error, never a cut document.
    for (const size_t from : {size_t(32 * 1024), size_t(0)}) {
        g_fail_from = from;
        g_fail_all  = from == 0;
        const std::string r = get();
        g_fail_from = 0;
        g_fail_all  = false;
        JsonDocument d;
        CHECK(!deserializeJson(d, r) && d["id"] == 42 && d["ok"] == false && d["err"].is<const char*>(),
              from ? "large blocks fail: an error reply" : "every allocation fails: an error reply");
    }

    std::printf("%s (%d of %d checks failed)\n", g_fail ? "FAILED" : "passed", g_fail, g_checks);
    return g_fail;
}
