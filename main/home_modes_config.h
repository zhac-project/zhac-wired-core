// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The home's modes ("mode": home, away, night): what the owner may set up and which values an entry takes. Pure (no
// IDF), host-tested in test/host/test_home_modes_config.cpp. The Home device that carries them is home_modes.cpp.
#pragma once

#include <cstddef>
#include <cstdint>

#include <ArduinoJson.h>

#include "zcl_attribute.h"

constexpr uint8_t kHomeModesMax   = 16;
constexpr uint8_t kHomeOptionsMax = 12;
constexpr size_t  kHomeWordMax    = 24;   // a name or an option: 23 characters + NUL
constexpr int32_t kHomeNumberMax  = 1000000;

struct HomeMode {
    enum Type : uint8_t { LIST, SWITCH, NUMBER } type;
    char     name[kHomeWordMax];   // the attribute on the Home device
    uint8_t  n_options;            // LIST
    uint16_t options;              // LIST: where in HomeModes::text the first starts; the others follow, each with its NUL
    int32_t  min, max;             // NUMBER
};

struct HomeModes {
    uint8_t  count;
    HomeMode mode[kHomeModesMax];
    char     text[1024];
};

// Reads {"modes":[{"name","type":"list","options":[...]} | {"name","type":"switch"} | {"name","type":"number","min","max"}]}.
// False with the first problem in `err` ("row 2: ..."; no quotes or backslashes in it); `out` is then unspecified.
bool home_modes_from_json(const char* json, size_t len, HomeModes* out, char* err, size_t cap);
// The same rows, as home_modes_from_json takes them.
void home_modes_to_json(const HomeModes& c, JsonArray rows);
const char* home_mode_option(const HomeModes& c, const HomeMode& m, uint8_t i);

const HomeMode* home_modes_find(const HomeModes& c, const char* name);
// `text` as the entry's value, ready for the shadow. False: not one of its options, no on/off word, not in its range.
bool home_mode_value(const HomeModes& c, const HomeMode& m, const char* text, ZclAttribute* out);
// The value a new entry starts with: the first option, off, the minimum.
void home_mode_first(const HomeModes& c, const HomeMode& m, ZclAttribute* out);
// Is a value the hub kept still one of this entry's?
bool home_mode_keeps(const HomeModes& c, const HomeMode& m, uint8_t val_type, int32_t int_val, const char* str_val);
