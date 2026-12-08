// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A text value the decoder marked JSON (zcl_attribute.h kZclJsonMark; ShadowText::json): a z2m list or composite
// expose (the FP400 zone list), published as JSON on WS, REST and MQTT, as z2m does, not as a string (round
// 2026-12-07 C10 ruling). Parsed first (bounded: ZHAC_TEXT_MAX - 1 bytes, ArduinoJson's nesting limit), in PSRAM,
// and written out again from the parse, so only valid JSON leaves; an object or array only. Anything else, and JSON
// that does not parse, is shown as its text.
#pragma once

#include "ArduinoJson.h"
#include "device_shadow.h"
#include "psram_json.h"

inline bool shadow_json(const ShadowText& t, JsonDocument& doc) {
    if (!t.json || !t.s || deserializeJson(doc, t.s, t.len)) return false;
    return doc.is<JsonObjectConst>() || doc.is<JsonArrayConst>();
}

// `dst` (a member or element proxy, so the key is made) gets the value of `t`: its JSON when shadow_json takes it,
// else the text (copied).
template <class Dst> void set_shadow_text(Dst dst, const ShadowText& t) {
    JsonDocument j(psram_json());
    if (shadow_json(t, j)) dst.set(j.as<JsonVariantConst>());
    else dst.set(t.s);
}
