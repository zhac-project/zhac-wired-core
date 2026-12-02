// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A light's `transition` as the user gives it -- seconds, like z2m -- and as the wire and device_cmd take it:
// tenths of a second, 0..65534. One parser for the WebSocket and REST attribute set, the group command and the
// device option, so that every door refuses the same things. Host-tested: test/host/options_transition.
#pragma once
#include <ArduinoJson.h>
#include <cmath>
#include <cstdint>

// The "none" marker of device_shadow / zhc_adapter (65535, never a real value). The same macro as
// zhc_adapter.h: a second, different definition would not compile.
#ifndef ZHAC_TRANSITION_UNSET
#define ZHAC_TRANSITION_UNSET 0xFFFF
#endif

// Seconds 0..6553.4 (a JSON number), rounded to the nearest tenth. false: not a number (a string, a boolean...),
// NaN, negative, or past 6553.4 -- 6553.5 would be 65535, the marker.
inline bool transition_ds_from_json(JsonVariantConst v, uint16_t* ds) {
    if (!v.is<double>()) return false;
    const double s = v.as<double>();
    if (!(s >= 0.0) || s > 6553.5) return false;   // NaN fails the first test; the cap keeps the cast below defined
    const double t = std::floor(s * 10.0 + 0.5);
    if (t > 65534.0) return false;
    *ds = static_cast<uint16_t>(t);
    return true;
}

// A command's optional `transition`, for device_cmd_set_attr_ex: absent or null gives -1 (the device's own option
// decides); a usable value gives its tenths. false: given but unusable -- refuse the command.
inline bool transition_arg(JsonVariantConst v, int32_t* ds) {
    *ds = -1;
    if (v.isNull()) return true;
    uint16_t t = 0;
    if (!transition_ds_from_json(v, &t)) return false;
    *ds = t;
    return true;
}

// The option as device.get shows it, under "transition": seconds, or null for none.
inline void transition_to_json(JsonObject o, uint16_t ds) {
    if (ds == ZHAC_TRANSITION_UNSET) o["transition"] = nullptr;
    else o["transition"] = ds / 10.0;
}
