// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Per-device OTA policy (R10), the pure part: `manual` (the default: the hub updates a device only when asked) or `auto`
// inside a window of the day, the three device options that carry it, and the rules the scheduler applies once a
// minute (ota_feed.cpp). No IDF, no clock reading: the caller passes the minute of the hub's local day. Host-tested in
// main/test/host/test_ota_policy_core.cpp.
//
// The window is minutes after local midnight: `start` and `end` in 0..1440, different, `end` not inside it. `start`
// after `end` crosses midnight (22:00..06:00); 0..1440 is "always". A start of 24:00 is refused: the day begins at
// 00:00, and 1440..x would read as an empty window. The window gates starts only: a transfer that is sending runs to
// its end whatever the clock says; one still downloading or waiting when the window closes is ended.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "ArduinoJson.h"
#include "device_ota_core.h"

namespace otapol {

constexpr uint16_t kDay = 1440;
constexpr uint32_t kCheckMaxAge = 6 * 3600;    // a check of the makers' list is good this long for an automatic device
constexpr uint32_t kRetryGap = 6 * 3600;       // after a failed automatic start the same version waits this long
constexpr uint8_t kMaxFails = 3;               // failed automatic starts of one version, then no more of it
constexpr uint32_t kNotAskedAfter = 30 * 60;   // a waiting transfer the device never asked for ends after this

struct Policy {
    bool automatic = false;
    uint16_t start = 0, end = 0;   // minutes after local midnight; meaningful when automatic
};

inline bool window_ok(uint16_t start, uint16_t end) { return start < kDay && end <= kDay && start != end; }

// `now_min` is the minute of the day, 0..1439. An invalid window is never open.
inline bool in_window(uint16_t now_min, const Policy& p) {
    if (!window_ok(p.start, p.end) || now_min >= kDay) return false;
    return p.start < p.end ? now_min >= p.start && now_min < p.end : now_min >= p.start || now_min < p.end;
}

// "HH:MM", exactly, "00:00" to "24:00" (24:00 only as the end of a window).
inline bool parse_hhmm(const char* s, uint16_t* out) {
    if (!s || strnlen(s, 6) != 5 || s[2] != ':') return false;
    for (int i : {0, 1, 3, 4})
        if (s[i] < '0' || s[i] > '9') return false;
    const int h = (s[0] - '0') * 10 + (s[1] - '0'), m = (s[3] - '0') * 10 + (s[4] - '0');
    if (m > 59 || h > 24 || (h == 24 && m != 0)) return false;
    *out = static_cast<uint16_t>(h * 60 + m);
    return true;
}

// Minutes after midnight as "HH:MM" (out: at least 6 bytes), "00:00" to "24:00". False past 24:00.
inline bool fmt_hhmm(uint16_t minutes, char* out) {
    if (minutes > kDay) return false;
    out[0] = static_cast<char>('0' + minutes / 600);
    out[1] = static_cast<char>('0' + minutes / 60 % 10);
    out[2] = ':';
    out[3] = static_cast<char>('0' + minutes % 60 / 10);
    out[4] = static_cast<char>('0' + minutes % 10);
    out[5] = '\0';
    return true;
}

// ── The device options: ota_policy "manual" | "auto", ota_start, ota_end (minutes, whole numbers) ──

// One of the three keys is part of this call, null included: a present key with no value is a malformed policy (refused
// by policy_from_json), not an absent one, so it can neither slip past the remote link's local_only check nor reach the
// store, where it would make the whole record invalid at the next boot. They travel together: a call that has any of
// them must pass policy_from_json(). Takes the object itself or a variant of it (a frame's args). Found by walking the
// keys: ArduinoJson 7 has no non-deprecated containsKey.
inline bool policy_keys_present(JsonVariantConst d) {
    for (JsonPairConst kv : d.as<JsonObjectConst>()) {
        const char* k = kv.key().c_str();
        if (strcmp(k, "ota_policy") == 0 || strcmp(k, "ota_start") == 0 || strcmp(k, "ota_end") == 0) return true;
    }
    return false;
}

// manual: alone is enough (a window sent with it is ignored). auto: needs both ints, a valid window.
inline bool policy_from_json(const JsonDocument& d, Policy* out) {
    const JsonVariantConst v = d["ota_policy"];
    if (!v.is<const char*>()) return false;
    const char* s = v.as<const char*>();
    if (strcmp(s, "manual") == 0) {
        *out = Policy{};
        return true;
    }
    if (strcmp(s, "auto") != 0 || !d["ota_start"].is<int>() || !d["ota_end"].is<int>()) return false;
    const int a = d["ota_start"].as<int>(), b = d["ota_end"].as<int>();
    if (a < 0 || b < 0 || a > kDay || b > kDay || !window_ok(static_cast<uint16_t>(a), static_cast<uint16_t>(b))) return false;
    *out = Policy{true, static_cast<uint16_t>(a), static_cast<uint16_t>(b)};
    return true;
}

// device.ota.policy.set's args {policy, start?, end?} ("HH:MM" strings: the hub converts) as the options JSON that
// device_options_set takes: {"ota_policy":"manual"} (a window sent with it is ignored) or
// {"ota_policy":"auto","ota_start":<min>,"ota_end":<min>}. `out` is only written on Ok; a buffer too small is BadWindow.
enum class PolicyReq : uint8_t { Ok, BadPolicy, BadWindow };

inline PolicyReq policy_request(JsonVariantConst a, char* out, size_t cap) {
    const JsonVariantConst v = a["policy"];
    if (!v.is<const char*>()) return PolicyReq::BadPolicy;
    const char* p = v.as<const char*>();
    int n;
    if (strcmp(p, "manual") == 0) {
        n = snprintf(out, cap, "{\"ota_policy\":\"manual\"}");
    } else if (strcmp(p, "auto") == 0) {
        uint16_t s = 0, e = 0;
        if (!a["start"].is<const char*>() || !a["end"].is<const char*>() || !parse_hhmm(a["start"].as<const char*>(), &s) ||
            !parse_hhmm(a["end"].as<const char*>(), &e) || !window_ok(s, e))
            return PolicyReq::BadWindow;
        n = snprintf(out, cap, "{\"ota_policy\":\"auto\",\"ota_start\":%u,\"ota_end\":%u}", s, e);
    } else {
        return PolicyReq::BadPolicy;
    }
    return n > 0 && static_cast<size_t>(n) < cap ? PolicyReq::Ok : PolicyReq::BadWindow;
}

// ── Retries: after a failed automatic start the same device and version waits 6 h; three failures for one version stop
// it until a newer version is found or the policy is saved again. RAM only. ──

struct Tries {
    uint32_t version = 0;   // the version the failures were for
    uint32_t last_s = 0;    // when the last one happened (seconds of uptime)
    uint8_t fails = 0;
};

inline bool tries_ok(const Tries& t, uint32_t now, uint32_t version) {
    if (t.fails == 0 || t.version != version) return true;
    return t.fails < kMaxFails && now - t.last_s >= kRetryGap;
}

inline void tries_fail(Tries& t, uint32_t now, uint32_t version) {
    if (t.version != version || t.fails == 0) t = Tries{version, now, 0};
    if (t.fails < kMaxFails) t.fails++;
    t.last_s = now;
}

// An automatic start that came to nothing because the engine or the hub was busy, because the window closed during its
// download (dropped after it, or ended while it ran: the download then finds itself "cancelled"), or because someone
// cancelled it, says nothing about the device.
inline bool counts_as_failure(const char* reason) {
    return strcmp(reason, "too_many") != 0 && strcmp(reason, "busy") != 0 && strcmp(reason, "hub_busy") != 0 &&
           strcmp(reason, "window_closed") != 0 && strcmp(reason, "cancelled") != 0;
}

// An automatic download is done: the update may begin only if its window is still open (and the clock still judges it).
// A device switched to manual meanwhile keeps what runs, as for end_waiting().
inline bool start_window_closed(const Policy& p, bool clock_set, uint16_t now_min) {
    return p.automatic && (!clock_set || !in_window(now_min, p));
}

// ── What the scheduler decides for one device with a policy ──

struct AutoCtx {
    Policy p;
    uint16_t now_min = 0;          // the hub's local minute of the day (only meaningful when clock_set)
    bool clock_set = false;        // else no contact and no start: the window cannot be judged
    bool online = false;           // the device is not offline (the hub's availability rule)
    bool have_identity = false;    // the device's own Query Next Image is on file and not too old
    bool avail_newer = false;      // the makers' list offers it a newer version
    bool fresh_check = false;      // the list was looked up for it within kCheckMaxAge (found something or not)
    bool cap_free = false;         // no transfer is running, and none is being downloaded
    bool backoff_ok = false;       // tries_ok() for the offered version
};

enum class Due : uint8_t { No, Check, Start };

// Check: ask the maker's list (contact only inside the window, with the clock, for an online automatic device).
// Start: download the image and begin the update. A check does not wait for a free transfer or for the retry gap: it is
// how a newer version is found. A check that just ran and found no identity is not repeated for kCheckMaxAge: the
// device answers when it wakes (its own Query Next Image), else the next look is after that.
inline Due auto_due(const AutoCtx& c) {
    if (!c.p.automatic || !c.clock_set || !c.online || !in_window(c.now_min, c.p)) return Due::No;
    if (!c.fresh_check) return Due::Check;
    if (!c.have_identity || !c.avail_newer || !c.cap_free || !c.backoff_ok) return Due::No;
    return Due::Start;
}

// An automatic transfer that is still downloading or waiting: the window closed, or the device did not ask for 30
// minutes. Sending is never ended here. A device switched to manual keeps what runs. Without a clock the window cannot
// be judged; the 30 minutes still count.
enum class End : uint8_t { No, WindowClosed, NotAsked };

inline End end_waiting(devota::State st, const Policy& p, bool clock_set, uint16_t now_min, uint32_t waited_s) {
    if (!p.automatic || (st != devota::State::Waiting && st != devota::State::Fetching)) return End::No;
    if (clock_set && !in_window(now_min, p)) return End::WindowClosed;
    return st == devota::State::Waiting && waited_s >= kNotAskedAfter ? End::NotAsked : End::No;
}

}  // namespace otapol
