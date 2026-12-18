// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Per-device OTA policy (ota_policy_core.h, R10): the window in minutes after local midnight, the option keys, what
// makes an automatic start due, the retry rules, when a waiting transfer ends, and the table entry that holds a
// policy (ota_feed_core.h).
#include "ota_policy_core.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "ota_feed_core.h"

using namespace otapol;

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

static Policy win(uint16_t s, uint16_t e) { return Policy{true, s, e}; }

static bool from(const char* json, Policy* p) {
    JsonDocument d;
    if (deserializeJson(d, json)) return false;
    return policy_from_json(d, p);
}

// Everything an automatic start needs, and the device is in its window: Start.
static AutoCtx good() {
    AutoCtx c{};
    c.p = win(120, 300);
    c.now_min = 200;
    c.clock_set = c.online = c.have_identity = c.avail_newer = c.fresh_check = c.cap_free = c.backoff_ok = true;
    return c;
}

int main() {
    // ── window_edges ──
    {
        const Policy day = win(120, 300);   // 02:00 to 05:00, the end is not inside
        CHECK(!in_window(119, day) && in_window(120, day) && in_window(299, day) && !in_window(300, day),
              "window_edges: 02:00..05:00 opens at 120 and closes at 300");
        const Policy night = win(1320, 360);   // 22:00 to 06:00 crosses midnight
        CHECK(!in_window(1319, night) && in_window(1320, night) && in_window(1439, night) && in_window(0, night) &&
                  in_window(359, night) && !in_window(360, night) && !in_window(720, night),
              "window_edges: 22:00..06:00 crosses midnight");
        const Policy always = win(0, 1440);
        int in = 0;
        for (uint16_t m = 0; m < 1440; m++) in += in_window(m, always);
        CHECK(in == 1440, "window_edges: 0..1440 is every minute of the day");
        const Policy from_midnight = win(0, 60);
        CHECK(in_window(0, from_midnight) && in_window(59, from_midnight) && !in_window(60, from_midnight),
              "window_edges: 00:00..01:00");
        const Policy to_midnight = win(1380, 1440);
        CHECK(!in_window(1379, to_midnight) && in_window(1380, to_midnight) && in_window(1439, to_midnight) &&
                  !in_window(0, to_midnight),
              "window_edges: 23:00..24:00 ends at midnight, not after it");
        const Policy one = win(100, 101);
        CHECK(in_window(100, one) && !in_window(99, one) && !in_window(101, one), "window_edges: a one-minute window");
        CHECK(!in_window(1440, always) && !in_window(2000, always), "window_edges: a minute past the day is in no window");
        CHECK(!in_window(120, win(300, 300)) && !in_window(120, win(0, 1500)), "window_edges: an invalid window is never open");
    }

    // ── window_valid ──
    {
        CHECK(window_ok(0, 1440) && window_ok(120, 300) && window_ok(1320, 360) && window_ok(1439, 0) && window_ok(0, 1),
              "window_valid: start and end inside the day, different");
        CHECK(!window_ok(300, 300) && !window_ok(0, 0) && !window_ok(1440, 1440), "window_valid: start equal to end is refused");
        CHECK(!window_ok(0, 1441) && !window_ok(1441, 100) && !window_ok(65535, 10), "window_valid: over 1440 is refused");
        CHECK(!window_ok(1440, 0) && !window_ok(1440, 60), "window_valid: a start at 24:00 is refused (the day starts at 00:00)");
        uint16_t m = 7;
        CHECK(parse_hhmm("02:00", &m) && m == 120, "window_valid: parse 02:00");
        CHECK(parse_hhmm("00:00", &m) && m == 0, "window_valid: parse 00:00");
        CHECK(parse_hhmm("24:00", &m) && m == 1440, "window_valid: parse 24:00");
        CHECK(parse_hhmm("23:59", &m) && m == 1439, "window_valid: parse 23:59");
        CHECK(parse_hhmm("22:05", &m) && m == 1325, "window_valid: parse 22:05");
        m = 7;
        CHECK(!parse_hhmm("2:5", &m) && !parse_hhmm("25:00", &m) && !parse_hhmm("12:60", &m) && !parse_hhmm("24:01", &m) &&
                  m == 7,
              "window_valid: 2:5, 25:00, 12:60, 24:01 refused, the output untouched");
        CHECK(!parse_hhmm("", &m) && !parse_hhmm("02-00", &m) && !parse_hhmm("02:000", &m) && !parse_hhmm("0200", &m) &&
                  !parse_hhmm("ab:cd", &m) && !parse_hhmm(" 2:00", &m) && !parse_hhmm("-1:00", &m) && !parse_hhmm(nullptr, &m),
              "window_valid: other shapes refused");
    }

    // ── policy_json ──
    {
        Policy p{true, 1, 2};
        CHECK(from("{\"ota_policy\":\"manual\"}", &p) && !p.automatic, "policy_json: manual alone is fine");
        CHECK(from("{\"ota_policy\":\"manual\",\"ota_start\":99999}", &p) && !p.automatic,
              "policy_json: manual ignores a window");
        CHECK(from("{\"ota_policy\":\"auto\",\"ota_start\":120,\"ota_end\":300}", &p) && p.automatic && p.start == 120 && p.end == 300,
              "policy_json: auto with a window");
        CHECK(from("{\"ota_policy\":\"auto\",\"ota_start\":0,\"ota_end\":1440}", &p) && p.automatic && p.start == 0 && p.end == 1440,
              "policy_json: auto, always");
        CHECK(!from("{\"ota_policy\":\"auto\"}", &p), "policy_json: auto without a window is refused");
        CHECK(!from("{\"ota_policy\":\"auto\",\"ota_start\":120}", &p) && !from("{\"ota_policy\":\"auto\",\"ota_end\":300}", &p),
              "policy_json: auto with half a window is refused");
        CHECK(!from("{\"ota_policy\":\"auto\",\"ota_start\":300,\"ota_end\":300}", &p), "policy_json: start equal to end");
        CHECK(!from("{\"ota_policy\":\"auto\",\"ota_start\":0,\"ota_end\":1441}", &p) &&
                  !from("{\"ota_policy\":\"auto\",\"ota_start\":-1,\"ota_end\":60}", &p) &&
                  !from("{\"ota_policy\":\"auto\",\"ota_start\":60,\"ota_end\":4294967296}", &p),
              "policy_json: out of the day");
        CHECK(!from("{\"ota_policy\":\"auto\",\"ota_start\":\"120\",\"ota_end\":300}", &p) &&
                  !from("{\"ota_policy\":\"auto\",\"ota_start\":120.5,\"ota_end\":300}", &p) &&
                  !from("{\"ota_policy\":\"auto\",\"ota_start\":true,\"ota_end\":300}", &p),
              "policy_json: the window is made of whole numbers");
        CHECK(!from("{\"ota_policy\":\"sometimes\"}", &p) && !from("{\"ota_policy\":\"AUTO\"}", &p) && !from("{\"ota_policy\":1}", &p) &&
                  !from("{\"ota_policy\":null}", &p) && !from("{\"ota_start\":1,\"ota_end\":2}", &p) && !from("{}", &p),
              "policy_json: unknown, mistyped or missing policy");

        JsonDocument d;
        CHECK(!policy_keys_present(d), "policy_json: no keys");
        deserializeJson(d, "{\"debounce_ms\":5,\"ota_policy\":null}");
        CHECK(policy_keys_present(d), "policy_json: a null key is part of the call (and then refused)");
        deserializeJson(d, "{\"debounce_ms\":5,\"ota_start\":null}");
        CHECK(policy_keys_present(d), "policy_json: a null ota_start is part of the call");
        deserializeJson(d, "{\"ota_end\":null}");
        CHECK(policy_keys_present(d), "policy_json: a null ota_end is part of the call");
        deserializeJson(d, "{\"debounce_ms\":5,\"transition\":null}");
        CHECK(!policy_keys_present(d), "policy_json: other keys, null or not, are not");
        deserializeJson(d, "{\"ota_end\":5}");
        CHECK(policy_keys_present(d), "policy_json: any one of the keys is part of the call");
        deserializeJson(d, "{\"ota_start\":5}");
        CHECK(policy_keys_present(d), "policy_json: ota_start alone is part of the call (and then refused)");

        // The longest record: six options at their top and the three keys must fit the 255 bytes the store keeps.
        JsonDocument r;
        r["occupancy_timeout"] = 65535;
        r["no_occupancy_since"] = 65535;
        r["flood_protection"] = 3600000;
        r["debounce_ms"] = 3600000;
        r["throttle_ms"] = 3600000;
        r["transition"] = 6553.4;
        r["ota_policy"] = "auto";
        r["ota_start"] = 1439;
        r["ota_end"] = 1440;
        std::string s;
        serializeJson(r, s);
        std::printf("      longest record: %zu bytes\n", s.size());
        CHECK(s.size() < 255, "policy_json: the longest record serializes under 255 bytes");
    }

    // ── auto_due ──
    {
        CHECK(auto_due(good()) == Due::Start, "auto_due: everything in place starts");
        AutoCtx c = good();
        c.p.automatic = false;
        CHECK(auto_due(c) == Due::No, "auto_due: a manual policy never");
        c = good();
        c.p = win(300, 300);
        CHECK(auto_due(c) == Due::No, "auto_due: an invalid window never");
        c = good();
        c.now_min = 119;
        CHECK(auto_due(c) == Due::No, "auto_due: before the window");
        c.now_min = 300;
        CHECK(auto_due(c) == Due::No, "auto_due: at the window's end");
        c = good();
        c.clock_set = false;
        CHECK(auto_due(c) == Due::No, "auto_due: the clock is not set: nothing starts");
        c = good();
        c.online = false;
        CHECK(auto_due(c) == Due::No, "auto_due: the device is offline");
        c = good();
        c.avail_newer = false;
        CHECK(auto_due(c) == Due::No, "auto_due: nothing newer found");
        c = good();
        c.cap_free = false;
        CHECK(auto_due(c) == Due::No, "auto_due: another transfer runs or is downloading");
        c = good();
        c.backoff_ok = false;
        CHECK(auto_due(c) == Due::No, "auto_due: a failed try still waits");

        c = good();
        c.fresh_check = false;
        CHECK(auto_due(c) == Due::Check, "auto_due: a check older than 6 h is made again");
        c.avail_newer = false;
        CHECK(auto_due(c) == Due::Check, "auto_due: and again when nothing was found");
        c = good();
        c.have_identity = false;
        c.fresh_check = false;
        CHECK(auto_due(c) == Due::Check, "auto_due: an unknown identity with no recent check is asked for");
        c.fresh_check = true;
        CHECK(auto_due(c) == Due::No, "auto_due: a check that just ran found no identity: wait for the device to ask itself");
        c = good();
        c.fresh_check = false;
        c.cap_free = false;
        c.backoff_ok = false;
        CHECK(auto_due(c) == Due::Check, "auto_due: a check does not wait for a free transfer, nor for the retry gap (a newer version resets it)");

        // a check is contact with a maker's server: only inside the window, with the clock, for an online automatic device
        const AutoCtx base = [] { AutoCtx b = good(); b.fresh_check = false; return b; }();
        c = base; c.p.automatic = false;
        CHECK(auto_due(c) == Due::No, "auto_due: no check for a manual device");
        c = base; c.p = win(300, 300);
        CHECK(auto_due(c) == Due::No, "auto_due: no check with an invalid window");
        c = base; c.now_min = 500;
        CHECK(auto_due(c) == Due::No, "auto_due: no check outside the window");
        c = base; c.clock_set = false;
        CHECK(auto_due(c) == Due::No, "auto_due: no check without a clock");
        c = base; c.online = false;
        CHECK(auto_due(c) == Due::No, "auto_due: no check for an offline device");
    }

    // ── tries_ok ──
    {
        constexpr uint32_t H = 3600, V1 = 0x01020304, V2 = 0x01020305;
        Tries t;
        CHECK(tries_ok(t, 0, V1) && tries_ok(t, 100, V1), "tries: a fresh device may try at once");
        tries_fail(t, 1000, V1);
        CHECK(!tries_ok(t, 1000, V1) && !tries_ok(t, 1000 + 6 * H - 1, V1) && tries_ok(t, 1000 + 6 * H, V1),
              "tries: after a failure the same version waits 6 h");
        CHECK(tries_ok(t, 1001, V2), "tries: a newer version is tried at once");
        tries_fail(t, 1000 + 6 * H, V1);
        CHECK(!tries_ok(t, 1000 + 12 * H - 1, V1) && tries_ok(t, 1000 + 12 * H, V1), "tries: the second failure waits 6 h again");
        tries_fail(t, 1000 + 12 * H, V1);
        CHECK(!tries_ok(t, 1000 + 18 * H, V1) && !tries_ok(t, 1000 + 1000 * H, V1), "tries: three failures for one version stop it");
        CHECK(tries_ok(t, 1000 + 12 * H, V2), "tries: a newer version starts over");
        tries_fail(t, 5000, V2);
        CHECK(!tries_ok(t, 5001, V2) && tries_ok(t, 5000 + 6 * H, V2) && t.fails == 1 && t.version == V2,
              "tries: counting restarts for the new version");
        t = Tries{};
        CHECK(tries_ok(t, 0, V1) && t.fails == 0, "tries: saving the policy again clears them");
        for (int i = 0; i < 300; i++) tries_fail(t, 10, V1);
        CHECK(t.fails == kMaxFails && !tries_ok(t, 1000000, V1), "tries: the count stops at the limit");
        CHECK(!counts_as_failure("too_many") && !counts_as_failure("busy") && !counts_as_failure("hub_busy") &&
                  counts_as_failure("download_failed") && counts_as_failure("mismatch") && counts_as_failure("bad_sum") &&
                  counts_as_failure("radio_down") && counts_as_failure("not_an_ota_file"),
              "tries: a start refused because the engine or the hub is busy is no failure of the device");
        CHECK(!counts_as_failure("window_closed") && !counts_as_failure("cancelled"),
              "tries: an image dropped because the window closed meanwhile, or a download cancelled, burns no retry");
    }

    // ── start_window_closed: the check after an automatic download, before the update begins ──
    {
        const Policy p{true, 120, 300};   // 02:00..05:00
        CHECK(!start_window_closed(p, true, 120) && !start_window_closed(p, true, 299), "start_window_closed: inside the window it begins");
        CHECK(start_window_closed(p, true, 300) && start_window_closed(p, true, 119), "  outside it is dropped");
        CHECK(start_window_closed(p, false, 200), "  without the clock the window cannot be judged: dropped");
        CHECK(!start_window_closed(Policy{true, 1320, 360}, true, 30) && start_window_closed(Policy{true, 1320, 360}, true, 700),
              "  across midnight");
        CHECK(!start_window_closed(Policy{}, true, 1000) && !start_window_closed(Policy{}, false, 0),
              "  a device switched to manual keeps what runs (as end_waiting)");
    }

    // ── end_waiting ──
    {
        using devota::State;
        const Policy p = win(120, 300);
        constexpr uint32_t half = 30 * 60;
        CHECK(end_waiting(State::Waiting, p, true, 299, 10) == End::No, "end_waiting: waiting inside the window goes on");
        CHECK(end_waiting(State::Waiting, p, true, 300, 10) == End::WindowClosed, "end_waiting: the window closes on a waiting transfer");
        CHECK(end_waiting(State::Fetching, p, true, 300, 10) == End::WindowClosed, "end_waiting: and on a download");
        CHECK(end_waiting(State::Sending, p, true, 300, 10) == End::No && end_waiting(State::Sending, p, true, 1000, 99999) == End::No,
              "end_waiting: a transfer that is sending runs to its end");
        CHECK(end_waiting(State::Waiting, p, true, 200, half - 1) == End::No && end_waiting(State::Waiting, p, true, 200, half) == End::NotAsked,
              "end_waiting: 30 minutes without a query from the device");
        CHECK(end_waiting(State::Fetching, p, true, 200, half * 4) == End::No, "end_waiting: a download is not 'not asked'");
        CHECK(end_waiting(State::Waiting, p, true, 300, half) == End::WindowClosed, "end_waiting: the window comes first");
        CHECK(end_waiting(State::Waiting, p, false, 0, 10) == End::No && end_waiting(State::Waiting, p, false, 0, half) == End::NotAsked,
              "end_waiting: no clock: no window to judge, the 30 minutes still count");
        CHECK(end_waiting(State::Waiting, Policy{}, true, 300, half * 9) == End::No,
              "end_waiting: a device switched to manual keeps what runs");
        CHECK(end_waiting(State::Done, p, true, 300, half) == End::No && end_waiting(State::Failed, p, true, 300, half) == End::No &&
                  end_waiting(State::Idle, p, true, 300, half) == End::No && end_waiting(State::Cancelled, p, true, 300, half) == End::No,
              "end_waiting: an ended transfer is left alone");
        CHECK(end_waiting(State::Waiting, win(1320, 360), true, 100, 10) == End::No &&
                  end_waiting(State::Waiting, win(1320, 360), true, 400, 10) == End::WindowClosed,
              "end_waiting: across midnight");
    }

    // ── the table entry that holds a policy ──
    {
        otafeed::Info tab[3];
        const Policy a = win(120, 300);
        CHECK(otafeed::info_set_policy(tab, 3, 0xA, a), "policy_entry: an automatic policy makes an entry");
        const otafeed::Info* e = otafeed::info_find(tab, 3, 0xA);
        CHECK(e && e->has_policy && e->pol.automatic && e->pol.start == 120 && e->pol.end == 300 && !e->ident,
              "policy_entry: the entry holds it (and is not evicted) before the device was ever heard");
        otafeed::info_find(tab, 3, 0xA)->tries.fails = 2;
        CHECK(otafeed::info_set_policy(tab, 3, 0xA, win(0, 1440)) && e->pol.end == 1440 && e->tries.fails == 0 && e->has_policy,
              "policy_entry: saving it again replaces it and clears the tries");
        CHECK(otafeed::info_set_policy(tab, 3, 0xA, Policy{}) && !e->has_policy && !e->pol.automatic && e->tries.fails == 0,
              "policy_entry: back to manual lets the entry go");
        CHECK(otafeed::info_set_policy(tab, 3, 0xB, Policy{}) && !otafeed::info_find(tab, 3, 0xB),
              "policy_entry: manual is the default: no entry is made for it");
        CHECK(otafeed::info_set_policy(tab, 3, 0xB, a) && otafeed::info_set_policy(tab, 3, 0xC, a), "policy_entry: three devices");
        otafeed::info_find(tab, 3, 0xA)->has_policy = true;   // all three held
        CHECK(!otafeed::info_set_policy(tab, 3, 0xD, a) && !otafeed::info_find(tab, 3, 0xD),
              "policy_entry: every entry held: an automatic policy is refused, nothing is evicted");
        CHECK(otafeed::info_set_policy(tab, 3, 0xD, Policy{}), "policy_entry: but manual always works");
        CHECK(!otafeed::info_set_policy(tab, 3, 0, a), "policy_entry: no device, no policy");
    }


    // ── a device reported a successful Upgrade End ──
    {
        using otafeed::Info;
        auto fresh = [](Info* t, uint32_t cur, uint32_t avail) {
            devota::Query q;
            q.manuf = 0x1286;
            q.image_type = 0x0101;
            q.version = cur;
            Info* e = otafeed::info_on_query(t, 4, 0xA, q, 100);
            e->has_avail = true;
            e->avail.manuf = 0x1286;
            e->avail.type = 0x0101;
            e->avail.version = avail;
            return e;
        };
        Info tab[4];
        Info* e = fresh(tab, 10, 12);
        CHECK(otafeed::info_on_done(tab, 4, 0xA, 0x1286, 0x0101, 12) == e && e->cur_ver == 12 && !e->has_avail && e->ident,
              "info_on_done: the device runs the offered version now: nothing is offered, the identity is kept");
        e = fresh(tab, 10, 15);
        otafeed::info_on_done(tab, 4, 0xA, 0x1286, 0x0101, 12);
        CHECK(e->cur_ver == 12 && e->has_avail && e->avail.version == 15, "info_on_done: a newer one than it got is still offered");
        e = fresh(tab, 10, 12);
        otafeed::info_on_done(tab, 4, 0xA, 0x1286, 0x0202, 12);
        CHECK(!e->ident && e->has_avail && e->cur_ver == 10, "info_on_done: another image type: what it runs is unknown, what was found stays");
        e = fresh(tab, 20, 12);
        otafeed::info_on_done(tab, 4, 0xA, 0x1286, 0x0101, 12);
        CHECK(e->cur_ver == 20, "info_on_done: never moves the version back");
        CHECK(otafeed::info_on_done(tab, 4, 0xB, 0x1286, 0x0101, 12) == nullptr && !otafeed::info_find(tab, 4, 0xB),
              "info_on_done: a device with no entry gets none");
    }

    // ── device.ota.policy.set: the page's "HH:MM" strings into the options JSON, and back ──
    {
        char t[8];
        CHECK(fmt_hhmm(120, t) && std::strcmp(t, "02:00") == 0, "fmt_hhmm: 120 is 02:00");
        CHECK(fmt_hhmm(0, t) && std::strcmp(t, "00:00") == 0 && fmt_hhmm(1439, t) && std::strcmp(t, "23:59") == 0 &&
                  fmt_hhmm(1440, t) && std::strcmp(t, "24:00") == 0,
              "fmt_hhmm: 00:00, 23:59 and 24:00");
        uint16_t m = 0;
        bool round = true;
        for (uint16_t v = 0; v <= 1440; v++) round = round && fmt_hhmm(v, t) && parse_hhmm(t, &m) && m == v;
        CHECK(round, "fmt_hhmm: every minute of the day and 24:00 parse back to itself");
        CHECK(!fmt_hhmm(1441, t), "fmt_hhmm: past 24:00 refused");

        auto req = [](const char* json, std::string* out) {
            JsonDocument d;
            deserializeJson(d, json);
            char buf[96];
            const PolicyReq r = policy_request(d.as<JsonVariantConst>(), buf, sizeof(buf));
            *out = buf;
            return r;
        };
        std::string o;
        CHECK(req("{\"policy\":\"manual\"}", &o) == PolicyReq::Ok && o == "{\"ota_policy\":\"manual\"}",
              "policy_request: manual alone");
        CHECK(req("{\"policy\":\"manual\",\"start\":\"zz\"}", &o) == PolicyReq::Ok && o == "{\"ota_policy\":\"manual\"}",
              "policy_request: a window sent with manual is ignored");
        CHECK(req("{\"policy\":\"auto\",\"start\":\"02:00\",\"end\":\"05:00\"}", &o) == PolicyReq::Ok &&
                  o == "{\"ota_policy\":\"auto\",\"ota_start\":120,\"ota_end\":300}",
              "policy_request: auto becomes minutes");
        CHECK(req("{\"policy\":\"auto\",\"start\":\"22:00\",\"end\":\"24:00\"}", &o) == PolicyReq::Ok &&
                  o == "{\"ota_policy\":\"auto\",\"ota_start\":1320,\"ota_end\":1440}",
              "policy_request: a window to 24:00");
        CHECK(req("{\"policy\":\"auto\",\"start\":\"22:00\",\"end\":\"06:00\"}", &o) == PolicyReq::Ok,
              "policy_request: across midnight");
        CHECK(req("{}", &o) == PolicyReq::BadPolicy && req("{\"policy\":null}", &o) == PolicyReq::BadPolicy &&
                  req("{\"policy\":\"always\"}", &o) == PolicyReq::BadPolicy && req("{\"policy\":1}", &o) == PolicyReq::BadPolicy &&
                  req("{\"policy\":\"Auto\"}", &o) == PolicyReq::BadPolicy,
              "policy_request: missing, null, unknown, not a string or another case is bad_policy");
        CHECK(req("{\"policy\":\"auto\"}", &o) == PolicyReq::BadWindow &&
                  req("{\"policy\":\"auto\",\"start\":\"02:00\"}", &o) == PolicyReq::BadWindow &&
                  req("{\"policy\":\"auto\",\"start\":\"2:00\",\"end\":\"05:00\"}", &o) == PolicyReq::BadWindow &&
                  req("{\"policy\":\"auto\",\"start\":120,\"end\":300}", &o) == PolicyReq::BadWindow,
              "policy_request: auto without both HH:MM strings is bad_window");
        CHECK(req("{\"policy\":\"auto\",\"start\":\"02:00\",\"end\":\"02:00\"}", &o) == PolicyReq::BadWindow &&
                  req("{\"policy\":\"auto\",\"start\":\"24:00\",\"end\":\"05:00\"}", &o) == PolicyReq::BadWindow &&
                  req("{\"policy\":\"auto\",\"start\":\"25:00\",\"end\":\"05:00\"}", &o) == PolicyReq::BadWindow,
              "policy_request: an empty window, a start of 24:00 and 25:00 are bad_window");
        char tiny[8];
        JsonDocument d;
        deserializeJson(d, "{\"policy\":\"auto\",\"start\":\"02:00\",\"end\":\"05:00\"}");
        CHECK(policy_request(d.as<JsonVariantConst>(), tiny, sizeof(tiny)) == PolicyReq::BadWindow,
              "policy_request: a buffer too small is refused, never cut");

        // the remote link's check reads the args of the frame, a variant of the whole document
        JsonDocument a;
        deserializeJson(a, "{\"args\":{\"ieee\":\"0x1\",\"transition\":2}}");
        CHECK(!policy_keys_present(a["args"]), "policy_keys_present: the args of an options call without the keys");
        deserializeJson(a, "{\"args\":{\"ieee\":\"0x1\",\"ota_end\":300}}");
        CHECK(policy_keys_present(a["args"]), "policy_keys_present: the args of a call with one of them");
        deserializeJson(a, "{\"args\":{\"ieee\":\"0x1\",\"ota_policy\":null}}");
        CHECK(policy_keys_present(a["args"]), "policy_keys_present: a null policy in the args counts (the remote link refuses it)");
        deserializeJson(a, "{}");
        CHECK(!policy_keys_present(a["args"]), "policy_keys_present: a frame with no args");
    }

    std::printf("%s\n", g_fail ? "SOME CHECKS FAILED" : "all checks passed");
    return g_fail ? 1 : 0;
}
