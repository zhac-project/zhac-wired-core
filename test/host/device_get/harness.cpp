// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host check of WS device.get (main/ws_bridge.cpp, z2m parity C2 fix round 1): a device may hold 255 keys of up to
// 47 characters with texts of up to 95 bytes, ~40 KB of JSON. The reply is that whole document, or an error when
// memory runs out -- never JSON cut at a fixed buffer. The real command is in slice_tu.cpp; here are its neighbours.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>
#include <ArduinoJson.h>
#include "esp_heap_caps.h"
#include "device_shadow.h"
#include "device_timer.h"
#include "zhc_adapter.h"
#include "zigbee_diagnostics.h"
#include "zigbee_pool.h"
#include "esp_zb_linkstat.h"
#include "ota_feed.h"   // R10: OtaInfo, ota_info_get (faked below)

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
// The pool lock counts its depth: the support classifier must run with it released (its synth may refill from the pool).
static int g_lock_depth = 0;
void zigbee_pool_lock() { g_lock_depth++; }
void zigbee_pool_unlock() { g_lock_depth--; }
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
static std::string g_push_name;     // the last one's event name
static bool g_push_cloud = false;   // and whether the cloud gets it
void harness_push(const char* event, const char* payload, size_t len, bool to_cloud) {
    g_push_name = event;
    g_push_cloud = to_cloud;
    g_pushes.emplace_back(payload, len);
}
#include "event_bus.h"
void h_on_zcl_attr(const Event& e);
void h_on_attr_removed(const Event& e);
bool device_shadow_get_attr(uint64_t, const char* key, ShadowAttr* out) {
    for (const ShadowAttr& a : g_attrs)
        if (!std::strncmp(a.key, key, sizeof(a.key))) { *out = a; return true; }
    return false;
}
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
static uint32_t g_throttle_ms = 0;   // 0 = the device has no shadow entry, so no config
bool device_shadow_get_config(uint64_t, DeviceConfig* out) {
    if (!g_throttle_ms) return false;
    *out = DeviceConfig{};
    out->throttle_ms = g_throttle_ms;
    return true;
}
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

// R4: the support classifier, the application version the hub kept and the device's own log of unhandled frames.
static zhac_support_t                 g_support = ZHAC_SUPPORT_DEFINITION;
static std::vector<zhac_support_gap_t> g_gaps;
static int                            g_app_version = -1;
static std::vector<ZbDevUnhandled>    g_unhandled;
static int      g_support_calls = 0, g_support_depth = -1, g_log_calls = 0, g_log_depth = -1;
static uint64_t g_support_ieee = 0, g_log_ieee = 0;
zhac_support_t zhac_adapter_support(const ZapDevice* dev, zhac_support_gap_t gaps[ZHAC_SUPPORT_GAPS_MAX], size_t* n) {
    g_support_calls++;
    g_support_depth = g_lock_depth;
    g_support_ieee  = dev->ieee_addr;
    *n = std::min<size_t>(g_gaps.size(), ZHAC_SUPPORT_GAPS_MAX);
    for (size_t i = 0; i < *n; i++) gaps[i] = g_gaps[i];
    return g_support;
}
int zhac_adapter_app_version(uint64_t) { return g_app_version; }
uint16_t zb_diag_device_snapshot(uint64_t ieee, ZbDevUnhandled* out, uint16_t max) {
    g_log_calls++;
    g_log_depth = g_lock_depth;
    g_log_ieee  = ieee;
    const uint16_t n = static_cast<uint16_t>(std::min<size_t>(g_unhandled.size(), max));
    for (uint16_t i = 0; i < n; i++) out[i] = g_unhandled[i];
    return n;
}

// R8: the hub's link statistics for the device: g_link_known = an entry exists.
static bool     g_link_known = false;
static LinkView g_link{};
static int      g_link_calls = 0;
static uint64_t g_link_ieee = 0;
bool esp_zb_linkstat_get(uint64_t ieee, LinkView* out) {
    g_link_calls++;
    g_link_ieee = ieee;
    if (!g_link_known) return false;
    *out = g_link;
    return true;
}

// R10: what the update table and the engine hold for the device (ota_fields, ota_json.h): g_ota_known = a table entry exists.
static bool     g_ota_known = false;
static otafeed::Info g_ota;
static int      g_ota_calls = 0;
bool ota_info_get(uint64_t ieee, OtaInfo* out) {
    g_ota_calls++;
    if (!g_ota_known || ieee != g_ota.ieee) return false;
    *out = g_ota;
    return true;
}
static devota::Session g_ota_session;
devota::Session device_ota_session() { return g_ota_session; }
int64_t esp_timer_get_time(void) { return 5000LL * 1000000; }   // uptime 5000 s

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

        // A value the hub dropped (Re-interview, a deleted alarm profile): the page and the cloud drop it too.
        Event gone{};
        gone.type = EventType::ATTR_REMOVED;
        auto& gz = *reinterpret_cast<ZclAttrEvent*>(gone.data);
        gz.ieee = kIeee;
        std::strcpy(gz.key, "state\"1");
        g_pushes.clear();
        h_on_attr_removed(gone);
        JsonDocument p2;
        char ieee_s[20];
        std::snprintf(ieee_s, sizeof(ieee_s), "0x%016llX", static_cast<unsigned long long>(kIeee));
        CHECK(g_pushes.size() == 1 && g_push_name == "attr.removed" && g_push_cloud && !deserializeJson(p2, g_pushes[0]) &&
                  p2.as<JsonObject>().size() == 2 && p2["ieee"] == ieee_s && p2["key"] == "state\"1",
              "attr.removed: the device and the key, to the page and the cloud");
        std::strcpy(gz.key, "ctl");
        g_pushes.clear();
        h_on_attr_removed(gone);
        CHECK(g_pushes.empty(), "  not when the value has come again meanwhile (its attr.changed may go out first)");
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

    // The report throttle in force, so the page's Options tab shows what was saved; 0 = off, also with no config yet.
    {
        JsonDocument d;
        CHECK(!deserializeJson(d, get()) && d["data"]["throttle_ms"] == 0, "no throttle: 0");
        g_throttle_ms = 3600000;
        CHECK(!deserializeJson(d, get()) && d["data"]["throttle_ms"] == 3600000, "a saved throttle comes back");
        g_throttle_ms = 0;
    }

    // R4: support status. The classifier and the device log are fakes (above); what is checked is the document.
    {
        const std::vector<ShadowAttr> keep = g_attrs;
        auto attr = [](const char* key, const char* str = "x") {
            ShadowAttr a{};
            std::snprintf(a.key, sizeof(a.key), "%s", key);
            a.val_type = VAL_STR;
            std::snprintf(a.str_val, sizeof(a.str_val), "%s", str);
            return a;
        };
        auto gap = [](uint8_t reason, uint8_t ep = 0, uint16_t cluster = 0, uint16_t count = 0) {
            zhac_support_gap_t g{};
            g.reason = reason; g.ep = ep; g.cluster = cluster; g.count = count;
            return g;
        };
        auto out_gap = [](uint8_t ep, std::initializer_list<uint16_t> ids) {
            zhac_support_gap_t g{};
            g.reason = ZHAC_GAP_OUTPUT_CLUSTERS; g.ep = ep;
            for (uint16_t c : ids) g.clusters[g.count++] = c;
            return g;
        };
        auto entry = [](uint16_t cluster, uint16_t count, bool is_cmd, bool has_id, uint16_t id, bool has_mfr, uint16_t mfr) {
            ZbDevUnhandled u{};
            u.cluster_id = cluster; u.count = count;
            u.f.is_cmd = is_cmd; u.f.has_id = has_id; u.f.id = id; u.f.has_mfr = has_mfr; u.f.mfr = mfr;
            return u;
        };
        auto json_of = [](JsonVariantConst v) { std::string o; serializeJson(v, o); return o; };
        // Back to one plain device with no shadow keys.
        auto plain = [&] {
            g_attrs.clear();
            g_dev.protocol = PROTO_ZIGBEE;
            g_dev.endpoint_count = 0;
            g_dev.interview_state = 0;
            std::memset(g_dev.clusters, 0, sizeof(g_dev.clusters));
            std::memset(g_dev.clusters_out, 0, sizeof(g_dev.clusters_out));
            g_support = ZHAC_SUPPORT_DEFINITION;
            g_gaps.clear();
            g_unhandled.clear();
            g_app_version = -1;
            g_support_calls = g_log_calls = 0;
            g_support_depth = g_log_depth = -1;
            g_support_ieee = g_log_ieee = 0;
        };

        // support_fields_mapped: the classifier's gaps in its order, then the Tuya datapoints, then the device's log.
        plain();
        g_support = ZHAC_SUPPORT_GENERIC_PARTIAL;
        g_gaps = {gap(ZHAC_GAP_UNMAPPED_CLUSTER, 1, 0x0702), out_gap(1, {6, 8}), gap(ZHAC_GAP_SYNTH_LIMIT, 2, 6),
                  gap(ZHAC_GAP_MORE, 0, 0, 80)};
        for (const char* k : {"dp_101", "dp_7", "dp_256", "dp_1_l1", "dp_x", "state"}) g_attrs.push_back(attr(k));
        g_unhandled = {entry(0xFC11, 12, false, true, 0x00F7, true, 0x115F), entry(0x0006, 1, true, false, 0, false, 0)};
        g_app_version = 70;
        g_dev.interview_state = static_cast<uint8_t>(InterviewState::IDENTITY_READY);
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            JsonVariantConst D = d["data"];
            CHECK(parsed && D["support"] == "generic_partial", "support: the classifier's level by name");
            CHECK(parsed && D["support_gaps"].is<JsonArrayConst>() && D["support_gaps"].size() == 7,
                  "support_gaps: the classifier's four, the datapoints and the log's two");
            if (parsed && D["support_gaps"].size() == 7) {
                const char* want[7] = {
                    R"({"reason":"unmapped_cluster","ep":1,"cluster":1794})",
                    R"({"reason":"output_clusters","ep":1,"clusters":[6,8]})",
                    R"({"reason":"synth_limit","ep":2,"cluster":6})",
                    R"({"reason":"more","count":80})",
                    R"({"reason":"tuya_dp","dps":[7,101]})",
                    R"({"reason":"unhandled","cluster":64529,"kind":"attr","id":247,"mfr":4447,"count":12})",
                    R"({"reason":"unhandled","cluster":6,"kind":"cmd","count":1})"};
                for (int i = 0; i < 7; i++) CHECK(json_of(D["support_gaps"][i]) == want[i], want[i]);
            }
            CHECK(parsed && D["interview"] == "identity_ready", "interview: the state by name");
            CHECK(parsed && D["app_version"] == 70, "app_version: the kept one");
            CHECK(g_support_ieee == kIeee && g_log_ieee == kIeee, "the classifier and the log are asked for this device");
        }
        g_app_version = -1;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["app_version"].isNull() && d["data"]["support"] == "generic_partial",
                  "no kept application version: app_version left out");
        }

        // The five interview states, and one out of range.
        {
            const char* names[5] = {"none", "topology_ready", "identity_pending", "identity_ready", "failed"};
            for (uint8_t st = 0; st < 6; st++) {
                g_dev.interview_state = st == 5 ? 9 : st;
                JsonDocument d;
                const bool parsed = !deserializeJson(d, get());
                if (st < 5) CHECK(parsed && d["data"]["interview"] == names[st], names[st]);
                else CHECK(parsed && d["data"]["interview"].isNull(), "an interview state out of range: left out");
            }
        }

        // An identity that is not ready: the one gap with only its reason.
        plain();
        g_support = ZHAC_SUPPORT_UNKNOWN;
        g_gaps = {gap(ZHAC_GAP_INTERVIEW_INCOMPLETE)};
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["support"] == "unknown" &&
                      json_of(d["data"]["support_gaps"]) == R"([{"reason":"interview_incomplete"}])",
                  "unknown: the interview_incomplete gap, reason only");
        }

        // clusters_out_rows: rows parallel to eps / clusters.
        plain();
        g_dev.endpoint_count = 2;
        g_dev.endpoints[0] = 1;
        g_dev.endpoints[1] = 2;
        g_dev.clusters[0][0] = 0x0006;
        g_dev.clusters_out[0][0] = 0x0019;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && json_of(d["data"]["clusters_out"]) == "[[25],[]]", "clusters_out: [[25],[]] for out {0x19} and none");
            CHECK(parsed && json_of(d["data"]["clusters"]) == "[[6],[]]", "  clusters unchanged");
        }

        // local_device_has_no_support: the hub's own devices have no definition.
        plain();
        g_dev.protocol = PROTO_LOCAL;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["local"] == true && d["data"]["support"].isNull() &&
                      d["data"]["support_gaps"].isNull() && d["data"]["interview"].isNull() && d["data"]["app_version"].isNull(),
                  "a hub-local device: no support, support_gaps, interview or app_version");
            CHECK(g_support_calls == 0 && g_log_calls == 0, "  and the classifier and the log were not asked");
            CHECK(parsed && d["data"]["secret_keys"].is<JsonArrayConst>() && d["data"]["clusters_out"].is<JsonArrayConst>(),
                  "  secret_keys and clusters_out still sent");
        }

        // support_runs_outside_the_pool_lock; and the lock is balanced.
        plain();
        g_support = ZHAC_SUPPORT_GENERIC_COMPLETE;
        (void)get();
        CHECK(g_support_calls == 1 && g_support_depth == 0, "the classifier runs with the pool lock released");
        CHECK(g_log_calls == 1 && g_log_depth == 0, "  and so does the device log's read");
        CHECK(g_lock_depth == 0, "  the pool lock is balanced after the reply");

        // secret_keys_named: the key is copied, not kept by pointer into the shadow copy freed before the reply is
        // written (ASan reads the freed buffer if it is).
        plain();
        g_attrs.push_back(attr("pin_code_l1", "1234"));
        g_attrs.push_back(attr("state", "ON"));
        g_attrs.push_back(attr("action_code", "9"));
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && json_of(d["data"]["secret_keys"]) == R"(["pin_code_l1","action_code"])",
                  "secret_keys names the keys that zcl_attr_key_is_secret flags");
            CHECK(parsed && json_of(d["data"]["support_gaps"]) == "[]", "  no datapoints, no log: support_gaps empty, no tuya_dp");
        }
        plain();
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && json_of(d["data"]["secret_keys"]) == "[]", "no secret key: secret_keys is []");
        }

        // worst_case_device_reply_whole: 8 endpoints of 12 + 12 clusters, 17 gaps, 8 log entries with mfr, 64 raw
        // datapoints among the 320 keys; sized by measureJson, never cut.
        plain();
        g_attrs = keep;
        for (int i = 0; i < 64; i++) std::snprintf(g_attrs[i].key, sizeof(g_attrs[i].key), "dp_%d", i);
        g_dev.endpoint_count = 8;
        for (int e = 0; e < 8; e++) {
            g_dev.endpoints[e] = static_cast<uint8_t>(e + 1);
            for (int c = 0; c < ZAP_CLUSTERS_PER_EP; c++) {
                g_dev.clusters[e][c]     = static_cast<uint16_t>(0x0100 + e * 16 + c);
                g_dev.clusters_out[e][c] = static_cast<uint16_t>(0x0200 + e * 16 + c);
            }
        }
        g_support = ZHAC_SUPPORT_GENERIC_PARTIAL;
        for (int i = 0; i < 16; i++)
            g_gaps.push_back(out_gap(static_cast<uint8_t>(i % 8 + 1), {0x0200, 0x0201, 0x0202, 0x0203, 0x0204, 0x0205, 0x0206,
                                                                       0x0207, 0x0208, 0x0209, 0x020A, 0x020B}));
        g_gaps.push_back(gap(ZHAC_GAP_MORE, 0, 0, 9));
        for (int i = 0; i < 8; i++)
            g_unhandled.push_back(entry(static_cast<uint16_t>(0xFC00 + i), 65535, i & 1, true, static_cast<uint16_t>(0xFF00 + i), true, 0x115F));
        g_app_version = 255;
        g_dev.interview_state = static_cast<uint8_t>(InterviewState::IDENTITY_READY);
        {
            const std::string r = get();
            JsonDocument d;
            const bool parsed = !deserializeJson(d, r);
            CHECK(parsed && d["id"] == 42 && d["ok"] == true, "worst case: the reply is whole JSON");
            CHECK(parsed && d["data"]["support_gaps"].size() == 26, "  26 gaps: 17 static, the datapoints, 8 logged");
            CHECK(parsed && d["data"]["clusters_out"].size() == 8 && d["data"]["clusters_out"][7].size() == 12,
                  "  clusters_out: 8 rows of 12");
            CHECK(parsed && d["data"]["clusters"].size() == 8 && d["data"]["clusters"][7].size() == 12, "  clusters: 8 rows of 12");
            CHECK(parsed && d["data"]["attrs"].size() == DEVICE_SHADOW_ATTR_MAX, "  attrs: all 320 keys");
            CHECK(parsed && d["data"]["support_gaps"][16]["reason"] == "more" &&
                      d["data"]["support_gaps"][17]["reason"] == "tuya_dp" && d["data"]["support_gaps"][17]["dps"].size() == 64 &&
                      d["data"]["support_gaps"][25]["id"] == 0xFF07,
                  "  the order holds at the limit: 17 static, tuya_dp with 64 ids, the log's last");
            std::printf("device.get of the worst-case device: %zu bytes\n", r.size());
        }
        plain();
        g_attrs = keep;
    }

    // R8: the link object. A Zigbee device the hub has statistics for carries `link`; one it has none for does not.
    {
        auto json_of = [](JsonVariantConst v) { std::string o; serializeJson(v, o); return o; };
        const std::vector<ShadowAttr> keep = g_attrs;
        g_attrs.clear();
        g_dev.protocol = PROTO_ZIGBEE;

        // device_get_has_link_object: every key, the counters as the 24 h sums, `weak` by name.
        g_link_known = true;
        g_link = LinkView{};
        g_link.have_rx = true;
        g_link.rssi = -78; g_link.rssi_avg = -80; g_link.lqi = 82; g_link.heard_s = 14;
        g_link.polled = true; g_link.hop_known = true; g_link.direct = true; g_link.last_hop = 0;
        g_link.s = zblink::Sum{137, 3, 2, 0};
        g_link.flags = zblink::kLqi | zblink::kRoutes;
        g_link_calls = 0;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["ok"] == true, "a device with link statistics: the reply is whole JSON");
            CHECK(parsed && json_of(d["data"]["link"]) ==
                      R"({"rssi":-78,"rssi_avg":-80,"lqi":82,"heard_s":14,"direct":true,"last_hop":0,"route_changes":2,)"
                      R"("deliveries":140,"failed":3,"rejoins":0,"weak":["lqi","routes"]})",
                  "link: signal, hop, the 24 h counters (deliveries = sends confirmed or given up on) and weak by name");
            CHECK(g_link_calls == 1 && g_link_ieee == kIeee, "  the statistics are read once, for this device");
            // device.get's other keys are as before
            CHECK(parsed && d["data"]["lqi"].is<int>() && d["data"]["ieee"] == "0x00158D0007A1B2C3", "  the rest of the document is there");
        }
        // a relayed device: the last hop is the relay's short address; not direct; nothing weak is an empty array.
        g_link.direct = false; g_link.last_hop = 0x4F2A; g_link.flags = 0;
        g_link.s = zblink::Sum{0, 0, 0, 5};
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["link"]["direct"] == false && d["data"]["link"]["last_hop"] == 0x4F2A,
                  "a routed device: direct false, last_hop the relay's short address");
            CHECK(parsed && d["data"]["link"]["weak"].is<JsonArrayConst>() && d["data"]["link"]["weak"].size() == 0 &&
                      d["data"]["link"]["rejoins"] == 5 && d["data"]["link"]["deliveries"] == 0 && d["data"]["link"]["failed"] == 0,
                  "  nothing weak: `weak` is still there, empty; the counters are zero or the sums");
        }

        // a routed device no route record names (the hub's tables say nothing of its relay): direct is false, there is no
        // last_hop (the hub does not know it; it must not say 0 = "the hub itself").
        g_link.hop_known = false; g_link.direct = false; g_link.last_hop = 0;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["link"]["direct"] == false && d["data"]["link"]["last_hop"].isNull(),
                  "a routed device without a route record: direct false, no last_hop");
        }

        // device_get_link_before_first_frame_omits_rssi: no frame since boot, no poll yet: only the counters and weak.
        g_link = LinkView{};
        g_link.s = zblink::Sum{0, 0, 1, 0};
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && json_of(d["data"]["link"]) == R"({"route_changes":1,"deliveries":0,"failed":0,"rejoins":0,"weak":[]})",
                  "no frame and no poll yet: no rssi, rssi_avg, lqi, heard_s, direct or last_hop");
        }
        // a frame but no poll: the signal keys without the hop (direct is not known yet); a poll but no frame: the hop
        // without the signal.
        g_link.have_rx = true; g_link.rssi = -60; g_link.rssi_avg = -61; g_link.lqi = 100; g_link.heard_s = 0;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["link"]["rssi"] == -60 && d["data"]["link"]["heard_s"] == 0 &&
                      d["data"]["link"]["direct"].isNull() && d["data"]["link"]["last_hop"].isNull(),
                  "a frame but no poll yet: the signal keys, no direct or last_hop");
        }
        g_link.have_rx = false; g_link.polled = true; g_link.hop_known = true; g_link.direct = true;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["link"]["rssi"].isNull() && d["data"]["link"]["lqi"].isNull() &&
                      d["data"]["link"]["direct"] == true && d["data"]["link"]["last_hop"] == 0,
                  "a poll but no frame yet: direct and last_hop, no signal keys");
        }

        // device_get_without_entry_has_no_link
        g_link_known = false;
        g_link_calls = 0;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["ok"] == true && d["data"]["link"].isNull() && d["data"]["support"].is<const char*>(),
                  "a device the statistics hold nothing for: no link key, the rest unchanged");
            CHECK(g_link_calls == 1, "  (it was asked)");
        }

        // a hub-local device is never asked.
        g_link_known = true;
        g_link_calls = 0;
        g_dev.protocol = PROTO_LOCAL;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["local"] == true && d["data"]["link"].isNull() && g_link_calls == 0,
                  "a hub-local device: no link, the statistics are not asked");
        }
        g_dev.protocol = PROTO_ZIGBEE;
        g_link_known = false;
        g_attrs = keep;

        // R10: the `ota` object of a Zigbee device, from the update table; the engine's session is not part of it.
        g_ota_known = false;
        g_ota_calls = 0;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["ota"]["policy"] == "manual" && d["data"]["ota"]["current"].isNull() &&
                      d["data"]["ota"]["available"].isNull() && d["data"]["ota"]["check"]["state"] == "idle",
                  "ota: a device the hub holds nothing for: manual, nothing known, no check");
            CHECK(g_ota_calls == 1, "  (the table was asked once)");
        }
        g_ota.ieee = kIeee;
        g_ota.ident = true;
        g_ota.manuf = 0x1286;
        g_ota.type = 1;
        g_ota.cur_ver = 0x00010002;
        g_ota.seen_s = 4900;
        g_ota.has_avail = true;
        g_ota.avail.manuf = 0x1286;
        g_ota.avail.type = 1;
        g_ota.avail.version = 0x00010003;
        g_ota.avail.size = 300000;
        g_ota.check = otafeed::Check::Ok;
        g_ota.checked_s = 4990;
        g_ota.has_policy = true;
        g_ota.pol = otapol::Policy{true, 120, 300};
        g_ota_known = true;
        g_ota_session.state = devota::State::Sending;
        g_ota_session.ieee = kIeee;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["ota"]["current"]["file_version"] == 0x00010002 && d["data"]["ota"]["current"]["seen_s"] == 100 &&
                      d["data"]["ota"]["available"]["file_version"] == 0x00010003 && d["data"]["ota"]["available"]["source"] == "SONOFF" &&
                      d["data"]["ota"]["check"]["state"] == "ok" && d["data"]["ota"]["policy"] == "auto" &&
                      d["data"]["ota"]["start"] == "02:00" && d["data"]["ota"]["end"] == "05:00",
                  "ota: what the device runs, the update and its list, the check, and the window");
            CHECK(parsed && d["data"]["ota"]["session"].isUnbound(), "  no session in device.get: that is device.ota.get's");
        }
        g_ota_known = false;
        g_ota_session = devota::Session{};
        g_dev.protocol = PROTO_LOCAL;
        g_ota_calls = 0;
        {
            JsonDocument d;
            const bool parsed = !deserializeJson(d, get());
            CHECK(parsed && d["data"]["local"] == true && d["data"]["ota"].isUnbound() && g_ota_calls == 0,
                  "a hub-local device: no ota, the update table is not asked");
        }
        g_dev.protocol = PROTO_ZIGBEE;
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
