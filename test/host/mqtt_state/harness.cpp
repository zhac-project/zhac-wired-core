// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Fakes for mqtt_glue.cpp's per-device state publisher: a one-device shadow, the MQTT client and the
// Home Assistant bridge. See run.sh.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <ArduinoJson.h>

#include "device_shadow.h"   // ShadowAttr (FreeRTOS from the shadow's host stubs)
#include "device_timer.h"    // kDeviceTimerMaxGangs (main/)
#include "devlist_page.h"    // kDeviceLabelCap (main/)
#include "esp_heap_caps.h"   // the same stubs: malloc; g_stub_spiram_fail makes PSRAM allocations fail
#include "event_bus.h"       // Event, ZclAttrEvent
#include "ha_bridge.h"       // HaDeviceSnapshot (with_device)
#include "ha_discovery.h"    // ha::state_retained, ha::x100_to_json
#include "psram_json.h"      // the real PSRAM allocator (main/), on the stub above
#include "json_text.h"       // JSON-marked texts as JSON (main/)
#include "zhc_adapter.h"

#define ESP_LOGW(tag, ...) ((void)(tag))
[[maybe_unused]] static const char* TAG = "mqtt_glue";

static std::vector<ShadowAttr> g_shadow;
ShadowAttr* device_shadow_copy_attrs(uint64_t, uint16_t* count) {
    *count = static_cast<uint16_t>(g_shadow.size());
    if (g_shadow.empty()) return nullptr;
    auto* out = static_cast<ShadowAttr*>(std::malloc(g_shadow.size() * sizeof(ShadowAttr)));
    std::memcpy(out, g_shadow.data(), g_shadow.size() * sizeof(ShadowAttr));
    return out;
}

struct Pub { std::string topic, payload; bool retain; };
static std::vector<Pub> g_pubs;
static bool g_connected = true;
static bool g_refuse = false;      // the client's queue is full: mqtt_gw_publish drops (R18)
static std::string g_refuse_topic; // only this topic is dropped (a device whose state never fits)
static uint32_t g_conns = 0;       // mqtt_gw_connections(): connections so far
bool mqtt_gw_is_connected() { return g_connected; }
uint32_t mqtt_gw_connections() { return g_conns; }
int  mqtt_gw_format_topic(char* out, size_t cap, const char* suffix) { return snprintf(out, cap, "zhac/%s", suffix); }
bool mqtt_gw_publish(const char* topic, const char* payload, size_t n, int, bool retain) {
    if (g_refuse || (!g_refuse_topic.empty() && g_refuse_topic == topic)) return false;
    g_pubs.push_back({topic, std::string(payload, n), retain});
    return true;
}
static bool g_discovery = false;
bool ha_bridge_enabled() { return g_discovery; }
static int g_removed = 0;
static std::vector<std::pair<std::string, std::string>> g_ha_states;   // key, value JSON
void ha_bridge_publish_state(uint64_t, const char* key, const char* v) { g_ha_states.push_back({key, v}); }
// Long texts (C10): a marker in the slot, the text in g_long by key (device_shadow_text's contract).
#include <map>
static std::map<std::string, std::string> g_long;
static std::map<std::string, bool> g_long_json;   // the decoder marked it JSON (C10 fix round 1)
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
void ha_bridge_device_removed(uint64_t) { g_removed++; }
static int      g_online_calls = 0;
static uint64_t g_online_ieee  = 0;
static bool     g_online       = false;
void ha_bridge_device_online(uint64_t ieee, bool online) { g_online_calls++; g_online_ieee = ieee; g_online = online; }

// with_device's neighbours: one device, the exposes g_exposes, no gangs.
static std::string g_exposes = "[]";
bool zigbee_pool_snapshot(uint64_t ieee, ZapDevice* out) { *out = ZapDevice{}; out->ieee_addr = ieee; return true; }
bool zhac_adapter_resolve_labels(const char*, const char*, char* v, size_t, char* m, size_t, uint64_t) { v[0] = m[0] = 0; return false; }
char* zhac_adapter_exposes_json(uint64_t, const char*, const char*, size_t* len) {
    auto* p = static_cast<char*>(heap_caps_malloc(g_exposes.size() + 1, MALLOC_CAP_SPIRAM));
    if (p) std::memcpy(p, g_exposes.c_str(), g_exposes.size() + 1);
    if (len) *len = p ? g_exposes.size() : 0;
    return p;
}
static bool g_gangs_whole = true;   // false: the adapter found no memory for the gang list
size_t device_timer_gangs(uint64_t, char (*)[ATTR_KEY_MAX], size_t, bool* whole) {
    if (whole) *whole = g_gangs_whole;
    return 0;
}
bool zhac_adapter_device_offline(uint64_t) { return false; }
// The pool, for a reconnect's "every device" (R18): kIeee, and a removed one.
static ZapDevice g_pool[2];
static uint16_t  g_pool_n = 0;
void zigbee_pool_lock() {}
void zigbee_pool_unlock() {}
ZapDevice* pool_all() { return g_pool; }
uint16_t pool_count() { return g_pool_n; }

#include "mqtt_stale.h"
static MqttStale<ZAP_MAX_DEVICES> s_stale;
#include "slice.inc"

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

static const uint64_t kIeee = 0x00158D0007A1B2C3ULL;

static ShadowAttr attr(const char* key, uint8_t type, int32_t v, const char* s = nullptr) {
    ShadowAttr a{};
    std::strncpy(a.key, key, ATTR_KEY_MAX - 1);
    a.val_type = type;
    if (s) std::strncpy(a.str_val, s, ATTR_STR_MAX);
    else a.int_val = v;
    return a;
}
static Event report(const char* key, uint8_t type, int32_t v, bool more, const char* s = nullptr) {
    Event e{};
    e.type = EventType::ZCL_ATTR;
    auto& z = *reinterpret_cast<ZclAttrEvent*>(e.data);
    z.ieee = kIeee;
    std::strncpy(z.key, key, ATTR_KEY_MAX - 1);
    z.val_type = type;
    if (s) std::strncpy(z.str_val, s, ATTR_STR_MAX);
    else z.int_val = v;
    z.more = more;
    return e;
}
static JsonDocument parse(const Pub& p) {
    JsonDocument d;
    deserializeJson(d, p.payload);
    return d;
}

int main() {
    g_shadow = {attr("temperature", VAL_FLOAT, 2150), attr("state", VAL_BOOL, 1), attr("battery", VAL_INT, 90),
                attr("mode", VAL_STR, 0, "auto"), attr("_since", VAL_INT, 5), attr("action", VAL_STR, 0, "single"),
                attr("pin_code", VAL_STR, 0, "1234")};

    // A report of two attrs: one message, after the last, retained, the whole state.
    g_pubs.clear();
    on_attr(report("temperature", VAL_FLOAT, 2150, true));
    expect("no message before the report's last attr", g_pubs.empty());
    on_attr(report("battery", VAL_INT, 90, false));
    expect("one message per report", g_pubs.size() == 1);
    if (g_pubs.size() == 1) {
        const Pub& p = g_pubs[0];
        JsonDocument d = parse(p);
        JsonObjectConst a = d["attrs"];
        expect("on <root>/devices/<IEEE>/state", p.topic == "zhac/devices/00158D0007A1B2C3/state");
        expect("retained", p.retain);
        expect("the device's address", d["ieee"] == "0x00158D0007A1B2C3");
        expect("the whole state", a["temperature"] == 21.5 && a["state"] == 1 && a["battery"] == 90 &&
                                      a["mode"] == "auto");
        expect("no bookkeeping key", a["_since"].isNull());
        expect("no stale press in a retained state", a["action"].isNull());
        expect("no secret in a retained state", a["pin_code"].isNull());
    }

    // A press: at once, with the state, NOT retained -- then the retained state without it.
    g_pubs.clear();
    on_attr(report("action", VAL_STR, 0, false, "double"));
    expect("a press: two messages", g_pubs.size() == 2);
    if (g_pubs.size() == 2) {
        JsonDocument d0 = parse(g_pubs[0]), d1 = parse(g_pubs[1]);
        expect("  the press first, not retained, with the state",
               !g_pubs[0].retain && d0["attrs"]["action"] == "double" && d0["attrs"]["battery"] == 90);
        expect("  then the state, retained, without the press", g_pubs[1].retain && d1["attrs"]["action"].isNull());
    }
    g_pubs.clear();
    on_attr(report("action", VAL_STR, 0, true, "hold"));
    expect("a press mid-report goes out at once", g_pubs.size() == 1 && !g_pubs[0].retain);
    on_attr(report("battery", VAL_INT, 89, false));
    expect("  and the report's state after its last attr", g_pubs.size() == 2 && g_pubs[1].retain);

    // SLS W6-B fix round 1 (I-2): Inovelli's notificationComplete is an event, as z2m publishes it (the value, then
    // "" on the next tick): at once, with the state, not retained; never in a later retained state.
    g_shadow.push_back(attr("notificationComplete", VAL_STR, 0, "ALL_LEDS"));
    g_pubs.clear();
    on_attr(report("notificationComplete", VAL_STR, 0, false, "ALL_LEDS"));
    expect("notificationComplete: two messages", g_pubs.size() == 2);
    if (g_pubs.size() == 2) {
        JsonDocument d0 = parse(g_pubs[0]), d1 = parse(g_pubs[1]);
        expect("  the completion first, not retained, with the state",
               !g_pubs[0].retain && d0["attrs"]["notificationComplete"] == "ALL_LEDS" && d0["attrs"]["battery"] == 90);
        expect("  then the state, retained, without it", g_pubs[1].retain && d1["attrs"]["notificationComplete"].isNull());
    }
    g_pubs.clear();
    on_attr(report("battery", VAL_INT, 90, false));
    expect("  a later report's retained state does not repeat it (the shadow still holds it)",
           g_pubs.size() == 1 && g_pubs[0].retain && parse(g_pubs[0])["attrs"]["notificationComplete"].isNull());
    g_shadow.pop_back();

    // Re-grade by effect: a gang's action (action_1) is a press too (z2m state.ts never caches action_.*): at once,
    // not retained, and never in a later retained state, so a new subscriber is not handed an old press.
    g_shadow.push_back(attr("action_1", VAL_STR, 0, "single"));
    g_pubs.clear();
    on_attr(report("action_1", VAL_STR, 0, false, "single"));
    expect("action_1: the press not retained, then a retained state without it",
           g_pubs.size() == 2 && !g_pubs[0].retain && parse(g_pubs[0])["attrs"]["action_1"] == "single" &&
               g_pubs[1].retain && parse(g_pubs[1])["attrs"]["action_1"].isNull());
    g_shadow.pop_back();

    // A bookkeeping key ending a report still ends it.
    g_pubs.clear();
    on_attr(report("_since", VAL_INT, 6, false));
    expect("a report ending in a bookkeeping key: its state, retained",
           g_pubs.size() == 1 && g_pubs[0].retain && parse(g_pubs[0])["attrs"]["_since"].isNull());

    g_pubs.clear();
    g_connected = false;
    on_attr(report("battery", VAL_INT, 88, false));
    expect("broker down: nothing", g_pubs.empty());
    g_connected = true;

    // A removed device: Home Assistant told, and its retained state cleared (an empty retained message),
    // as z2m does -- else every new subscriber would still see it.
    g_pubs.clear();
    Event leave{};
    leave.type = EventType::DEVICE_LEAVE;
    std::memcpy(leave.data, &kIeee, sizeof(kIeee));
    on_device_leave(leave);
    expect("removed: Home Assistant told", g_removed == 1);
    expect("removed: retained state cleared", g_pubs.size() == 1 && g_pubs[0].retain && g_pubs[0].payload.empty() &&
                                                  g_pubs[0].topic == "zhac/devices/00158D0007A1B2C3/state");

    // Discovery on: <root>/devices/<IEEE>/state is also the own topic of a value called `state`, which Home
    // Assistant reads as a bare value. A retained JSON there would replace the retained `1`/`0`, and after a
    // Home Assistant restart every switch, plug and light would show "unknown".
    g_discovery = true;
    g_pubs.clear();
    on_attr(report("battery", VAL_INT, 87, false));
    expect("discovery on: the state goes out, not retained", g_pubs.size() == 1 && !g_pubs[0].retain);
    g_discovery = false;

    // z2m parity: a 47-character key and a 90-byte text reach the state whole, and so does a device's 40th key.
    {
        const std::string text(90, 't');
        const std::vector<ShadowAttr> keep = g_shadow;
        g_shadow.push_back(attr("allow_the_use_of_an_external_temperature_sensor", VAL_BOOL, 1));
        g_shadow.push_back(attr("schedule_settings", VAL_STR, 0, text.c_str()));
        for (int i = 0; i < 40; i++) {
            char k[16];
            std::snprintf(k, sizeof(k), "k%d", i);
            g_shadow.push_back(attr(k, VAL_INT, i));
        }
        g_pubs.clear();
        on_attr(report("schedule_settings", VAL_STR, 0, false, text.c_str()));
        JsonDocument d = g_pubs.size() == 1 ? parse(g_pubs[0]) : JsonDocument{};
        expect("a long key, a 90-byte text and the 40th key are in the state",
               d["attrs"]["allow_the_use_of_an_external_temperature_sensor"] == 1 &&
                   d["attrs"]["schedule_settings"] == text && d["attrs"]["k39"] == 39);
        g_shadow = keep;
    }

    // A device at the cap: 320 keys of 47 characters with 95-byte texts, ~50 KB (255 before W6-T2). The retained state and Home
    // Assistant's attributes carry all of it; out of memory, nothing goes out -- never JSON cut at a buffer.
    {
        const std::vector<ShadowAttr> keep = g_shadow;
        const std::string text(ATTR_STR_MAX - 1, 'v');
        auto key_of = [](int i) {
            char k[ATTR_KEY_MAX];
            std::snprintf(k, sizeof(k), "k%03d_%s", i, std::string(ATTR_KEY_MAX - 1 - 5, 'x').c_str());
            return std::string(k);
        };
        g_shadow.clear();
        for (int i = 0; i < DEVICE_SHADOW_ATTR_MAX; i++) g_shadow.push_back(attr(key_of(i).c_str(), VAL_STR, 0, text.c_str()));
        g_pubs.clear();
        on_attr(report("battery", VAL_INT, 80, false));
        JsonDocument d = g_pubs.size() == 1 ? parse(g_pubs[0]) : JsonDocument{};
        expect("320 keys: the retained state goes out whole",
               g_pubs.size() == 1 && g_pubs[0].retain && d["attrs"].size() == DEVICE_SHADOW_ATTR_MAX &&
                   d["attrs"][key_of(DEVICE_SHADOW_ATTR_MAX - 1)] == text);
        struct Got { bool called = false; size_t keys = 0; std::string last; } got;
        const bool ok = with_device(kIeee, [](const HaDeviceSnapshot& s, void* c) {
            auto& g = *static_cast<Got*>(c);
            JsonDocument a;
            g.called = s.attrs && !deserializeJson(a, s.attrs);
            g.keys = a.size();
            g.last = a["k319_" + std::string(ATTR_KEY_MAX - 1 - 5, 'x')] | "";
        }, &got);
        expect("320 keys: Home Assistant gets all the attributes",
               ok && got.called && got.keys == DEVICE_SHADOW_ATTR_MAX && got.last == text);
        g_stub_spiram_fail = true;
        g_pubs.clear();
        on_attr(report("battery", VAL_INT, 79, false));
        got = Got{};
        const bool ok2 = with_device(kIeee, [](const HaDeviceSnapshot&, void* c) { static_cast<Got*>(c)->called = true; },
                                     &got);
        g_stub_spiram_fail = false;
        expect("out of memory: no state, not a cut one", g_pubs.empty());
        expect("out of memory: no Home Assistant snapshot, not a cut one", !ok2 && !got.called);
        g_shadow = keep;
    }

    // Exposes over 2 KB (round 2026-12-07 C4): Home Assistant gets them whole. A 2048-byte buffer sent "[]" instead,
    // and the bridge then took the device's entities away.
    {
        g_exposes = "[";
        for (int i = 0; i < 60; i++)
            g_exposes += std::string(i ? "," : "") + R"({"name":"setting_)" + std::to_string(i) + "_" +
                         std::string(40, 'x') + R"(","type":"numeric","access":7})";
        g_exposes += "]";
        std::string got;
        const bool ok = with_device(kIeee, [](const HaDeviceSnapshot& s, void* c) { *static_cast<std::string*>(c) = s.exposes; },
                                    &got);
        expect("exposes over 2 KB: Home Assistant gets them whole", ok && got == g_exposes && got.size() > 2048);
        g_exposes = "[]";
    }

    // C8 review R5 / N5: a gang list the adapter could not complete (no memory for a datapoint device's
    // synthesis) makes a partial snapshot, so Home Assistant clears none of the timer entities it lacks.
    {
        auto partial = [] {
            int got = -1;   // -1: not called
            with_device(kIeee, [](const HaDeviceSnapshot& s, void* c) { *static_cast<int*>(c) = s.partial; }, &got);
            return got;
        };
        expect("a whole snapshot is not partial", partial() == 0);
        g_gangs_whole = false;
        expect("the gang list short of memory: partial", partial() == 1);
        g_gangs_whole = true;
    }

    // C10: a long text (its slot and its event hold the marker) goes out whole -- in the retained state, to Home
    // Assistant, and in the snapshot's attributes; one whose text is gone is left out, never its marker.
    {
        const std::vector<ShadowAttr> keep = g_shadow;
        const std::string zones = "[{\"zone_id\":1,\"name\":\"" + std::string(700, 'z') + "\"}]";
        g_long["native_zones"] = zones;
        char mark[16];
        std::snprintf(mark, sizeof(mark), "%c%08x", kZclLongMark, 0xc0ffee11u);
        g_shadow = {attr("native_zones", VAL_STR, 0, mark), attr("history", VAL_STR, 0, mark), attr("battery", VAL_INT, 70)};
        g_pubs.clear();
        g_ha_states.clear();
        on_attr(report("native_zones", VAL_STR, 0, false, mark));
        JsonDocument d = g_pubs.size() == 1 ? parse(g_pubs[0]) : JsonDocument{};
        expect("a 700+ byte text in the retained state whole", d["attrs"]["native_zones"] == zones);
        expect("  a text that is gone left out", !d["attrs"]["history"].is<const char*>() && d["attrs"]["battery"] == 70);
        JsonDocument hv;
        expect("  and to Home Assistant as its JSON string",
               g_ha_states.size() == 1 && g_ha_states[0].first == "native_zones" &&
                   !deserializeJson(hv, g_ha_states[0].second) && hv.as<std::string>() == zones);
        g_pubs.clear();
        g_ha_states.clear();
        on_attr(report("history", VAL_STR, 0, false, mark));
        expect("  a gone text's own report: nothing for that key, the state still goes", g_ha_states.empty() &&
                                                                                      g_pubs.size() == 1);
        std::string attrs_json;
        with_device(kIeee, [](const HaDeviceSnapshot& s, void* c) { *static_cast<std::string*>(c) = s.attrs ? s.attrs : ""; },
                    &attrs_json);
        JsonDocument a;
        expect("  and in Home Assistant's snapshot attributes",
               !deserializeJson(a, attrs_json) && a["native_zones"] == zones && !a["history"].is<const char*>());
        // Fix round 1 (C10 ruling): a text the decoder marked JSON goes out as JSON; JSON that does not parse as text.
        g_long["native_zones"] = "[{\"zone_id\":1}]";
        g_long_json["native_zones"] = true;
        g_long["history"] = "{\"a\":";
        g_long_json["history"] = true;
        g_pubs.clear();
        on_attr(report("native_zones", VAL_STR, 0, false, mark));
        JsonDocument dj = g_pubs.size() == 1 ? parse(g_pubs[0]) : JsonDocument{};
        expect("a JSON-marked text in the retained state as a JSON array",
               dj["attrs"]["native_zones"].is<JsonArrayConst>() && dj["attrs"]["native_zones"][0]["zone_id"] == 1);
        expect("  JSON that does not parse: its text", dj["attrs"]["history"] == "{\"a\":");
        JsonDocument hj;
        expect("  Home Assistant's per-key value is the JSON (its state topics then skip an object)",
               !g_ha_states.empty() && !deserializeJson(hj, g_ha_states.back().second) && hj.is<JsonArrayConst>());
        // Fix round 2 (N1): JSON with a control character once decoded goes out as its text, never a raw byte.
        g_long["native_zones"] = "[\"a\\u0001b\"]";
        g_pubs.clear();
        g_ha_states.clear();
        on_attr(report("native_zones", VAL_STR, 0, false, mark));
        bool clean = g_pubs.size() == 1 && g_ha_states.size() == 1;
        for (unsigned char c : clean ? g_pubs[0].payload + g_ha_states[0].second : std::string()) clean &= c >= 0x20;
        JsonDocument cj = g_pubs.size() == 1 ? parse(g_pubs[0]) : JsonDocument{};
        expect("a control character in JSON: the state and Home Assistant carry the text, no raw control byte",
               clean && cj["attrs"]["native_zones"] == "[\"a\\u0001b\"]");
        g_long.clear();
        g_long_json.clear();
        g_shadow = keep;
    }

    // The availability ping's verdict reaches Home Assistant (research 2026-11-18 B7).
    Event gone{};
    gone.type = EventType::DEVICE_OFFLINE;
    std::memcpy(gone.data, &kIeee, sizeof(kIeee));
    on_availability(gone);
    expect("ping unanswered: Home Assistant told offline", g_online_calls == 1 && g_online_ieee == kIeee && !g_online);
    Event back = gone;
    back.type = EventType::DEVICE_SEEN;
    on_availability(back);
    expect("answered again: online", g_online_calls == 2 && g_online_ieee == kIeee && g_online);

    // ── R18 (review 2026-12-16): a state the broker did not get is published again ──
    {
        auto states = [] {   // the retained whole states of kIeee published since the last clear
            int n = 0;
            for (const auto& p : g_pubs) n += p.topic == "zhac/devices/00158D0007A1B2C3/state" && p.retain && !p.payload.empty();
            return n;
        };
        g_discovery = false;
        Event seen{};
        seen.type = EventType::DEVICE_SEEN;
        std::memcpy(seen.data, &kIeee, sizeof(kIeee));
        g_refuse = true;   // the client's queue is full
        on_attr(report("battery", VAL_INT, 70, false));
        g_refuse = false;
        g_pubs.clear();
        on_availability(seen);   // the next event, any device
        expect("a refused state: published again with the next event", states() == 1);
        g_pubs.clear();
        on_availability(seen);
        expect("once", states() == 0);

        g_connected = false;   // the broker is down: the report is skipped
        on_attr(report("battery", VAL_INT, 69, false));
        g_connected = true;
        g_pool[0] = ZapDevice{};
        g_pool[0].ieee_addr = kIeee;
        g_pool_n = 1;
        g_conns++;             // and back: a new connection
        g_pubs.clear();
        on_availability(seen);
        expect("broker back: the state skipped meanwhile goes out", states() == 1);
        g_pubs.clear();
        g_conns++;             // another reconnect: every device in the pool, the broker may have lost anything
        on_availability(seen);
        expect("each reconnect republishes every device", states() == 1);

        g_refuse = true;
        on_attr(report("battery", VAL_INT, 68, false));
        g_refuse = false;
        Event leave{};
        leave.type = EventType::DEVICE_LEAVE;
        std::memcpy(leave.data, &kIeee, sizeof(kIeee));
        g_pubs.clear();
        on_device_leave(leave);
        on_availability(seen);
        expect("a device removed meanwhile is not brought back", states() == 0);
        g_pool_n = 0;
    }

    // ── Round C final review: the republishing is paced per report, a stuck device does not block the list, an
    //    empty shadow is never published over the broker's state, and the hub's first connect keeps the broker's
    //    states (they may be newer than the shadow's saved values) ──
    {
        MqttStale<4> a;
        expect("the first connect after a start: not every device", !a.reconnected(1));
        expect("a reconnect: every device, once", a.reconnected(2) && !a.reconnected(2));
        MqttStale<4> b;
        expect("two connects before the first look count as a reconnect", b.reconnected(2));

        const uint64_t kA = 0x1111, kB = 0x2222;
        s_stale.mark(kA);
        s_stale.mark(kB);
        g_pubs.clear();
        on_attr(report("battery", VAL_INT, 60, true));   // the report goes on
        expect("mid-report: nothing republished", g_pubs.empty());
        on_attr(report("temperature", VAL_FLOAT, 2100, false));   // and ends
        expect("the report's own state first, then two stale ones",
               g_pubs.size() == 3 && g_pubs[0].topic == "zhac/devices/00158D0007A1B2C3/state" &&
                   g_pubs[1].topic == "zhac/devices/0000000000001111/state" &&
                   g_pubs[2].topic == "zhac/devices/0000000000002222/state");

        Event seen{};
        seen.type = EventType::DEVICE_SEEN;
        std::memcpy(seen.data, &kIeee, sizeof(kIeee));
        s_stale.mark(kA);
        s_stale.mark(kB);
        g_refuse_topic = "zhac/devices/0000000000001111/state";   // A's state never goes
        g_pubs.clear();
        on_availability(seen);
        on_availability(seen);
        g_refuse_topic.clear();
        bool b_out = false;
        for (const auto& p : g_pubs) b_out = b_out || p.topic == "zhac/devices/0000000000002222/state";
        expect("a device whose state does not go moves to the back: the next one is not blocked", b_out);
        while (s_stale.size()) s_stale.drop_first();

        const auto shadow = g_shadow;
        g_shadow.clear();   // its record not loaded (or no memory for the copy)
        s_stale.mark(kA);
        g_pubs.clear();
        on_availability(seen);
        expect("an empty shadow is not published over the broker's state", g_pubs.empty() && s_stale.size() == 0);
        g_shadow = shadow;
    }

    std::printf("%s (%d failed)\n", g_fail ? "FAILED" : "passed", g_fail);
    return g_fail;
}
