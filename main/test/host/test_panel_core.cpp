// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A wall panel's connection: its frames, the list of entities it gets, their states, its commands and its charts. The
// devices are what the hub's own discovery makes of their exposes (ha_discovery.cpp).
#include "panel_core.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s (line %d)\n", m, __LINE__); g_fail++; } } while (0)

struct Dev {
    std::string name, exposes, attrs;
    bool online = true, read_only = false;
};
struct Msg { std::string topic, text; bool retain; };

static std::map<uint64_t, Dev> g_dev;
static std::vector<Msg>        g_sent;
static std::vector<std::pair<uint64_t, std::string>> g_set;
static bool    g_accept = true;
static int64_t g_now = 1000000;
static std::map<std::string, std::vector<float>> g_hist;

static const panel::Hooks kHooks = {
    nullptr,
    [](void*, const char* topic, const char* text, size_t n, bool retain) { g_sent.push_back({topic, std::string(text, n), retain}); },
    [](void*, void (*each)(const panel::Device&, void*), void* user) {
        for (auto& [ieee, d] : g_dev) each({ieee, d.name.c_str(), "Acme", "M1", d.exposes.c_str(), d.read_only}, user);
    },
    [](void*, uint64_t ieee, JsonObject out) {
        auto it = g_dev.find(ieee);
        if (it == g_dev.end()) return false;
        JsonDocument d;
        deserializeJson(d, it->second.attrs);
        for (JsonPairConst p : d.as<JsonObjectConst>()) out[p.key()] = p.value();
        return it->second.online;
    },
    [](void*, uint64_t ieee, JsonObjectConst m) {
        std::string s;
        serializeJson(m, s);
        g_set.push_back({ieee, s});
        return g_accept;
    },
    [](void*, uint64_t ieee, const char* key, float* out) {
        auto it = g_hist.find(std::to_string(ieee) + key);
        if (it == g_hist.end()) return false;
        for (size_t i = 0; i < panel::kHistoryPoints; i++) out[i] = it->second[i];
        return true;
    },
    [](void*) { return g_now; },
};

static const char kSession[] = "0123456789abcdef0123456789abcdef";
static std::unique_ptr<panel::Session> g_s;

struct Memory : ArduinoJson::Allocator {
    bool none = false;
    void* allocate(size_t n) override { return none ? nullptr : malloc(n); }
    void deallocate(void* p) override { free(p); }
    void* reallocate(void* p, size_t n) override { return none ? nullptr : realloc(p, n); }
};
static Memory g_memory;

static void fresh() {
    g_sent.clear();
    g_set.clear();
    g_accept = true;
    g_s = std::make_unique<panel::Session>(kHooks, &g_memory, kSession);
}
static std::string frame(uint8_t op, const std::string& topic, const std::string& text = "", bool retain = false) {
    std::string f(4, '\0');
    f[0] = static_cast<char>(op);
    f[1] = retain;
    f[2] = static_cast<char>(topic.size() >> 8);
    f[3] = static_cast<char>(topic.size());
    return f + topic + text;
}
static void rx(uint8_t op, const std::string& topic, const std::string& text = "", bool retain = false) {
    const std::string f = frame(op, topic, text, retain);
    g_s->rx(reinterpret_cast<const uint8_t*>(f.data()), f.size());
}
static void sub(const std::string& t)   { rx(panel::kSub, t); }
static void pub(const std::string& t, const std::string& text, bool retain = false) { rx(panel::kPub, t, text, retain); }

static std::string last(const std::string& topic) {
    for (size_t i = g_sent.size(); i-- > 0;) if (g_sent[i].topic == topic) return g_sent[i].text;
    return "<none>";
}
static int count(const std::string& topic) {
    int n = 0;
    for (auto& m : g_sent) n += m.topic == topic;
    return n;
}
static std::string set_text() { return g_set.empty() ? "<none>" : g_set.back().second; }
static JsonDocument json(const std::string& s) { JsonDocument d; deserializeJson(d, s); return d; }
static bool has(JsonVariantConst list, const char* id) {
    for (JsonVariantConst v : list.as<JsonArrayConst>()) if (v == id) return true;
    return false;
}
static std::string name_of(JsonVariantConst meta, const char* id) {
    for (JsonObjectConst o : meta.as<JsonArrayConst>()) if (o["entity_id"] == id) return o["name"] | "";
    return "<none>";
}

#define H "a4c1380000000001"
static constexpr uint64_t kBulb = 0xa4c1380000000001, kPlug = 0xa4c1380000000002, kTrv = 0xa4c1380000000003, kBlind = 0xa4c1380000000004,
                          kDoor = 0xa4c1380000000005, kHome = 0xa4c1380000000006, kAlarm = 0xa4c1380000000007, kLock = 0xa4c1380000000008;
static const char kApply[] = "tab5_lvgl/config/AABBCC/bridge/apply", kBridge[] = "tab5_lvgl/config/AABBCC/bridge";
static const char kAnnounce[] = R"({"device_id":"AABBCC","base_topic":"hometiles","ha_prefix":"ha/statestream","device_name":"Hall","model":"Sunton","sensors":["a","b"]})";

static std::string st(const char* domain, const std::string& object, const char* what = "state") {
    return std::string("ha/statestream/") + domain + "/" + object + "/" + what;
}

static void devices() {
    g_dev.clear();
    g_dev[kBulb] = {"Lamp", R"([{"name":"state","type":"binary","access":7},{"name":"brightness","type":"numeric","access":7,"value_min":0,"value_max":254},
        {"name":"color_temp","type":"numeric","access":7,"unit":"mired","value_min":153,"value_max":500},{"name":"color_x","type":"numeric","access":7},
        {"name":"color_y","type":"numeric","access":7},{"name":"color_hex","type":"color","access":7},
        {"name":"power_on_behavior","type":"enum","access":7,"category":"config","values":["on","off"]}])",
        R"({"state":1,"brightness":127,"color_temp":250,"color_mode":"color_temp","color_hex":"#ff8000"})"};
    g_dev[kPlug] = {"Kettle [new]", R"([{"name":"state","type":"binary","access":7},{"name":"power","type":"numeric","access":1,"unit":"W"},
        {"name":"energy","type":"numeric","access":1,"unit":"kWh"},{"name":"child_lock","type":"binary","access":7,"category":"config"},
        {"name":"mode","type":"enum","access":1,"values":["a","b"]}])", R"({"state":0,"power":12.5,"mode":"a"})"};
    g_dev[kTrv] = {"Radiator", R"([{"name":"local_temperature","type":"numeric","access":1,"unit":"°C"},
        {"name":"current_heating_setpoint","type":"numeric","access":7,"unit":"°C","value_min":5,"value_max":30,"value_step":0.5},
        {"name":"system_mode","type":"enum","access":7,"values":["off","heat","auto"]},{"name":"running_state","type":"enum","access":1,"values":["idle","heat"]},
        {"name":"preset","type":"enum","access":7,"values":["none","eco","comfort","manual"]},{"name":"battery","type":"numeric","access":1,"unit":"%"}])",
        R"({"local_temperature":19.5,"current_heating_setpoint":21,"system_mode":"heat","running_state":"heat","preset":"eco","battery":90})"};
    g_dev[kBlind] = {"Blind", R"([{"name":"state","type":"enum","access":7,"values":["OPEN","CLOSE","STOP"]},
        {"name":"position","type":"numeric","access":7,"unit":"%","value_min":0,"value_max":100}])", R"({"state":"OPEN","position":40})"};
    g_dev[kDoor] = {"Door", R"([{"name":"contact","type":"binary","access":1},{"name":"battery","type":"numeric","access":1,"unit":"%"}])", R"({"contact":1})"};
    g_dev[kHome] = {"Home", R"([{"name":"mode","type":"enum","access":7,"values":["home","away","night"]},
        {"name":"target","type":"numeric","access":7,"unit":"°C","value_min":5,"value_max":30,"value_step":0.5}])", R"({"mode":"home","target":21})"};
}

static void connect() {   // as the panel does it: its subscriptions first, its announcement last
    fresh();
    rx(panel::kWill, "hometiles/stat/connected", "0", true);
    pub("hometiles/stat/connected", "1", true);
    sub(kApply);
    sub("tab5_lvgl/config/AABBCC/history/response");
}

static void test_frames() {
    panel::Frame f;
    const std::string ok = frame(1, "a/b", "text", true);
    CHECK(panel::decode(reinterpret_cast<const uint8_t*>(ok.data()), ok.size(), &f) && f.op == 1 && f.retain && f.topic == "a/b" && f.payload == "text", "a frame is read");
    CHECK(!panel::decode(reinterpret_cast<const uint8_t*>(ok.data()), 3, &f), "a cut header is refused");
    CHECK(!panel::decode(reinterpret_cast<const uint8_t*>(ok.data()), 6, &f), "a cut topic is refused");
    const std::string none = frame(1, "", "x"), nul = frame(1, std::string("a\0b", 3), "x"), big = frame(1, std::string(1025, 'a'));
    CHECK(!panel::decode(reinterpret_cast<const uint8_t*>(none.data()), none.size(), &f) && !panel::decode(reinterpret_cast<const uint8_t*>(nul.data()), nul.size(), &f) &&
          !panel::decode(reinterpret_cast<const uint8_t*>(big.data()), big.size(), &f), "a topic that is empty, too long or holds a NUL is refused");
    uint8_t h[panel::kHeader];
    panel::header(h, panel::kPub, true, 0x0102);
    CHECK(h[0] == 1 && h[1] == 1 && h[2] == 1 && h[3] == 2, "a header is written");
}

static void test_apply() {
    devices();
    connect();
    CHECK(count(kApply) == 0, "nothing is sent before the panel announces itself");
    pub(kBridge, kAnnounce, true);
    const std::string text = last(kApply);
    const JsonDocument a = json(text);
    CHECK(!a.isNull(), "the announcement is answered with the list");
    CHECK(has(a["lights"], "light." H "_light") && a["lights"].size() == 1, "a lamp is one light");
    CHECK(has(a["switches"], "switch.a4c1380000000002_state") && a["switches"].size() == 1, "a plug is a switch, its settings are left out");
    CHECK(has(a["sensors"], "sensor.a4c1380000000002_power") && has(a["sensors"], "sensor.a4c1380000000005_battery"), "sensors are there");
    CHECK(has(a["binary_sensors"], "binary_sensor.a4c1380000000005_contact") && has(a["climates"], "climate.a4c1380000000003_climate") &&
          has(a["covers"], "cover.a4c1380000000004_cover") && has(a["selects"], "select.a4c1380000000006_mode") &&
          has(a["numbers"], "number.a4c1380000000006_target"), "a contact, a thermostat, a blind and the home modes are there");
    bool all = true;
    for (const char* k : {"sensors", "binary_sensors", "lights", "switches", "media_players", "climates", "covers", "weathers", "numbers", "selects", "datetimes",
                          "energy", "scene_map", "locks", "alarm_panels", "fans", "vacuums", "calendars", "cameras", "images"}) all = all && !a[k].isNull();
    CHECK(all, "every list is sent, an empty one too: a missing one keeps what another hub or cloud gave the panel");
    CHECK(a["configured_sensors"].isNull(), "the panel's own sensor list is not touched");
    CHECK(text.find("\"sensor_meta\"") > text.find("\"scene_map\"") && text.find("\"images\"") < text.find("Lamp"), "lists come before the first name");
    CHECK(name_of(a["editable_meta"], "light." H "_light") == "Lamp" && name_of(a["editable_meta"], "climate.a4c1380000000003_climate") == "Radiator", "a lamp and a thermostat have the device's name");
    CHECK(name_of(a["sensor_meta"], "sensor.a4c1380000000002_power") == "Kettle (new) Power", "a value's name follows the device's, without brackets");
    bool number = false, state = false;
    for (JsonObjectConst o : a["sensor_meta"].as<JsonArrayConst>()) {
        if (o["entity_id"] == "sensor.a4c1380000000002_power") number = o["state_kind"] == "number" && o["unit"] == "W";
        if (o["entity_id"] == "sensor.a4c1380000000002_mode") state = o["state_kind"] == "state" && o["unit"] == "";
    }
    CHECK(number && state, "a number and a word are told apart");
    const JsonObjectConst b = a["binary_sensor_meta"][0];
    CHECK(b["entity_id"] == "binary_sensor.a4c1380000000005_contact" && b["device_class"] == "door" && b["state"] == "off" && b["available"] == true, "a closed door is off");
    CHECK(g_s->entities() > 8 && g_s->left_out() == 0 && !std::strcmp(g_s->model(), "Sunton"), "what the settings page shows");

    pub("tab5_lvgl/config/AABBCC/bridge/request", "");
    CHECK(count(kApply) == 1, "a plain question is not answered while nothing changed");
    pub("tab5_lvgl/config/AABBCC/bridge/request", "force");
    CHECK(count(kApply) == 2, "a forced one is");
    g_dev[kBulb].name = "Desk";
    g_s->reload();
    CHECK(count(kApply) == 3 && last(kApply).find("Desk") != std::string::npos, "a new name is sent");
    g_s->reload();
    CHECK(count(kApply) == 3, "the same list is not sent again");
    g_dev.clear();
    g_s->reload();
    CHECK(count(kApply) == 3, "an empty list is never sent: it would wipe the panel's tiles");

    devices();   // a panel key as a name, quotes, a line break
    g_dev[kBulb].name = "lights";
    g_dev[kBlind].name = "a\"b\nc{}";
    connect();
    pub(kBridge, kAnnounce, true);
    const JsonDocument q = json(last(kApply));
    CHECK(name_of(q["editable_meta"], "light." H "_light") == "lights " && name_of(q["editable_meta"], "cover.a4c1380000000004_cover") == "a'b c()", "a name cannot break the panel's parser");

    fresh();
    sub(st("switch", "a4c1380000000002_state"));   // its list is made now
    g_sent.clear();
    g_memory.none = true;
    pub(kBridge, kAnnounce, true);
    g_memory.none = false;
    CHECK(last(kApply) == "<none>", "no memory: no list");
    pub("tab5_lvgl/config/AABBCC/bridge/request", "");
    CHECK(last(kApply) != "<none>", "the panel's next question brings it");
}

static void test_limits() {
    g_dev.clear();
    std::string many = "[";
    for (int i = 0; i < 20; i++) many += std::string(i ? "," : "") + R"({"name":"value_number_)" + std::to_string(i) + R"(","type":"numeric","access":1,"unit":"W"})";
    for (uint64_t i = 1; i <= 60; i++) g_dev[i] = {"Meter " + std::to_string(i), many + "]", "{}"};
    connect();
    pub(kBridge, kAnnounce, true);
    const std::string text = last(kApply);
    CHECK(text.size() <= 32767 && text.size() > 20000 && json(text)["sensors"].size() == g_s->entities(), "a list of too many devices stays under the panel's limit");
    CHECK(g_s->left_out() > 0 && g_s->entities() % 20 == 0 && g_s->entities() / 20 + g_s->left_out() == 60, "a device is on it whole or not at all, and the rest is counted");

    g_dev.clear();
    std::string sel = "[";
    for (int i = 0; i < 30; i++) sel += std::string(i ? "," : "") + R"({"name":"s)" + std::to_string(i) + R"(","type":"enum","access":7,"values":["a","b"]})";
    for (uint64_t i = 1; i <= 6; i++) g_dev[i] = {"S", sel + "]", "{}"};
    connect();
    pub(kBridge, kAnnounce, true);
    CHECK(json(last(kApply))["selects"].size() == 120 && g_s->left_out() == 2, "at most 128 values to set: the panel keeps no more");
}

static void test_states() {
    devices();
    connect();
    const std::string lamp = st("light", H "_light");
    sub(lamp);
    JsonDocument l = json(last(lamp));
    CHECK(g_sent.back().retain && l["state"] == "on" && l["brightness_pct"] == 50 && l["color_mode"] == "color_temp" && l["color_temp_kelvin"] == 4000 &&
          l["min_color_temp_kelvin"] == 2000 && l["max_color_temp_kelvin"] == 6536 && l["rgb_color"].isNull(), "a subscription is answered with the state");
    CHECK(l["supported_color_modes"][0] == "color_temp" && l["supported_color_modes"][1] == "rgb", "what the lamp can do");
    g_dev[kBulb].attrs = R"({"state":1,"brightness":1,"color_temp":250,"color_mode":"xy","color_hex":"#ff8000"})";
    g_s->changed(kBulb);
    l = json(last(lamp));
    CHECK(count(lamp) == 2 && l["color_mode"] == "rgb" && l["rgb_color"][0] == 255 && l["rgb_color"][1] == 128 && l["rgb_color"][2] == 0 && l["brightness_pct"] == 1 &&
          l["color_temp_kelvin"].isNull(), "a colour, and a dim lamp is not 0 %");
    g_s->changed(kBulb);
    CHECK(count(lamp) == 2, "the same state is not sent again");
    g_dev[kBulb].online = false;
    g_s->changed(kBulb);
    CHECK(json(last(lamp))["state"] == "unavailable", "a device that is gone is unavailable");

    g_s->changed(kPlug);
    CHECK(count(st("switch", "a4c1380000000002_state")) == 0, "what the panel did not ask for is not sent");
    for (const char* o : {"a4c1380000000002_power", "a4c1380000000002_energy", "a4c1380000000002_mode"}) sub(st("sensor", o));
    sub(st("switch", "a4c1380000000002_state"));
    CHECK(last(st("sensor", "a4c1380000000002_power")) == "12.5" && last(st("sensor", "a4c1380000000002_mode")) == "a" &&
          last(st("sensor", "a4c1380000000002_energy")) == "unknown" && last(st("switch", "a4c1380000000002_state")) == "off", "a number, a word, a value not reported yet, a switch");
    rx(panel::kUnsub, st("sensor", "a4c1380000000002_power"));
    g_dev[kPlug].attrs = R"({"state":1,"power":99,"mode":"a"})";
    g_s->changed(kPlug);
    CHECK(count(st("sensor", "a4c1380000000002_power")) == 1 && last(st("switch", "a4c1380000000002_state")) == "on", "an ended subscription gets nothing more");

    const std::string door = st("binary_sensor", "a4c1380000000005_contact");
    sub(door);
    CHECK(last(door) == "off", "contact 1 is a closed door");
    g_dev[kDoor].attrs = R"({"contact":0})";
    g_s->changed(kDoor);
    CHECK(last(door) == "on", "contact 0 is an open one");

    const std::string trv = st("climate", "a4c1380000000003_climate");
    sub(trv);
    CHECK(last(trv) == R"({"available":true,"temperature":21,"min_temp":5,"max_temp":30,"target_temp_step":0.5,"current_temperature":19.5,"temperature_unit":"°C","hvac_mode":"heat",)"
                       R"("hvac_modes":["auto","off","heat"],"hvac_action":"heating","preset_mode":"eco","preset_modes":["eco","comfort"],"supported_features":17})",
          "a thermostat");
    g_dev[kTrv].attrs = "{}";
    g_s->changed(kTrv);
    CHECK(last(trv) == R"({"available":true,"min_temp":5,"max_temp":30,"target_temp_step":0.5,"temperature_unit":"°C","hvac_modes":["auto","off","heat"],"preset_modes":["eco","comfort"],"supported_features":17})",
          "what is not known is left out, never null");

    const std::string blind = st("cover", "a4c1380000000004_cover");
    sub(blind);
    CHECK(last(blind) == R"({"state":"open","available":true,"current_position":40,"supported_features":15})", "a blind");
    g_dev[kBlind].attrs = R"({"position":0})";
    g_s->changed(kBlind);
    CHECK(json(last(blind))["state"] == "closed", "position 0 is closed");

    // A subscription to a device that is not chosen yet: it gets its state once it is.
    const uint64_t later = 0xa4c1380000000009;
    sub(st("switch", "a4c1380000000009_state"));
    CHECK(count(st("switch", "a4c1380000000009_state")) == 0, "an unknown device is no error");
    pub(kBridge, kAnnounce, true);
    g_dev[later] = {"New", R"([{"name":"state","type":"binary","access":7}])", R"({"state":1})"};
    g_s->reload();
    CHECK(last(st("switch", "a4c1380000000009_state")) == "on", "a device added later is sent at once");
}

static void test_light_commands() {
    devices();
    connect();
    const char* t = "hometiles/cmnd/light";
#define L(x) "{\"entity_id\":\"light." H "_light\"" x "}"
    pub(t, L(R"(,"state":"off")"));
    CHECK(set_text() == R"({"state":0})", "off");
    pub(t, L(R"(,"state":"toggle")"));
    CHECK(set_text() == R"({"state":0})", "a lit lamp toggles off");
    pub(t, L(R"(,"brightness_pct":100)"));
    CHECK(set_text() == R"({"brightness":254})", "a brightness alone never turns the lamp off");
    pub(t, L(R"(,"state":"on","color_temp_kelvin":4000)"));
    CHECK(set_text() == R"({"color_temp":250})", "a white");
    pub(t, L(R"(,"state":"on","color_temp_kelvin":1000)"));
    CHECK(set_text() == R"({"color_temp":500})", "a white outside the lamp's range is its nearest");
    pub(t, L(R"(,"state":"on","rgb_color":[255,0,16])"));
    CHECK(set_text() == R"({"color_hex":"#ff0010"})", "a colour");
    pub(t, L(R"(,"state":"on","rgb_color":[256,0,"x"],"brightness_pct":-4)"));
    CHECK(set_text() == R"({"state":1})", "what cannot be is left out");
    pub(t, L(R"(,"state":"on","brightness_pct":0)"));
    CHECK(set_text() == R"({"state":0})", "0 % is off");
    g_dev[kBulb].attrs = R"({"state":0})";
    pub(t, L(R"(,"state":"on","brightness_pct":50)"));
    CHECK(set_text() == R"({"state":1,"brightness":127})", "a lamp that is off is turned on as well");
    pub(t, L(""));
    CHECK(set_text() == R"({"state":1})", "no state is a toggle");
    const size_t n = g_set.size();
    pub(t, L(R"(,"state":"off")"), true);
    pub(t, "{\"entity_id\":\"light.a4c13800000000ff_light\",\"state\":\"on\"}");
    pub(t, "{\"entity_id\":\"switch.a4c1380000000002_state\",\"state\":\"on\"}");
    pub(t, "not json");
    pub(t, L(R"(,"state":"dance")"));
    CHECK(g_set.size() == n, "a retained command, another panel's device, another kind, no JSON and an unknown word do nothing");
}

static void test_other_commands() {
    devices();
    connect();
#define SW "\"entity_id\":\"switch.a4c1380000000002_state\""
    pub("hometiles/cmnd/switch", "{" SW ",\"state\":\"on\"}");
    CHECK(g_set.back().first == kPlug && set_text() == R"({"state":1})", "a switch");
    pub("hometiles/cmnd/switch", "{" SW ",\"state\":\"toggle\"}");
    CHECK(set_text() == R"({"state":1})", "a switch that is off toggles on");

#define CL "\"entity_id\":\"climate.a4c1380000000003_climate\""
    const char* c = "hometiles/cmnd/climate";
    pub(c, "{" CL ",\"command\":\"set_temperature\",\"temperature\":22.5}");
    CHECK(set_text() == R"({"current_heating_setpoint":22.5})", "a temperature");
    pub(c, "{" CL ",\"command\":\"set_hvac_mode\",\"hvac_mode\":\"off\"}");
    CHECK(set_text() == R"({"system_mode":"off"})", "a mode");
    pub(c, "{" CL ",\"command\":\"set_preset_mode\",\"preset_mode\":\"comfort\"}");
    CHECK(set_text() == R"({"preset":"comfort"})", "a preset");
    size_t n = g_set.size();
    pub(c, "{" CL ",\"command\":\"set_temperature\",\"temperature\":31}");
    pub(c, "{" CL ",\"command\":\"set_temperature\",\"temperature\":\"nan\"}");
    pub(c, "{" CL ",\"command\":\"set_hvac_mode\",\"hvac_mode\":\"cool\"}");
    pub(c, "{" CL ",\"command\":\"set_fan_mode\",\"fan_mode\":\"high\"}");
    pub(c, "{" CL ",\"command\":\"explode\"}");
    CHECK(g_set.size() == n, "past the range, no number, a mode it lacks, no fan, an unknown command: nothing");

#define CV "\"entity_id\":\"cover.a4c1380000000004_cover\""
    const char* v = "hometiles/cmnd/cover";
    pub(v, "{" CV ",\"command\":\"open_cover\"}");
    CHECK(set_text() == R"({"state":"OPEN"})", "open");
    pub(v, "{" CV ",\"command\":\"stop_cover\"}");
    CHECK(set_text() == R"({"state":"STOP"})", "stop");
    pub(v, "{" CV ",\"command\":\"set_cover_position\",\"position\":30}");
    CHECK(set_text() == R"({"position":30})", "a position");
    pub(v, "{" CV ",\"command\":\"toggle\"}");
    CHECK(set_text() == R"({"state":"CLOSE"})", "an open blind toggles closed");
    n = g_set.size();
    pub(v, "{" CV ",\"command\":\"set_cover_position\",\"position\":130}");
    pub(v, "{" CV ",\"command\":\"open_cover_tilt\"}");
    g_dev[kBlind].attrs = "{}";
    pub(v, "{" CV ",\"command\":\"toggle\"}");
    CHECK(g_set.size() == n, "past the range, no tilt, a toggle from an unknown state: nothing");

    // A blind with a position only, open at 0.
    g_dev[kBlind] = {"Blind", R"([{"name":"position","type":"numeric","access":7,"value_min":0,"value_max":200},{"name":"tilt","type":"numeric","access":7,"value_min":0,"value_max":50}])",
                     R"({"position":50,"tilt":25})"};
    connect();
    sub(st("cover", "a4c1380000000004_cover"));
    CHECK(last(st("cover", "a4c1380000000004_cover")) == R"({"state":"open","available":true,"current_position":25,"current_tilt_position":50,"supported_features":183})", "a blind with its own scale and a tilt");
    pub(v, "{" CV ",\"command\":\"close_cover\"}");
    CHECK(set_text() == R"({"position":0})", "closed by its position");
    pub(v, "{" CV ",\"command\":\"set_cover_tilt_position\",\"tilt_position\":100}");
    CHECK(set_text() == R"({"tilt":50})", "a tilt");
}

static std::string value_cmd(const char* entity, const char* id, const std::string& revision, int64_t deadline, const std::string& value) {
    return std::string("{\"entity_id\":\"") + entity + "\",\"id\":\"" + id + "\",\"session\":\"" + kSession + "\",\"revision\":\"" + revision + "\",\"deadline\":" +
           std::to_string(deadline) + ",\"value\":" + value + "}";
}

static void test_values() {
    devices();
    connect();
    const std::string mode = st("select", "a4c1380000000006_mode", "control"), target = st("number", "a4c1380000000006_target", "control");
    sub(mode);
    sub(target);
    const JsonDocument m = json(last(mode)), t = json(last(target));
    const std::string mrev = m["revision"] | "", trev = t["revision"] | "";
    CHECK(m["version"] == 1 && m["kind"] == "select" && m["available"] == true && m["writable"] == true && m["session"] == kSession && m["options_complete"] == true &&
          m["options"].size() == 3 && m["state"] == "home" && mrev.size() == 16, "a list to choose from");
    CHECK(t["kind"] == "number" && t["min"] == 5 && t["max"] == 30 && t["step"] == 0.5 && t["unit"] == "°C" && t["mode"] == "auto" && t["state"] == "21" && trev.size() == 16, "a number to set");
    const char* c = "hometiles/cmnd/value";
    const char* ack = "hometiles/stat/value";
    auto status = [&] { return std::string(json(last(ack))["status"] | "<none>"); };
#define MODE "select.a4c1380000000006_mode"
#define TARGET "number.a4c1380000000006_target"
    pub(c, value_cmd(MODE, "1", mrev, g_now + 10, "\"away\""));
    CHECK(last(ack) == R"({"entity_id":"select.a4c1380000000006_mode","id":"1","status":"ok"})" && set_text() == R"({"mode":"away"})" && !g_sent.back().retain, "an option is set and confirmed");
    size_t n = g_set.size();
    pub(c, value_cmd(MODE, "1", mrev, g_now + 10, "\"night\""));
    CHECK(status() == "expired" && g_set.size() == n, "the same command twice is done once");
    pub(c, value_cmd(MODE, "2", mrev, g_now + 10, "\"Away\""));
    CHECK(status() == "invalid_option", "no such option");
    pub(c, value_cmd(MODE, "3", "0000000000000000", g_now + 10, "\"away\""));
    CHECK(status() == "changed", "made for another list");
    pub(c, value_cmd(MODE, "4", mrev, g_now - 31, "\"away\""));
    CHECK(status() == "expired", "too old");
    pub(c, value_cmd(MODE, "5", mrev, g_now + 300, "\"away\""));
    CHECK(status() == "expired" && g_set.size() == n, "from the future");
    g_now = 0;
    pub(c, value_cmd(MODE, "6", mrev, 5, "\"away\""));
    CHECK(status() == "ok" && g_set.size() == n + 1, "a hub without the time takes the panel's word");
    g_now = 1000000;
    pub(c, value_cmd(TARGET, "7", trev, g_now, "22.5"));
    CHECK(status() == "ok" && set_text() == R"({"target":22.5})", "a number is set");
    n = g_set.size();
    pub(c, value_cmd(TARGET, "8", trev, g_now, "22.3"));
    CHECK(status() == "invalid_step", "between two steps");
    pub(c, value_cmd(TARGET, "9", trev, g_now, "31"));
    CHECK(status() == "invalid_value", "past the range");
    pub(c, value_cmd(TARGET, "10", trev, g_now, "\"22\""));
    CHECK(status() == "invalid_value" && g_set.size() == n, "a text is no number");
    g_accept = false;
    pub(c, value_cmd(TARGET, "11", trev, g_now, "22"));
    CHECK(status() == "failed", "the device refused");
    g_dev[kHome].attrs = R"({"mode":"away","target":23})";
    g_s->changed(kHome);
    CHECK(json(last(mode))["state"] == "away" && json(last(mode))["revision"] == mrev, "a new value keeps the revision: the panel would drop a finger's drag");
    g_dev[kHome].online = false;
    g_s->changed(kHome);
    CHECK(json(last(target))["available"] == false && json(last(target))["writable"] == false, "nothing to set on a device that is gone");
    pub(c, value_cmd(TARGET, "12", trev, g_now, "22"));
    CHECK(status() == "changed" || status() == "unavailable", "and a command for it is refused");
}

static void test_not_writable() {
    g_dev.clear();
    g_dev[kAlarm] = {"Alarm", R"([{"name":"alarm_state","type":"enum","access":7,"values":["disarmed","armed_away"]},{"name":"siren","type":"binary","access":7}])",
                     R"({"alarm_state":"armed_away","siren":0})", true, true};
    g_dev[kLock] = {"Lock", R"([{"name":"state","type":"enum","access":7,"values":["LOCK","UNLOCK"]},{"name":"lock_state_l1","type":"binary","access":7},
                     {"name":"remote_unlock","type":"binary","access":7},{"name":"pin_code","type":"enum","access":7,"values":["1","2"]}])", R"({"state":"LOCK","lock_state_l1":1})"};
    connect();
    const std::string alarm = st("select", "a4c1380000000007_alarm_state", "control");
    sub(alarm);
    CHECK(json(last(alarm))["writable"] == false && json(last(alarm))["state"] == "armed_away", "the alarm is shown, never set: a panel asks for no PIN");
    const std::string rev = json(last(alarm))["revision"] | "";
    pub("hometiles/cmnd/value", value_cmd("select.a4c1380000000007_alarm_state", "1", rev, g_now, "\"disarmed\""));
    pub("hometiles/cmnd/switch", R"({"entity_id":"switch.a4c1380000000007_siren","state":"on"})");
    const std::string lock = st("select", "a4c1380000000008_state", "control");
    sub(lock);
    pub("hometiles/cmnd/value", value_cmd("select.a4c1380000000008_state", "2", json(last(lock))["revision"] | "", g_now, "\"UNLOCK\""));
    pub("hometiles/cmnd/switch", R"({"entity_id":"switch.a4c1380000000008_lock_state_l1","state":"off"})");
    pub("hometiles/cmnd/switch", R"({"entity_id":"switch.a4c1380000000008_remote_unlock","state":"on"})");
    CHECK(g_set.empty(), "neither the alarm nor a lock takes a command");
    pub(kBridge, kAnnounce, true);
    CHECK(last(kApply).find("pin_code") == std::string::npos, "a code is never on the list");
}

static void test_history() {
    devices();
    connect();
    std::vector<float> h(panel::kHistoryPoints, NAN);
    h[1] = 5; h[143] = 7.25f;
    for (size_t i = 2; i < 143; i++) h[i] = 6;
    g_hist[std::to_string(kPlug) + "power"] = h;
    const char *q = "tab5_lvgl/config/AABBCC/history/request", *r = "tab5_lvgl/config/AABBCC/history/response";
#define PW "\"entity_id\":\"sensor.a4c1380000000002_power\""
    pub(q, "{" PW ",\"hours\":24,\"period_minutes\":5,\"points\":288,\"stat\":\"mean\"}");
    const JsonDocument d = json(last(r));
    CHECK(d["entity_id"] == "sensor.a4c1380000000002_power" && d["hours"] == 24 && d["period_minutes"] == 5 && d["values"].size() == 288, "a day in 288 points");
    CHECK(d["values"][0].isNull() && d["values"][1].isNull() && d["values"][2] == 5 && d["values"][3] == 5 && d["values"][4] == 6 && d["values"][287] == 7.25, "oldest first, nothing before the first value");
    CHECK(!g_sent.back().retain, "an answer is not kept");
    const int n = count(r);
    pub(q, "{" PW ",\"hours\":24,\"period_minutes\":1,\"points\":1440}");
    pub(q, "{\"entity_id\":\"sensor.unknown\",\"hours\":24,\"period_minutes\":5,\"points\":288}");
    CHECK(count(r) == n, "more points than the panel holds, and an unknown value: no answer");
    pub(q, R"({"entity_id":"sensor.a4c1380000000002_energy","hours":24,"period_minutes":5,"points":288})");
    CHECK(json(last(r))["values"].size() == 288 && json(last(r))["values"][287].isNull(), "a value without a history has an empty chart");
    pub(q, R"({"kind":"binary","entity_id":"binary_sensor.a4c1380000000005_contact","hours":168,"max_transitions":50})");
    CHECK(last(r) == R"({"kind":"binary","entity_id":"binary_sensor.a4c1380000000005_contact","hours":168,"history_available":false,"error":"history_unavailable"})", "the history of a state is not kept");
    pub(q, R"({"kind":"editable","entity_id":"number.a4c1380000000006_target","hours":24,"request_id":"77"})");
    CHECK(last(r) == R"({"kind":"number","entity_id":"number.a4c1380000000006_target","hours":24,"request_id":"77","history_available":false,"error":"history_unavailable"})", "nor of a value to set");
    pub("tab5_lvgl/config/AABBCC/energy/request", R"({"period":"week"})");
    CHECK(json(last("tab5_lvgl/config/AABBCC/energy/response"))["period"] == "week" && json(last("tab5_lvgl/config/AABBCC/energy/response"))["entries"].size() == 0, "no energy totals");
}

static void test_garbage() {   // under ASan in test/host/panel_link
    devices();
    connect();
    pub(kBridge, "{\"device_name\":[1,2],\"model\":{}}", true);
    pub(kBridge, std::string(60000, '['), true);
    CHECK(count(kApply) >= 1, "a strange announcement still gets the list");
    uint32_t x = 1;
    for (int i = 0; i < 20000; i++) {
        std::string f = frame(1 + (i & 3), (i & 4) ? "hometiles/cmnd/light" : st("light", H "_light"), R"({"entity_id":"light.)" H R"(_light","state":"on","rgb_color":[1,2,3]})");
        for (int k = 0; k < 3; k++) { x = x * 1103515245 + 12345; f[(x >> 8) % f.size()] = static_cast<char>(x >> 16); }
        g_s->rx(reinterpret_cast<const uint8_t*>(f.data()), (x >> 4) % (f.size() + 1));
    }
    for (int i = 0; i < 3000; i++) sub(st("sensor", "x" + std::to_string(i)));   // more than it remembers
    g_sent.clear();
    g_dev[kDoor].attrs = R"({"contact":0,"battery":11})";
    g_s->changed(kDoor);
    CHECK(last(st("sensor", "a4c1380000000005_battery")) == "11", "past its memory for subscriptions it sends every state");
}

int main() {
    test_frames();
    test_apply();
    test_limits();
    test_states();
    test_light_commands();
    test_other_commands();
    test_values();
    test_not_writable();
    test_history();
    test_garbage();
    std::printf("%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail;
}
