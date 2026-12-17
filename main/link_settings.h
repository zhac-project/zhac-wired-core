// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// link_settings -- the weak-link limits as JSON (R8): the `link_thresholds` object of settings.set / POST /api/settings,
// the same object in status, and the `weak` array of flag names that device.get and the device list carry. Header-only
// (ArduinoJson and zb_link_stats.h, no ESP), host-tested in main/test/host.
#pragma once

#include "zb_link_stats.h"

#include "ArduinoJson.h"

// settings.set `link_thresholds`: `v` merged into `t`, all or nothing. false (and `t` untouched) when `v` is not an
// object, a value is not an integer (80.5, "80", true, null), or zblink::set_field refuses a key (unknown, out of range).
// Any subset of the keys is fine; {} changes nothing.
inline bool apply_link_thresholds(JsonVariantConst v, zblink::Thresholds& t) {
    if (!v.is<JsonObjectConst>()) return false;
    zblink::Thresholds n = t;
    for (JsonPairConst kv : v.as<JsonObjectConst>()) {
        if (!kv.value().is<long>() || !zblink::set_field(n, kv.key().c_str(), kv.value().as<long>())) return false;
    }
    t = n;
    return true;
}

// The limits, as status reports them: the keys settings.set takes back.
inline void link_thresholds_json(JsonObject out, const zblink::Thresholds& t) {
    out["lqi"]           = t.lqi;
    out["rssi"]          = t.rssi;
    out["route_changes"] = t.route_changes;
    out["fail_pct"]      = t.fail_pct;
    out["rejoins"]       = t.rejoins;
}

// `weak`: the names of the zblink::Flag bits set in `flags`, in bit order (the names are string literals, kept by pointer).
// Always adds the array; a caller that wants it only when something is weak tests `flags` first.
inline void link_add_weak(JsonObject out, uint8_t flags) {
    JsonArray w = out["weak"].to<JsonArray>();
    for (unsigned bit = 1; bit <= zblink::kRejoins; bit <<= 1)
        if (flags & bit) w.add(zblink::flag_name(bit));
}
