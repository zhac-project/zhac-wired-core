// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The `ota` object (R10): what the hub knows of one device's firmware. It is device.get's `ota` and the answer of
// device.ota.get, which adds the engine's session. Pure (ArduinoJson and the cores only): host-tested in
// main/test/host/test_ota_json.cpp; ws_bridge.cpp passes it a copy of the table entry and of the session.
//
//   current   {manuf, image_type, file_version, seen_s}  what the device runs, from its own Query Next Image;
//             seen_s = seconds since it asked. null when the hub has not heard it ask.
//   available {file_version, size, source}               an update a maker's list offered (size 0: not given);
//             null when none, or when it is not newer than what the device runs now.
//   check     {state: idle|checking|ok|failed, reason?, age_s?}   the last look at the list: why it failed, how long ago.
//   policy    "manual" | "auto", with start and end ("HH:MM", the hub's local time) for auto.
//   update_start {queued, reason}   what became of "Update to": queued while the update worker still has the start (the
//             page polls until it is not), reason (null when none) the code the worker refused it with, or the download
//             failed with. It is not `start`: that is the policy window's.
//   session   (device.ota.get only) the REST GET /api/device/ota object of the engine's session, whichever device it is
//             for (its `ieee` says), or null while the engine is idle.
#pragma once

#include <cinttypes>
#include <cstdint>
#include <cstdio>

#include "ArduinoJson.h"
#include "device_ota_core.h"
#include "ota_feed_core.h"
#include "ota_policy_core.h"

namespace otajson {

// The engine's session as GET /api/device/ota sends it (device_ota.cpp send_state): keep the two in step.
inline void fill_session(JsonObject o, const devota::Session& s, uint32_t now_s) {
    char ieee[20];
    snprintf(ieee, sizeof(ieee), "0x%016" PRIX64, s.ieee);
    o["state"] = devota::state_name(s.state);
    o["ieee"] = ieee;   // a char[]: copied
    o["manuf"] = s.h.manuf;
    o["image_type"] = s.h.image_type;
    o["file_version"] = s.h.file_version;
    o["size"] = s.h.total;
    o["offset"] = s.offset;
    o["pct"] = devota::pct(s);
    o["fits"] = devota::fits(s);
    o["reason"] = s.reason;   // a string literal
    o["device_status"] = s.device_status;
    o["elapsed_s"] = now_s - s.since;
    if (s.has_query) {
        o["device_manuf"] = s.dev.manuf;
        o["device_image_type"] = s.dev.image_type;
        o["device_version"] = s.dev.version;
    }
}

// `e`: the device's table entry, nullptr when the hub knows nothing of it. `with_session`: add `session` (null while
// the engine is idle), for device.ota.get.
inline void fill(JsonObject o, const otafeed::Info* e, const devota::Session& ses, uint32_t now_s, bool with_session) {
    if (e && e->ident) {
        JsonObject c = o["current"].to<JsonObject>();
        c["manuf"] = e->manuf;
        c["image_type"] = e->type;
        c["file_version"] = e->cur_ver;
        c["seen_s"] = now_s - e->seen_s;
    } else {
        o["current"] = nullptr;
    }
    if (e && e->ident && e->has_avail && otafeed::newer(e->avail, e->cur_ver)) {
        JsonObject a = o["available"].to<JsonObject>();
        a["file_version"] = e->avail.version;
        a["size"] = e->avail.size;
        const otafeed::Feed* f = otafeed::feed_for(e->avail.manuf);
        a["source"] = f ? f->name : "";
    } else {
        o["available"] = nullptr;
    }
    JsonObject k = o["check"].to<JsonObject>();
    k["state"] = e ? otafeed::check_name(e->check) : "idle";
    if (e && e->check == otafeed::Check::Failed && e->reason[0]) k["reason"] = e->reason;   // a string literal
    if (e && e->checked_s) k["age_s"] = now_s - e->checked_s;
    if (e && e->has_policy && e->pol.automatic) {
        char t[6];
        o["policy"] = "auto";
        if (otapol::fmt_hhmm(e->pol.start, t)) o["start"] = t;   // a char[]: copied
        if (otapol::fmt_hhmm(e->pol.end, t)) o["end"] = t;
    } else {
        o["policy"] = "manual";
    }
    JsonObject u = o["update_start"].to<JsonObject>();
    u["queued"] = e && e->has_job && e->job_start;
    if (e && e->start_reason[0]) u["reason"] = e->start_reason;   // a string literal
    else u["reason"] = nullptr;
    if (!with_session) return;
    if (ses.state == devota::State::Idle) o["session"] = nullptr;
    else fill_session(o["session"].to<JsonObject>(), ses, now_s);
}

}  // namespace otajson
