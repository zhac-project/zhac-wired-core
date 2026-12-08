// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A text value the decoder marked JSON (zcl_attribute.h kZclJsonMark; ShadowText::json): a z2m list or composite
// expose (the FP400 zone list), published as JSON on WS, REST and MQTT, as z2m does, not as a string (round
// 2026-12-07 C10 ruling). Parsed first (bounded: ZHAC_TEXT_MAX - 1 bytes, ArduinoJson's nesting limit), in PSRAM,
// and written out again from the parse, so only valid JSON leaves; an object or array only. Anything else, and JSON
// that does not parse or holds a control character, is shown as its text.
#pragma once

#include "ArduinoJson.h"
#include "device_shadow.h"
#include "psram_json.h"

// A string with a byte below 0x20 once decoded ("\u0001" in the text): ArduinoJson writes it out raw, which is not
// JSON (review N1; a device can forge the JSON mark). Such JSON is shown as its text instead.
inline bool json_has_control(const char* s) {
    for (; s && *s; ++s)
        if (static_cast<unsigned char>(*s) < 0x20) return true;
    return false;
}
inline bool json_clean(JsonVariantConst v) {   // depth is ArduinoJson's nesting limit (10)
    if (v.is<const char*>()) return !json_has_control(v.as<const char*>());
    if (v.is<JsonArrayConst>()) {
        for (JsonVariantConst e : v.as<JsonArrayConst>())
            if (!json_clean(e)) return false;
        return true;
    }
    if (v.is<JsonObjectConst>()) {
        for (JsonPairConst kv : v.as<JsonObjectConst>())
            if (json_has_control(kv.key().c_str()) || !json_clean(kv.value())) return false;
    }
    return true;   // numbers, bools, null
}

inline bool shadow_json(const ShadowText& t, JsonDocument& doc) {
    if (!t.json || !t.s || deserializeJson(doc, t.s, t.len)) return false;
    return (doc.is<JsonObjectConst>() || doc.is<JsonArrayConst>()) && json_clean(doc.as<JsonVariantConst>());
}

// `dst` (a member or element proxy, so the key is made) gets the value of `t`: its JSON when shadow_json takes it,
// else the text (copied).
template <class Dst> void set_shadow_text(Dst dst, const ShadowText& t) {
    JsonDocument j(psram_json());
    if (shadow_json(t, j)) dst.set(j.as<JsonVariantConst>());
    else dst.set(t.s);
}

// A device's shadow attributes as members of `attrs`, the way the hub page and REST show them: no "_" bookkeeping
// keys; numbers as numbers, decimals unscaled (kept x100), texts whole (a long one too; one whose text is gone is
// left out), a JSON-marked text as JSON. One builder for WS device.get and the REST device list (C10 fix round 2).
inline void shadow_attrs_json(JsonObject attrs, uint64_t ieee, const ShadowAttr* sa, uint16_t n) {
    for (uint16_t j = 0; sa && j < n; j++) {
        // As const char*, not the const char[48] it is: ArduinoJson 7 keeps a const array by pointer (it takes it
        // for a literal), and `sa` is freed before the document is written (memory note: const char[N] by pointer).
        const char* key = sa[j].key;
        if (key[0] == '_') continue;
        switch (sa[j].val_type) {
            case VAL_INT:
            case VAL_BOOL: attrs[key] = sa[j].int_val; break;
            case VAL_STR: {
                ShadowText t;
                if (device_shadow_text(ieee, key, sa[j].str_val, &t)) set_shadow_text(attrs[key], t);
                break;
            }
            case VAL_FLOAT: attrs[key] = static_cast<float>(sa[j].int_val) / 100.0f; break;
            default: break;
        }
    }
}
