// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "panel_core.h"

#include "ha_discovery.h"
#include "zcl_attribute.h"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace panel {
namespace {

using std::string_view;

// The panel copies the list into 32,768 bytes and applies what is cut off all the same.
constexpr size_t kApplyMax     = 32000;
constexpr size_t kEditablesMax = 128;     // numbers and selects the panel keeps the values of
constexpr size_t kCommandMax   = 2048;
constexpr size_t kDayMinutes   = 24 * 60;

struct KindInfo { const char *component, *list; };
constexpr KindInfo kKinds[] = {   // in the order of Kind
    {"sensor", "sensors"}, {"binary_sensor", "binary_sensors"}, {"light", "lights"}, {"switch", "switches"},
    {"climate", "climates"}, {"cover", "covers"}, {"number", "numbers"}, {"select", "selects"}};

// Every list of the panel, `sensor_meta` and the like aside. A missing one keeps what the panel had from another source.
constexpr const char* kLists[] = {"sensors", "binary_sensors", "lights", "switches", "media_players", "climates", "covers", "weathers", "numbers",
                                  "selects", "datetimes", "energy", "locks", "alarm_panels", "fans", "vacuums", "calendars", "cameras", "images"};
// What else the panel searches the text for: the first match counts, so a name may not be one.
constexpr const char* kPanelKeys[] = {
    "configured_sensors", "scene_map", "sensor_meta", "binary_sensor_meta", "editable_meta", "weather_meta", "light_meta", "switch_meta", "scene_meta",
    "media_player_meta", "climate_meta", "cover_meta", "lock_meta", "alarm_panel_meta", "fan_meta", "vacuum_meta", "calendar_meta", "camera_meta",
    "entity_id", "name", "unit", "value", "state_kind", "icon", "id", "category"};

// The only presets the panel has names for.
constexpr const char* kPresets[] = {"none", "eco", "away", "boost", "comfort", "home", "sleep", "activity"};

template <class H, H kBasis, H kPrime> struct Fnv {   // an ArduinoJson writer too
    H h = kBasis;
    size_t write(uint8_t c) { h = (h ^ c) * kPrime; return 1; }
    size_t write(const uint8_t* p, size_t n) { for (size_t i = 0; i < n; i++) write(p[i]); return n; }
};
using Fnv32 = Fnv<uint32_t, 2166136261u, 16777619u>;
using Fnv64 = Fnv<uint64_t, 14695981039346656037ull, 1099511628211ull>;

uint32_t hash(string_view s) {
    Fnv32 f;
    f.write(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    return f.h ? f.h : 1;   // 0: nothing sent yet
}

bool eats(string_view* s, string_view end) {   // `s` ends with `end`: takes it off
    if (s->size() <= end.size() || s->substr(s->size() - end.size()) != end) return false;
    s->remove_suffix(end.size());
    return true;
}

Kind kind_of(string_view component) {
    for (size_t i = 0; i < std::size(kKinds); i++) if (component == kKinds[i].component) return static_cast<Kind>(i);
    return Kind::NONE;
}

// Text the panel's own parsers can take: they end a section at the first bracket and a value at the first quote.
void safe_text(const char* in, char* out, size_t cap) {
    size_t n = 0;
    for (; *in && n + 2 < cap; in++) {
        const unsigned char c = static_cast<unsigned char>(*in);
        out[n++] = c < 0x20 || c == 0x7f ? ' ' : c == '[' || c == '{' ? '(' : c == ']' || c == '}' ? ')' : c == '"' ? '\'' : *in;
    }
    if (*in) while (n && (static_cast<unsigned char>(out[n - 1]) & 0xC0) == 0x80) n--;   // cut: not inside a character
    if (*in && n && (static_cast<unsigned char>(out[n - 1]) & 0x80)) n--;
    out[n] = '\0';
    auto is = [&](const char* k) { return !strcmp(out, k); };
    if (std::any_of(std::begin(kLists), std::end(kLists), is) || std::any_of(std::begin(kPanelKeys), std::end(kPanelKeys), is)) {
        out[n] = ' ';
        out[n + 1] = '\0';
    }
}

// A value as bare text, "" when there is none or it does not fit.
const char* text_of(JsonVariantConst v, char* out, size_t cap) {
    out[0] = '\0';
    if (v.isNull()) return out;
    if (const char* s = v.as<const char*>()) snprintf(out, cap, "%s", strlen(s) < cap ? s : "");
    else if (measureJson(v) < cap) serializeJson(v, out, cap);
    return out;
}

// What a state or an option can be for the panel: 1-255 bytes, no control characters.
bool showable(const char* s) {
    const size_t n = strlen(s);
    return n && n <= 255 && std::none_of(s, s + n, [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

void put_number(JsonVariant out, double v) {   // 22, not 22.0: the converters see what the web page sends
    if (v == std::floor(v) && std::fabs(v) < 1e9) out.set(static_cast<int32_t>(v));
    else out.set(v);
}

bool lists(JsonVariantConst options, const char* word) {
    for (JsonVariantConst o : options.as<JsonArrayConst>()) if (o == word) return true;
    return false;
}

bool options_ok(JsonArrayConst o) {   // else the panel takes the list as incomplete
    if (o.size() < 1 || o.size() > 64) return false;
    size_t at = 0;
    for (JsonVariantConst v : o) {
        const char* s = v.as<const char*>();
        if (!s || !showable(s)) return false;
        size_t i = 0;
        for (JsonVariantConst w : o) if (i++ < at && w == s) return false;
        at++;
    }
    return true;
}

// One of a thing's own scale as percent, and back.
int percent(double v, double closed, double open) {
    return open == closed ? 0 : std::clamp(static_cast<int>(std::lround((v - closed) * 100 / (open - closed))), 0, 100);
}
double from_percent(double p, double closed, double open) { return std::round(closed + p * (open - closed) / 100); }

double number(JsonVariantConst v, double fallback) { return v.is<double>() ? v.as<double>() : fallback; }

// The value under the key that a record's `topic` holds.
JsonVariantConst value(const Entity& e, JsonObjectConst attrs, const char* topic) {
    const char* key = e.cfg[topic];
    return key ? attrs[key] : JsonVariantConst();
}

enum Tri { NO, YES, UNKNOWN };
Tri is_on(const Entity& e, JsonObjectConst attrs) {
    const JsonVariantConst v = value(e, attrs, "state_topic");
    return !v.is<double>() ? UNKNOWN : v.as<double>() != 0 ? YES : NO;
}

const char* cover_state(const Entity& e, JsonObjectConst attrs) {
    const JsonVariantConst p = value(e, attrs, "position_topic");
    if (p.is<double>()) return percent(p, e.cfg["position_closed"], e.cfg["position_open"]) > 0 ? "open" : "closed";
    const char* s = value(e, attrs, "state_topic") | "";
    return !strcmp(s, "CLOSE") ? "closed" : !strcmp(s, "OPEN") || !strcmp(s, "STOP") ? "open" : "unknown";
}

void light_json(const Entity& e, JsonObjectConst attrs, bool online, JsonObject o) {
    const Tri on = is_on(e, attrs);
    const bool colour = e.cfg["xy_state_topic"].is<const char*>() || e.cfg["hs_state_topic"].is<const char*>();
    const bool white  = e.cfg["color_temp_state_topic"].is<const char*>();
    o["state"] = !online || on == UNKNOWN ? "unavailable" : on == YES ? "on" : "off";
    JsonArray modes = o["supported_color_modes"].to<JsonArray>();
    if (white) modes.add("color_temp");
    if (colour) modes.add("rgb");
    if (!white && !colour) modes.add("brightness");
    const char* hex = colour ? attrs["color_hex"] | "" : "";
    unsigned rgb = 0;
    char end;
    const bool has_rgb = strlen(hex) == 7 && sscanf(hex, "#%6x%c", &rgb, &end) == 1;
    const JsonVariantConst mired = value(e, attrs, "color_temp_state_topic");
    const bool has_white = mired.is<double>() && mired.as<double>() > 0;
    const char* mode = attrs["color_mode"] | "";
    const bool in_white = has_white && (!has_rgb || !strcmp(mode, "color_temp"));
    o["color_mode"] = in_white ? "color_temp" : has_rgb ? "rgb" : modes[0].as<const char*>();
    const JsonVariantConst b = value(e, attrs, "brightness_state_topic");
    if (b.is<double>()) o["brightness_pct"] = b.as<double>() > 0 ? std::max(1, percent(b, 0, e.cfg["brightness_scale"])) : 0;
    if (in_white) o["color_temp_kelvin"] = std::lround(1e6 / mired.as<double>());
    else if (has_rgb) {
        JsonArray c = o["rgb_color"].to<JsonArray>();
        for (int s = 16; s >= 0; s -= 8) c.add((rgb >> s) & 0xff);
    }
    if (white) {
        o["min_color_temp_kelvin"] = std::lround(1e6 / number(e.cfg["max_mireds"], 500));
        o["max_color_temp_kelvin"] = std::lround(1e6 / number(e.cfg["min_mireds"], 153));
    }
}

// A field that is not known is left out: the panel would take the next word of the text for a null.
void climate_json(const Entity& e, JsonObjectConst attrs, bool online, JsonObject o) {
    char t[64];
    auto num = [&](const char* name, JsonVariantConst v) { if (v.is<double>()) o[name] = v; };
    auto word = [&](const char* name, const char* w) { if (w[0]) o[name] = w; };
    const JsonObjectConst c = e.cfg;
    unsigned can = 0;
    o["available"] = online;
    num("temperature", value(e, attrs, "temperature_state_topic"));
    num("min_temp", c["min_temp"]);
    num("max_temp", c["max_temp"]);
    num("target_temp_step", c["temp_step"]);
    num("current_temperature", value(e, attrs, "current_temperature_topic"));
    o["temperature_unit"] = c["temperature_unit"] == "F" ? "°F" : "°C";
    if (c["temperature_command_topic"].is<const char*>()) can |= 1;
    word("hvac_mode", c["mode_state_topic"].is<const char*>() ? text_of(value(e, attrs, "mode_state_topic"), t, sizeof t) : "heat");
    o["hvac_modes"] = c["modes"];
    const char* action = text_of(value(e, attrs, "action_topic"), t, sizeof t);
    static constexpr const char* kActions[][2] = {{"heat", "heating"}, {"cool", "cooling"}, {"dry", "drying"}, {"1", "heating"}, {"0", "idle"}};
    for (auto& a : kActions) if (!strcmp(action, a[0])) { action = a[1]; break; }
    word("hvac_action", action);
    if (c["fan_mode_command_topic"].is<const char*>()) {
        can |= 8;
        word("fan_mode", text_of(value(e, attrs, "fan_mode_state_topic"), t, sizeof t));
        o["fan_modes"] = c["fan_modes"];
    }
    if (c["preset_mode_command_topic"].is<const char*>()) {
        JsonArray p;
        for (const char* k : kPresets) if (lists(c["preset_modes"], k)) {
            if (p.isNull()) {
                const char* now = text_of(value(e, attrs, "preset_mode_state_topic"), t, sizeof t);
                if (std::any_of(std::begin(kPresets), std::end(kPresets), [&](const char* x) { return !strcmp(x, now); })) o["preset_mode"] = now;
                p = o["preset_modes"].to<JsonArray>();
                can |= 16;
            }
            p.add(k);
        }
    }
    o["supported_features"] = can;
}

void cover_json(const Entity& e, JsonObjectConst attrs, bool online, JsonObject o) {
    const JsonObjectConst c = e.cfg;
    o["state"]     = online ? cover_state(e, attrs) : "unavailable";
    o["available"] = online;
    const JsonVariantConst p = value(e, attrs, "position_topic"), t = value(e, attrs, "tilt_status_topic");
    if (p.is<double>()) o["current_position"] = percent(p, c["position_closed"], c["position_open"]);
    if (t.is<double>()) o["current_tilt_position"] = percent(t, c["tilt_min"], c["tilt_max"]);
    const bool word = c["command_topic"].is<const char*>(), pos = c["set_position_topic"].is<const char*>();
    o["supported_features"] = (word || pos ? 1 | 2 : 0) | (pos ? 4 : 0) | (word && c["payload_stop"].is<const char*>() ? 8 : 0) |
                              (c["tilt_command_topic"].is<const char*>() ? 16 | 32 | 128 : 0);
}

// ── a panel's commands: `c` the command, `m` the set message to fill; false: refused ──

bool on_wanted(const char* want, Tri now, bool* on) {
    if (!want[0] || !strcmp(want, "toggle")) *on = now != YES;
    else if (!strcmp(want, "on")) *on = true;
    else if (!strcmp(want, "off")) *on = false;
    else return false;
    return true;
}

bool switch_command(const Entity& e, JsonObjectConst attrs, JsonObjectConst c, JsonObject m) {
    const char* key = e.cfg["command_topic"];
    bool on;
    if (!key || !on_wanted(c["state"] | "", is_on(e, attrs), &on)) return false;
    m[key] = on ? 1 : 0;
    return true;
}

bool light_command(const Entity& e, JsonObjectConst attrs, JsonObjectConst c, JsonObject m) {
    const char *key = e.cfg["command_topic"], *bkey = e.cfg["brightness_command_topic"], *wkey = e.cfg["color_temp_command_topic"];
    if (!key || !bkey) return false;
    const double pct = number(c["brightness_pct"], -1), kelvin = number(c["color_temp_kelvin"], 0);
    const bool bright = pct > 0 && pct <= 100, white = wkey && kelvin > 0;
    bool colour = e.cfg["xy_command_topic"].is<const char*>() || e.cfg["hs_command_topic"].is<const char*>();
    unsigned rgb = 0;
    for (int i = 0; i < 3 && colour; i++) {
        const int v = c["rgb_color"][i].is<int>() ? c["rgb_color"][i].as<int>() : -1;
        colour = v >= 0 && v <= 255;
        rgb = rgb << 8 | (v & 0xff);
    }
    const char* want = c["state"] | "";
    const Tri now = is_on(e, attrs);
    const bool more = bright || white || colour;
    bool on;
    if (!on_wanted(want[0] || !more ? want : "on", now, &on)) return false;
    if (!on || pct == 0) { m[key] = 0; return true; }
    if (now != YES || !more) m[key] = 1;
    if (bright) m[bkey] = std::max(1, static_cast<int>(from_percent(pct, 0, e.cfg["brightness_scale"])));
    if (colour) {
        char hex[8];
        snprintf(hex, sizeof hex, "#%06x", rgb & 0xffffff);
        m["color_hex"] = static_cast<const char*>(hex);   // const char*: a char[] is copied, a const one is not
    } else if (white) {
        m[wkey] = static_cast<int>(std::clamp(std::round(1e6 / kelvin), number(e.cfg["min_mireds"], 153), number(e.cfg["max_mireds"], 500)));
    }
    return true;
}

bool climate_command(const Entity& e, JsonObjectConst c, JsonObject m) {
    const char* what = c["command"] | "";
    if (!strcmp(what, "set_temperature")) {
        const char* key = e.cfg["temperature_command_topic"];
        const JsonVariantConst t = c["temperature"];
        if (!key || !t.is<double>() || t.as<double>() < number(e.cfg["min_temp"], 5) || t.as<double>() > number(e.cfg["max_temp"], 35)) return false;
        put_number(m[key].to<JsonVariant>(), t);
        return true;
    }
    static constexpr const char* kWords[][4] = {{"set_hvac_mode", "hvac_mode", "modes", "mode_command_topic"},
                                                {"set_fan_mode", "fan_mode", "fan_modes", "fan_mode_command_topic"},
                                                {"set_preset_mode", "preset_mode", "preset_modes", "preset_mode_command_topic"}};
    for (auto& w : kWords) {
        if (strcmp(what, w[0])) continue;
        const char *word = c[w[1]], *key = e.cfg[w[3]];
        if (!word || !key || !lists(e.cfg[w[2]], word)) return false;
        m[key] = word;
        return true;
    }
    return false;
}

bool cover_command(const Entity& e, JsonObjectConst attrs, JsonObjectConst c, JsonObject m) {
    const char *word = e.cfg["command_topic"], *pos = e.cfg["set_position_topic"], *tilt = e.cfg["tilt_command_topic"];
    const char* what = c["command"] | "";
    if (!strcmp(what, "toggle")) {
        const char* now = cover_state(e, attrs);
        what = !strcmp(now, "open") ? "close_cover" : !strcmp(now, "closed") ? "open_cover" : "";
    }
    auto to = [&](const char* key, const char* closed, const char* open, double p) {
        if (!key || !(p >= 0 && p <= 100)) return false;
        m[key] = static_cast<int>(from_percent(p, e.cfg[closed], e.cfg[open]));
        return true;
    };
    const bool open = !strcmp(what, "open_cover");
    if (open || !strcmp(what, "close_cover")) {
        if (!word) return to(pos, "position_closed", "position_open", open ? 100 : 0);
        m[word] = open ? "OPEN" : "CLOSE";
        return true;
    }
    if (!strcmp(what, "stop_cover") && word && e.cfg["payload_stop"].is<const char*>()) {
        m[word] = "STOP";
        return true;
    }
    if (!strcmp(what, "set_cover_position")) return to(pos, "position_closed", "position_open", number(c["position"], -1));
    if (!strcmp(what, "set_cover_tilt_position")) return to(tilt, "tilt_min", "tilt_max", number(c["tilt_position"], -1));
    if (!strcmp(what, "open_cover_tilt")) return to(tilt, "tilt_min", "tilt_max", 100);
    if (!strcmp(what, "close_cover_tilt")) return to(tilt, "tilt_min", "tilt_max", 0);
    return false;
}

}  // namespace

bool decode(const uint8_t* msg, size_t n, Frame* out) {
    if (n < kHeader) return false;
    const size_t t = static_cast<size_t>(msg[2]) << 8 | msg[3];
    if (!t || t > kTopicMax || t > n - kHeader || memchr(msg + kHeader, 0, t)) return false;
    const char* p = reinterpret_cast<const char*>(msg) + kHeader;
    *out = {msg[0], (msg[1] & 1) != 0, {p, t}, {p + t, n - kHeader - t}};
    return true;
}

void header(uint8_t out[kHeader], uint8_t op, bool retain, size_t topic_len) {
    out[0] = op;
    out[1] = retain ? 1 : 0;
    out[2] = static_cast<uint8_t>(topic_len >> 8);
    out[3] = static_cast<uint8_t>(topic_len);
}

Session::Session(const Hooks& h, ArduinoJson::Allocator* alloc, const char* session) : h_(h), alloc_(alloc), cat_(alloc) {
    snprintf(session_, sizeof session_, "%s", session);
}

// ── the list ──

void Session::ensure() { if (!built_) build(); }

void Session::build() {
    built_ = true;
    n_ = left_out_ = editables_ = 0;
    cat_.to<JsonArray>();
    apply_size_ = 1200;   // the names of all the lists
    h_.devices(h_.ctx, [](const Device& d, void* self) { static_cast<Session*>(self)->add_device(d); }, this);
    Fnv32 f;
    serializeJson(cat_, f);
    sig_ = f.h;
}

void Session::add_device(const Device& d) {
    const size_t n = n_, size = apply_size_, editables = editables_;
    struct Ctx { Session* s; const Device* d; } ctx{this, &d};
    full_ = false;
    ha::build_device({d.ieee, d.name, d.vendor, d.model, d.exposes, false}, {"h", "r", "b"},
                     [](const char* component, const char* topic, const char* payload, void* user) {
                         const auto* c = static_cast<Ctx*>(user);
                         if (payload) c->s->add_entity(*c->d, component, topic, payload);
                     }, &ctx, nullptr, nullptr, 0, nullptr, alloc_);
    if (!full_ && !cat_.overflowed()) return;
    while (n_ > n) cat_.as<JsonArray>().remove(--n_);   // whole or not at all
    apply_size_ = size;
    editables_  = editables;
    left_out_++;
}

void Session::add_entity(const Device& d, const char* component, const char* topic, const char* payload) {
    const Kind kind = kind_of(component);
    if (kind == Kind::NONE || full_) return;
    JsonDocument in(alloc_);
    if (deserializeJson(in, payload) || in["entity_category"] == "config") return;
    constexpr size_t kKeyAt = sizeof("r/devices/0123456789abcdef/") - 1;
    char key[ATTR_KEY_MAX] = "";
    if (const char* t = in["state_topic"] | (in["position_topic"] | "")) if (strlen(t) > kKeyAt) snprintf(key, sizeof key, "%s", t + kKeyAt);
    if (zcl_attr_key_is_secret(key)) return;
    // A panel asks for no PIN: it never disarms the alarm and never opens a lock.
    const bool sealed = d.read_only || strstr(key, "lock_state") || strstr(key, "unlock") || lists(in["options"], "UNLOCK");
    if (n_ == kEntities || ((kind == Kind::NUMBER || kind == Kind::SELECT) && ++editables_ > kEditablesMax)) { full_ = true; return; }

    JsonObject o = cat_.add<JsonObject>();
    char id[96], name[160], shown[160];
    int n = snprintf(id, sizeof id, "%s.%016" PRIx64 "_", component, d.ieee);
    const char* object = topic + strlen("h//zhac_0123456789abcdef_") + strlen(component);   // "<key>/config"
    for (; *object && *object != '/' && n + 1 < static_cast<int>(sizeof id); object++) {
        const char c = *object;
        id[n++] = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ? c : '_';
    }
    id[n] = '\0';
    const char *device = in["device"]["name"] | "", *own = in["name"] | "";
    snprintf(name, sizeof name, "%s%s%s", device, own[0] ? " " : "", own);
    safe_text(name, shown, sizeof shown);
    o["id"]   = static_cast<const char*>(id);
    o["name"] = static_cast<const char*>(shown);
    static constexpr const char* kFields[] = {
        "device_class", "unit_of_measurement", "state_class", "payload_on", "brightness_scale", "min_mireds", "max_mireds", "min_temp", "max_temp",
        "temp_step", "temperature_unit", "modes", "preset_modes", "fan_modes", "payload_stop", "position_open", "position_closed", "tilt_min", "tilt_max",
        "min", "max", "step", "mode", "options"};
    for (JsonPairConst p : in.as<JsonObjectConst>()) {
        string_view k = p.key().c_str();
        const char* t = p.value();
        if (t && eats(&k, "_topic")) {
            const bool command = k == "command" || k == "set_position" || eats(&k, "_command");
            if (strlen(t) <= kKeyAt || (command && sealed)) continue;
            char attr[ATTR_KEY_MAX];
            string_view v = t + kKeyAt;
            if (command) eats(&v, "/set");
            snprintf(attr, sizeof attr, "%.*s", static_cast<int>(v.size()), v.data());
            o[p.key().c_str()] = static_cast<const char*>(attr);
        } else if (!p.value().isNull() && std::any_of(std::begin(kFields), std::end(kFields), [&](const char* f) { return p.key() == f; })) {
            o[p.key().c_str()] = p.value();
        }
    }
    // Twice its id, its name, its unit or class, and the words around them, as apply() writes them.
    const char *unit = in["unit_of_measurement"] | "", *cls = in["device_class"] | "";
    apply_size_ += 2 * strlen(id) + 2 * strlen(shown) + strlen(unit) + strlen(cls) + (kind == Kind::BINARY_SENSOR ? 95 : kind == Kind::SENSOR ? 60 : 30);
    if (apply_size_ > kApplyMax) full_ = true;
    e_[n_++] = {d.ieee, o, 0, 0, kind};
}

Entity* Session::find(string_view domain, string_view object) {
    ensure();
    for (size_t i = 0; i < n_; i++) {
        string_view id = e_[i].cfg["id"].as<const char*>();
        if (id.size() == domain.size() + 1 + object.size() && id.substr(0, domain.size()) == domain && id.substr(domain.size() + 1) == object) return &e_[i];
    }
    return nullptr;
}

Entity* Session::find_id(const char* id) {
    const char* dot = strchr(id, '.');
    return dot ? find({id, static_cast<size_t>(dot - id)}, dot + 1) : nullptr;
}

void Session::apply(string_view config) {
    ensure();
    if (!n_) {   // an empty list would wipe the panel's tiles
        applied_ = sig_;
        return;
    }
    JsonDocument d(alloc_);
    for (const char* l : kLists) d[l].to<JsonArray>();
    d["scene_map"].to<JsonObject>();
    for (size_t i = 0; i < n_; i++) d[kKinds[static_cast<size_t>(e_[i].kind)].list].add(e_[i].cfg["id"]);
    // The panel keeps one table of names, whatever section one comes in; `sensor_meta` clears it, so it is first.
    JsonArray sensors = d["sensor_meta"].to<JsonArray>(), binaries = d["binary_sensor_meta"].to<JsonArray>(), others = d["editable_meta"].to<JsonArray>();
    JsonDocument attrs(alloc_);
    bool online = false;
    for (size_t i = 0; i < n_; i++) {
        const Entity& e = e_[i];
        JsonObject m = (e.kind == Kind::SENSOR ? sensors : e.kind == Kind::BINARY_SENSOR ? binaries : others).add<JsonObject>();
        m["entity_id"] = e.cfg["id"];
        m["name"]      = e.cfg["name"];
        if (e.kind == Kind::SENSOR) {
            m["unit"]       = e.cfg["unit_of_measurement"] | "";
            m["state_kind"] = e.cfg["state_class"].is<const char*>() ? "number" : "state";
        } else if (e.kind == Kind::BINARY_SENSOR) {
            if (attrs.isNull() || !i || e_[i - 1].ieee != e.ieee || e_[i - 1].kind != e.kind) online = h_.attrs(h_.ctx, e.ieee, attrs.to<JsonObject>());
            m["device_class"] = e.cfg["device_class"] | "";
            state_text(e, attrs.as<JsonObjectConst>(), online);
            m["state"]     = static_cast<const char*>(text_);
            m["available"] = online;
        }
    }
    if (d.overflowed() || !send_doc(config, "/bridge/apply", d)) return;   // the panel asks again
    applied_ = sig_;
    push_all(true);
}

void Session::reload() {
    if (!built_) return;
    push_all(false);   // what is not the panel's any more is "unavailable" now
    build();
    if (announced_ && sig_ != applied_) apply(config_);
}

// ── states ──

// The state of `e` as the panel wants it, in text_; its length.
size_t Session::state_text(const Entity& e, JsonObjectConst attrs, bool online) {
    JsonDocument d(alloc_);
    auto bare = [&](const char* s) { return static_cast<size_t>(snprintf(text_, sizeof text_, "%s", s)); };
    switch (e.kind) {
    case Kind::LIGHT:   light_json(e, attrs, online, d.to<JsonObject>()); break;
    case Kind::CLIMATE: climate_json(e, attrs, online, d.to<JsonObject>()); break;
    case Kind::COVER:   cover_json(e, attrs, online, d.to<JsonObject>()); break;
    default: {
        if (!online) return bare("unavailable");
        char v[256];
        text_of(value(e, attrs, "state_topic"), v, sizeof v);
        if (!v[0]) return bare("unknown");
        if (e.kind == Kind::BINARY_SENSOR || e.kind == Kind::SWITCH) return bare(strcmp(v, e.cfg["payload_on"] | "1") ? "off" : "on");
        return bare(v);
    }
    }
    return serializeJson(d, text_, sizeof text_);
}

// A number or a list of options, to be set on the panel. The revision covers all but the value: the panel drops an edit
// under way when it changes.
void Session::control_doc(const Entity& e, JsonObjectConst attrs, bool online, JsonDocument& d) {
    const bool num = e.kind == Kind::NUMBER;
    bool can = online && e.cfg["command_topic"].is<const char*>();
    d["version"]   = 1;
    d["kind"]      = num ? "number" : "select";
    d["available"] = online;
    d["writable"]  = false;
    d["session"]   = static_cast<const char*>(session_);
    if (num) {
        d["min"]  = e.cfg["min"];
        d["max"]  = e.cfg["max"];
        d["step"] = number(e.cfg["step"], 1);
        d["mode"] = e.cfg["mode"] | "auto";
        const char* unit = e.cfg["unit_of_measurement"] | "";
        if (unit[0] && strlen(unit) <= 128) d["unit"] = unit;
        can = can && e.cfg["min"].as<double>() < e.cfg["max"].as<double>() && d["step"].as<double>() > 0;
    } else if (options_ok(e.cfg["options"])) {
        d["options_complete"] = true;
        d["options"] = e.cfg["options"];
    } else {
        can = false;
    }
    d["writable"] = can;
    Fnv64 f;
    serializeJson(d, f);
    char v[256], rev[17];
    text_of(value(e, attrs, "state_topic"), v, sizeof v);
    snprintf(rev, sizeof rev, "%016" PRIx64, f.h);
    d["state"]    = static_cast<const char*>(showable(v) ? v : "unknown");
    d["revision"] = static_cast<const char*>(rev);
}

bool Session::subscribed(uint32_t h) const { return all_subs_ || std::find(subs_, subs_ + n_subs_, h) != subs_ + n_subs_; }

// `from`..`to`: entities of one device.
void Session::push(size_t from, size_t to, bool force, bool only_control) {
    if (from >= to || !prefix_[0]) return;
    JsonDocument attrs(alloc_);
    bool have = false, online = false;
    for (size_t i = from; i < to; i++) {
        Entity& e = e_[i];
        const char *id = e.cfg["id"], *dot = strchr(id, '.');
        const bool editable = e.kind == Kind::NUMBER || e.kind == Kind::SELECT;
        for (int control = only_control; control <= editable; control++) {
            char topic[280];
            snprintf(topic, sizeof topic, "%s/%.*s/%s/%s", prefix_, static_cast<int>(dot - id), id, dot + 1, control ? "control" : "state");
            if (!subscribed(hash(topic))) continue;
            if (!have) online = h_.attrs(h_.ctx, e.ieee, attrs.to<JsonObject>());
            have = true;
            size_t n;
            if (control) {
                JsonDocument d(alloc_);
                control_doc(e, attrs.as<JsonObjectConst>(), online, d);
                n = measureJson(d) < sizeof text_ ? serializeJson(d, text_, sizeof text_) : 0;
            } else {
                n = state_text(e, attrs.as<JsonObjectConst>(), online);
            }
            const uint32_t h = hash({text_, n});
            uint32_t& last = control ? e.control : e.state;
            if (!n || (h == last && !force)) continue;
            last = h;
            h_.send(h_.ctx, topic, text_, n, true);
        }
    }
}

void Session::push_all(bool force) {
    for (size_t from = 0, to; from < n_; from = to) {
        for (to = from + 1; to < n_ && e_[to].ieee == e_[from].ieee;) to++;
        push(from, to, force);
    }
}

void Session::changed(uint64_t ieee) {
    size_t from = 0;
    while (from < n_ && e_[from].ieee != ieee) from++;
    size_t to = from;
    while (to < n_ && e_[to].ieee == ieee) to++;
    push(from, to, false);
}

// ── what the panel sends ──

void Session::rx(const uint8_t* msg, size_t n) {
    Frame f;
    if (!decode(msg, n, &f)) return;
    if (f.op == kSub || f.op == kUnsub) return subscribe(f.topic, f.op == kSub);
    if (f.op != kPub) return;
    string_view t = f.topic;
    if (eats(&t, "/bridge")) return announce(t, f.payload);
    if (eats(&t, "/bridge/request")) {
        if (f.payload == "force" || (built_ && sig_ != applied_)) apply(t);
        return;
    }
    if (f.payload.size() > kCommandMax) return;
    if (eats(&t, "/history/request")) return history(t, f.payload);
    if (eats(&t, "/energy/request")) return energy(t, f.payload);
    const size_t slash = t.rfind('/');
    if (slash == t.npos || f.retain) return;
    const string_view kind = t.substr(slash + 1);
    t = t.substr(0, slash);
    if (!eats(&t, "/cmnd")) return;
    if (kind == "value") value_command(t, f.payload);
    else command(kind, f.payload);
}

void Session::subscribe(string_view topic, bool on) {
    string_view t = topic;
    if (!eats(&t, "/state") && !eats(&t, "/control")) return;
    const size_t o = t.rfind('/'), d = o == t.npos || !o ? t.npos : t.rfind('/', o - 1);
    if (d == t.npos || kind_of(t.substr(d + 1, o - d - 1)) == Kind::NONE || d >= sizeof prefix_) return;
    const uint32_t h = hash(topic);
    uint32_t* at = std::find(subs_, subs_ + n_subs_, h);
    if (!on) {
        if (at != subs_ + n_subs_) *at = subs_[--n_subs_];
        return;
    }
    if (at == subs_ + n_subs_) {
        if (n_subs_ == kSubs) all_subs_ = true;
        else subs_[n_subs_++] = h;
    }
    snprintf(prefix_, sizeof prefix_, "%.*s", static_cast<int>(d), t.data());
    Entity* e = find(t.substr(d + 1, o - d - 1), t.substr(o + 1));
    if (e) push(e - e_, e - e_ + 1, true, topic.back() == 'l');
}

void Session::announce(string_view config, string_view text) {
    if (config.size() >= sizeof config_) return;
    snprintf(config_, sizeof config_, "%.*s", static_cast<int>(config.size()), config.data());
    announced_ = true;
    JsonDocument want, d(alloc_);
    want["model"] = true;
    deserializeJson(d, text.data(), text.size(), DeserializationOption::Filter(want));
    safe_text(d["model"] | "", model_, sizeof model_);
    apply(config);
}

bool Session::send_doc(string_view base, const char* suffix, JsonVariantConst doc) {
    char topic[160];
    snprintf(topic, sizeof topic, "%.*s%s", static_cast<int>(base.size()), base.data(), suffix);
    const size_t n = measureJson(doc);
    char* text = n < sizeof text_ ? text_ : static_cast<char*>(alloc_->allocate(n + 1));
    if (!text) return false;
    serializeJson(doc, text, n + 1);
    h_.send(h_.ctx, topic, text, n, !strcmp(suffix, "/bridge/apply"));
    if (text != text_) alloc_->deallocate(text);
    return true;
}

void Session::command(string_view what, string_view text) {
    JsonDocument c(alloc_);
    if (deserializeJson(c, text.data(), text.size())) return;
    Entity* e = find_id(c["entity_id"] | "");
    if (!e || kind_of(what) != e->kind) return;
    JsonDocument a(alloc_), out(alloc_);
    h_.attrs(h_.ctx, e->ieee, a.to<JsonObject>());
    const JsonObjectConst attrs = a.as<JsonObjectConst>(), cmd = c.as<JsonObjectConst>();
    JsonObject m = out.to<JsonObject>();
    bool ok = false;
    switch (e->kind) {
    case Kind::LIGHT:   ok = light_command(*e, attrs, cmd, m); break;
    case Kind::SWITCH:  ok = switch_command(*e, attrs, cmd, m); break;
    case Kind::CLIMATE: ok = climate_command(*e, cmd, m); break;
    case Kind::COVER:   ok = cover_command(*e, attrs, cmd, m); break;
    default: break;
    }
    if (!ok || !h_.set(h_.ctx, e->ieee, m)) push(e - e_, e - e_ + 1, true);   // the tile shows what was asked for: back to what is
}

void Session::value_command(string_view base, string_view text) {
    JsonDocument c(alloc_);
    if (deserializeJson(c, text.data(), text.size())) return;
    const char *id = c["entity_id"] | "", *nr = c["id"] | "";
    if (!id[0] || !nr[0] || strlen(id) > 255 || strlen(nr) > 48) return;
    Entity* e = find_id(id);
    const char* status = e && (e->kind == Kind::NUMBER || e->kind == Kind::SELECT) ? set_value(*e, c.as<JsonObjectConst>()) : "unavailable";
    if (e && strcmp(status, "ok")) push(e - e_, e - e_ + 1, true, true);
    JsonDocument d(alloc_);
    d["entity_id"] = id;
    d["id"]        = nr;
    d["status"]    = status;
    send_doc(base, "/stat/value", d);
}

const char* Session::set_value(const Entity& e, JsonObjectConst c) {
    if (c["session"] != static_cast<const char*>(session_)) return "changed";
    // The panel gives a command ten seconds by its own clock. Without the time here the panel's word is taken.
    const int64_t now = h_.now(h_.ctx), until = c["deadline"] | int64_t{0};
    if (now && (now > until + 30 || until > now + 60)) return "expired";
    char tag[320];
    snprintf(tag, sizeof tag, "%s %s", c["id"].as<const char*>(), c["entity_id"].as<const char*>());
    const uint32_t h = hash(tag);
    if (std::find(seen_, seen_ + kSeen, h) != seen_ + kSeen) return "expired";
    seen_[n_seen_++ % kSeen] = h;

    JsonDocument a(alloc_), ctl(alloc_), out(alloc_);
    const bool online = h_.attrs(h_.ctx, e.ieee, a.to<JsonObject>());
    control_doc(e, a.as<JsonObjectConst>(), online, ctl);
    if (c["revision"] != ctl["revision"]) return "changed";
    const char* key = e.cfg["command_topic"];
    if (!key || !ctl["writable"].as<bool>()) return "unavailable";
    JsonObject m = out.to<JsonObject>();
    const JsonVariantConst v = c["value"];
    if (e.kind == Kind::SELECT) {
        const char* word = v;
        if (!word || !lists(ctl["options"], word)) return "invalid_option";
        m[key] = word;
    } else {
        const double lo = ctl["min"], hi = ctl["max"], step = ctl["step"], x = number(v, NAN);
        if (!(x >= lo && x <= hi)) return "invalid_value";
        const double steps = std::round((x - lo) / step);
        if (std::fabs((x - lo) / step - steps) > 1e-3) return "invalid_step";
        put_number(m[key].to<JsonVariant>(), std::round(std::min(hi, lo + steps * step) * 1e6) / 1e6);
    }
    return h_.set(h_.ctx, e.ieee, m) ? "ok" : "failed";
}

void Session::history(string_view config, string_view text) {
    JsonDocument q(alloc_), d(alloc_);
    if (deserializeJson(q, text.data(), text.size())) return;
    const char *id = q["entity_id"] | "", *kind = q["kind"] | "";
    Entity* e = find_id(id);
    if (!e) return;
    if (kind[0]) {   // only numbers are kept
        d["kind"] = !strcmp(kind, "binary") ? "binary" : !strcmp(kind, "editable") && e->kind == Kind::NUMBER ? "number" : "state";
        for (const char* k : {"entity_id", "hours", "request_id"}) if (!q[k].isNull()) d[k] = q[k];
        d["history_available"] = false;
        d["error"] = "history_unavailable";
        send_doc(config, "/history/response", d);
        return;
    }
    const unsigned hours = q["hours"] | 24u, period = q["period_minutes"] | 5u;
    if (!hours || !period || hours > 24 * 31 || period > kDayMinutes) return;
    const unsigned points = q["points"] | hours * 60 / period;
    if (!points || points > 288) return;   // the panel holds no more
    const char* key = e->cfg["state_topic"];
    float day[kHistoryPoints];
    const bool have = key && h_.history(h_.ctx, e->ieee, key, day);
    d["entity_id"]      = id;
    d["hours"]          = hours;
    d["period_minutes"] = period;
    JsonArray v = d["values"].to<JsonArray>();
    for (unsigned i = 0; i < points; i++) {
        const unsigned ago = hours * 60 - (2 * i + 1) * hours * 30 / points;   // minutes, the middle of the point
        const size_t at = ago / 10;
        if (have && at < kHistoryPoints && !std::isnan(day[kHistoryPoints - 1 - at])) v.add(day[kHistoryPoints - 1 - at]);
        else v.add(nullptr);
    }
    send_doc(config, "/history/response", d);
}

void Session::energy(string_view config, string_view text) {   // none here: the answer stops the panel's asking
    JsonDocument q(alloc_), d(alloc_);
    if (deserializeJson(q, text.data(), text.size())) return;
    d["period"] = q["period"] | "day";
    d["start"]  = "1970-01-01T00:00:00";
    d["entries"].to<JsonArray>();
    send_doc(config, "/energy/response", d);
}

}  // namespace panel
