// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "home_modes_config.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "user_io_config.h"   // user_io_parse_level

namespace {

constexpr const char* kTypes[] = {"list", "switch", "number"};

bool word_ok(const char* s, bool name) {   // a letter, then letters, digits and _; an option may have capitals and -
    const size_t n = s ? std::strlen(s) : 0;
    if (n == 0 || n >= kHomeWordMax) return false;
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        const bool letter = (c >= 'a' && c <= 'z') || (!name && c >= 'A' && c <= 'Z');
        if (!letter && (i == 0 || !((c >= '0' && c <= '9') || c == '_' || (!name && c == '-')))) return false;
    }
    return true;
}

// Keys that mean something else on every device: a press, a code, a device timer, what the hub adds itself.
bool name_taken(const char* s) {
    static constexpr const char* kOwn[] = {"on_for", "off_for", "on_in", "off_in", "last_seen", "linkquality", "battery", "availability"};
    for (const char* k : kOwn) if (std::strcmp(s, k) == 0) return true;
    return zcl_attr_key_is_momentary(s) || zcl_attr_key_is_secret(s) || zcl_attr_key_is_timer_read(s);
}

bool range_end(JsonVariantConst v, int32_t* out) {
    if (!v.is<int32_t>() || v.as<int32_t>() < -kHomeNumberMax || v.as<int32_t>() > kHomeNumberMax) return false;
    *out = v.as<int32_t>();
    return true;
}

}  // namespace

const char* home_mode_option(const HomeModes& c, const HomeMode& m, uint8_t i) {
    const char* s = c.text + m.options;
    while (i--) s += std::strlen(s) + 1;
    return s;
}

static bool parse_row(JsonObjectConst o, unsigned row, HomeModes* c, size_t* used, char* err, size_t cap) {
    HomeMode& m = c->mode[c->count];
    const char* name = o["name"].as<const char*>();
    if (!word_ok(name, true)) {
        std::snprintf(err, cap, "row %u: the name must be a letter, then up to 22 of a-z 0-9 _", row);
        return false;
    }
    if (name_taken(name)) { std::snprintf(err, cap, "row %u: %s has a meaning of its own on a device: take another name", row, name); return false; }
    if (home_modes_find(*c, name)) { std::snprintf(err, cap, "row %u: %s is used twice", row, name); return false; }
    std::snprintf(m.name, sizeof(m.name), "%s", name);

    const char* type = o["type"].as<const char*>();
    int t = 2;
    while (t >= 0 && !(type && std::strcmp(type, kTypes[t]) == 0)) t--;
    if (t < 0) { std::snprintf(err, cap, "row %u: the type must be list, switch or number", row); return false; }
    m.type = static_cast<HomeMode::Type>(t);

    if (m.type == HomeMode::NUMBER && (!range_end(o["min"], &m.min) || !range_end(o["max"], &m.max) || m.min >= m.max)) {
        std::snprintf(err, cap, "row %u: min and max must be whole numbers up to a million, min the smaller", row);
        return false;
    }
    if (m.type != HomeMode::LIST) return true;
    JsonArrayConst options = o["options"].as<JsonArrayConst>();
    if (options.size() < 2 || options.size() > kHomeOptionsMax) {
        std::snprintf(err, cap, "row %u: a list has 2 to %u options", row, kHomeOptionsMax);
        return false;
    }
    m.options = static_cast<uint16_t>(*used);
    for (JsonVariantConst v : options) {
        const char* s = v.as<const char*>();
        if (!word_ok(s, false)) {
            std::snprintf(err, cap, "row %u: an option is one word: a letter, then up to 22 of a-z A-Z 0-9 _ -", row);
            return false;
        }
        for (uint8_t i = 0; i < m.n_options; i++)
            if (std::strcmp(home_mode_option(*c, m, i), s) == 0) { std::snprintf(err, cap, "row %u: option %s is there twice", row, s); return false; }
        const size_t n = std::strlen(s) + 1;
        if (*used + n > sizeof(c->text)) { std::snprintf(err, cap, "row %u: all options together are too long (%u characters)", row, (unsigned)sizeof(c->text)); return false; }
        std::memcpy(c->text + *used, s, n);
        *used += n;
        m.n_options++;
    }
    return true;
}

bool home_modes_from_json(const char* json, size_t len, HomeModes* out, char* err, size_t cap) {
    JsonDocument doc;
    if (!json || deserializeJson(doc, json, len) || !doc["modes"].is<JsonArrayConst>()) {
        std::snprintf(err, cap, "the body must be an object with a list named modes");
        return false;
    }
    *out = HomeModes{};
    size_t used = 0;
    for (JsonVariantConst row : doc["modes"].as<JsonArrayConst>()) {
        if (out->count == kHomeModesMax) { std::snprintf(err, cap, "up to %u modes", kHomeModesMax); return false; }
        if (!parse_row(row.as<JsonObjectConst>(), out->count + 1u, out, &used, err, cap)) return false;
        out->count++;
    }
    return true;
}

void home_modes_to_json(const HomeModes& c, JsonArray rows) {
    for (uint8_t i = 0; i < c.count; i++) {
        const HomeMode& m = c.mode[i];
        JsonObject o = rows.add<JsonObject>();
        o["name"] = static_cast<const char*>(m.name);   // copied: a char[N] would be kept by pointer
        o["type"] = kTypes[m.type];
        if (m.type == HomeMode::NUMBER) { o["min"] = m.min; o["max"] = m.max; }
        if (m.type == HomeMode::LIST) {
            JsonArray options = o["options"].to<JsonArray>();
            for (uint8_t k = 0; k < m.n_options; k++) options.add(home_mode_option(c, m, k));
        }
    }
}

const HomeMode* home_modes_find(const HomeModes& c, const char* name) {
    for (uint8_t i = 0; i < c.count; i++) if (std::strcmp(c.mode[i].name, name) == 0) return &c.mode[i];
    return nullptr;
}

bool home_mode_keeps(const HomeModes& c, const HomeMode& m, uint8_t val_type, int32_t int_val, const char* str_val) {
    if (m.type == HomeMode::SWITCH) return val_type == VAL_BOOL;
    if (m.type == HomeMode::NUMBER) return val_type == VAL_INT && int_val >= m.min && int_val <= m.max;
    for (uint8_t i = 0; val_type == VAL_STR && i < m.n_options; i++) if (std::strcmp(home_mode_option(c, m, i), str_val) == 0) return true;
    return false;
}

bool home_mode_value(const HomeModes& c, const HomeMode& m, const char* text, ZclAttribute* out) {
    if (m.type == HomeMode::SWITCH) {
        bool on = false;
        if (!user_io_parse_level(text, &on)) return false;
        zcl_attr_set_int(out, m.name, on, VAL_BOOL);
    } else if (m.type == HomeMode::NUMBER) {
        char* end = nullptr;
        const double v = std::strtod(text, &end);
        if (end == text || *end || !(v >= m.min && v <= m.max) || v != std::floor(v)) return false;
        zcl_attr_set_int(out, m.name, static_cast<int32_t>(v), VAL_INT);
    } else {
        if (!home_mode_keeps(c, m, VAL_STR, 0, text)) return false;
        zcl_attr_set_str(out, m.name, text);
    }
    return true;
}

void home_mode_first(const HomeModes& c, const HomeMode& m, ZclAttribute* out) {
    if (m.type == HomeMode::LIST) zcl_attr_set_str(out, m.name, home_mode_option(c, m, 0));
    else zcl_attr_set_int(out, m.name, m.type == HomeMode::NUMBER ? m.min : 0, m.type == HomeMode::NUMBER ? VAL_INT : VAL_BOOL);
}
