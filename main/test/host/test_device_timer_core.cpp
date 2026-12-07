// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Device timers (spec extra/docs/superpowers/specs/2026-12-03-device-timers-design.md): the
// key parsing, the set / cancel / order / range / full rules, the cancel rules, confirming
// and resends, every row of the boot table, the clock conversion, storage and removal.
#include "device_timer_core.h"

#include <cstdio>
#include <cstring>
#include <random>
#include <string>

using namespace dtimer;

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

constexpr uint32_t W = 1796308320;   // 2026-12-03T14:32:00Z
constexpr uint64_t kDev = 0x00158D0000000001ULL, kDev2 = 0x00158D0000000002ULL;

static Gang gang(uint64_t ieee, const char* key) {
    Gang g{}; g.ieee = ieee; std::snprintf(g.key, sizeof(g.key), "%s", key); return g;
}
static const Gang G = gang(kDev, "state");
static Clock at(uint32_t mono, uint32_t wall = 0) { return Clock{mono, wall}; }
static bool same(const Gang& a, const Gang& b) { return a.ieee == b.ieee && std::strcmp(a.key, b.key) == 0; }

// tick() gives exactly one action, this one.
static bool one(Core& c, Clock now, const Gang& g, Act a) {
    Out o[4]; return c.tick(now, o, 4) == 1 && same(o[0].gang, g) && o[0].act == a;
}
static bool none(Core& c, Clock now) { Out o[4]; return c.tick(now, o, 4) == 0; }
static bool pending(const Core& c, const Gang& g, Act a) { uint32_t w; return c.when(g, a, &w); }
static uint32_t wall_of(const Core& c, const Gang& g, Act a) { uint32_t w = 1; return c.when(g, a, &w) ? w : 1; }
static bool lists(Core& c, const Gang& g) {
    Gang out[Core::kSlots]; size_t n = c.take_changed(out, Core::kSlots);
    for (size_t i = 0; i < n; ++i) if (same(out[i], g)) return true;
    return false;
}
static void drain(Core& c) { Gang out[Core::kSlots]; c.take_changed(out, Core::kSlots); c.take_dirty(); }
// Saves `c` and loads it into `after` (a reboot).
static void reboot(const Core& c, Core& after) {
    uint8_t buf[2048]; size_t n = c.save(buf, sizeof(buf)); after.load(buf, n);
}

// ---- parsing ----

static void parsing() {
    Kind k{}; char gk[ATTR_KEY_MAX] = {};
    CHECK(parse_write_key("on_for", &k, gk) && k == Kind::OnFor && !std::strcmp(gk, "state"), "parse on_for");
    CHECK(parse_write_key("off_in_l1", &k, gk) && k == Kind::OffIn && !std::strcmp(gk, "state_l1"), "parse off_in_l1");
    CHECK(parse_write_key("on_in_short_override", &k, gk) && k == Kind::OnIn && !std::strcmp(gk, "state_short_override"),
          "parse on_in_short_override");
    CHECK(!parse_write_key("on_at", &k, gk), "parse on_at: not a write key");
    CHECK(!parse_write_key("on_forx", &k, gk), "parse on_forx: not a write key");

    // A gang key the saved slot cannot hold (kTimerKeyMax, 28 with the NUL) takes no timer, whatever ATTR_KEY_MAX is.
    CHECK(parse_write_key(("off_in_" + std::string(21, 'x')).c_str(), &k, gk) && std::strlen(gk) == 27,
          "parse: a 27-character gang key");
    CHECK(!parse_write_key(("off_in_" + std::string(22, 'x')).c_str(), &k, gk), "parse: a 28-character gang key is refused");

    char rk[ATTR_KEY_MAX];
    read_key("off_at", "state_l2", rk); CHECK(!std::strcmp(rk, "off_at_l2"), "read_key off_at state_l2");
    read_key("on_at", "state", rk);     CHECK(!std::strcmp(rk, "on_at"), "read_key on_at state");

    uint32_t m = 99;
    auto i = [](int64_t v) { DevCmdValue d{}; d.kind = DEVCMD_INT; d.i = v; return d; };
    auto f = [](double v) { DevCmdValue d{}; d.kind = DEVCMD_FLOAT; d.f = v; return d; };
    auto s = [](const char* v) { DevCmdValue d{}; d.kind = DEVCMD_STR; d.s = v; return d; };
    DevCmdValue b{}; b.kind = DEVCMD_BOOL; b.b = true;
    CHECK(minutes_from(i(30), &m) && m == 30, "minutes INT 30");
    CHECK(minutes_from(f(30.0), &m) && m == 30, "minutes FLOAT 30.0");
    CHECK(minutes_from(s("30"), &m) && m == 30, "minutes STR 30");
    CHECK(minutes_from(s(" 30"), &m) && m == 30, "minutes STR ' 30'");
    CHECK(minutes_from(i(0), &m) && m == 0, "minutes INT 0");
    CHECK(minutes_from(i(1440), &m) && m == 1440, "minutes INT 1440");
    CHECK(!minutes_from(f(30.5), &m), "minutes FLOAT 30.5 refused");
    CHECK(!minutes_from(s("abc"), &m), "minutes STR abc refused");
    CHECK(!minutes_from(i(-1), &m), "minutes INT -1 refused");
    CHECK(!minutes_from(i(1441), &m), "minutes INT 1441 refused");
    CHECK(!minutes_from(b, &m), "minutes BOOL refused");

    char iso[21];
    fmt_iso_utc(W, iso); CHECK(!std::strcmp(iso, "2026-12-03T14:32:00Z"), "fmt_iso_utc");
}

// ---- behaviour ----

static void on_for_sets_off() {
    Core c;
    CHECK(c.set(G, Kind::OnFor, 30, at(100), false) == Err::Ok, "on_for_sets_off: Ok");
    CHECK(pending(c, G, Act::Off) && !pending(c, G, Act::On), "on_for_sets_off: an off is pending, no on");
    CHECK(none(c, at(100 + 1799)), "on_for_sets_off: nothing a second early");
    CHECK(one(c, at(100 + 1800), G, Act::Off), "on_for_sets_off: Off at +30 min");
    CHECK(lists(c, G) && c.take_dirty(), "on_for_sets_off: gang changed, dirty");
}

static void on_for_zero_cancels_both() {
    Core c;
    c.set(G, Kind::OnIn, 5, at(0), false); c.set(G, Kind::OffIn, 10, at(0), false);
    drain(c);
    CHECK(c.set(G, Kind::OnFor, 0, at(10), false) == Err::Ok, "on_for_zero_cancels_both: Ok");
    CHECK(!pending(c, G, Act::On) && !pending(c, G, Act::Off), "on_for_zero_cancels_both: none pending");
    CHECK(none(c, at(10000)), "on_for_zero_cancels_both: nothing fires");
    CHECK(lists(c, G) && c.take_dirty(), "on_for_zero_cancels_both: gang changed, dirty");
}

static void on_for_again_restarts() {
    Core c;
    c.set(G, Kind::OnIn, 5, at(0), false);
    c.set(G, Kind::OnFor, 30, at(100), false);
    CHECK(!pending(c, G, Act::On), "on_for_again_restarts: on_for clears the pending on");
    c.set(G, Kind::OnFor, 10, at(200), false);
    CHECK(none(c, at(799)), "on_for_again_restarts: nothing before the new end");
    CHECK(one(c, at(800), G, Act::Off), "on_for_again_restarts: Off at the new end");
    c.on_report(G, false, at(801));
    CHECK(none(c, at(1900)), "on_for_again_restarts: the old end is gone");
}

static void on_in_then_off_in() {
    Core c;
    CHECK(c.set(G, Kind::OnIn, 5, at(0, W), false) == Err::Ok && c.set(G, Kind::OffIn, 10, at(0, W), false) == Err::Ok,
          "on_in_then_off_in: both set");
    CHECK(wall_of(c, G, Act::On) == W + 300 && wall_of(c, G, Act::Off) == W + 600, "on_in_then_off_in: when");
    CHECK(none(c, at(299, W + 299)), "on_in_then_off_in: nothing before X");
    CHECK(one(c, at(300, W + 300), G, Act::On), "on_in_then_off_in: On at X");
    CHECK(!pending(c, G, Act::On), "on_in_then_off_in: the on is no longer pending");
    c.on_report(G, true, at(301, W + 301));
    CHECK(one(c, at(600, W + 600), G, Act::Off), "on_in_then_off_in: Off at Y");
}

static void order_rejected_and_unchanged() {
    Core c;
    c.set(G, Kind::OnIn, 20, at(0, W), false);
    drain(c);
    CHECK(c.set(G, Kind::OffIn, 10, at(0, W), false) == Err::Order, "order_rejected_and_unchanged: off before on");
    CHECK(c.set(G, Kind::OffIn, 20, at(0, W), false) == Err::Order, "order_rejected_and_unchanged: off at the on");
    CHECK(wall_of(c, G, Act::On) == W + 1200 && !pending(c, G, Act::Off), "order_rejected_and_unchanged: slots unchanged");
    CHECK(!lists(c, G) && !c.take_dirty(), "order_rejected_and_unchanged: nothing changed");
    c.set(G, Kind::OffIn, 30, at(0, W), false);
    CHECK(c.set(G, Kind::OffIn, 15, at(0, W), false) == Err::Order && wall_of(c, G, Act::Off) == W + 1800,
          "order_rejected_and_unchanged: a moved off keeps the old one");
}

static void order_rejected_on_after_off() {
    Core c;
    c.set(G, Kind::OffIn, 2, at(0, W), false);
    CHECK(c.set(G, Kind::OnIn, 5, at(0, W), false) == Err::Order, "order_rejected_on_after_off: on after off");
    CHECK(c.set(G, Kind::OnIn, 2, at(0, W), false) == Err::Order, "order_rejected_on_after_off: on at the off");
    CHECK(!pending(c, G, Act::On) && wall_of(c, G, Act::Off) == W + 120, "order_rejected_on_after_off: unchanged");
    CHECK(c.set(G, Kind::OnIn, 1, at(0, W), false) == Err::Ok, "order_rejected_on_after_off: on before off is fine");
}

static void full_rejects() {
    Core c;
    bool ok = true;
    for (uint32_t i = 0; i < Core::kSlots; ++i) ok &= c.set(gang(kDev + i, "state"), Kind::OffIn, 10, at(0), false) == Err::Ok;
    CHECK(ok, "full_rejects: 32 timers fit");
    CHECK(c.set(gang(kDev + 99, "state"), Kind::OffIn, 10, at(0), false) == Err::Full, "full_rejects: the 33rd is Full");
    CHECK(c.set(G, Kind::OnIn, 5, at(0), false) == Err::Full, "full_rejects: a second slot of a gang is Full");
    CHECK(c.set(G, Kind::OffIn, 20, at(0), false) == Err::Ok, "full_rejects: moving an existing timer still works");
    CHECK(c.set(G, Kind::OnFor, 20, at(0), false) == Err::Ok, "full_rejects: on_for reuses the gang's off");
}

static void range_rejected() {
    Core c;
    CHECK(c.set(G, Kind::OnIn, 1441, at(0), false) == Err::Range && !pending(c, G, Act::On), "range_rejected: 1441");
    CHECK(c.set(G, Kind::OnFor, 1441, at(0), false) == Err::Range, "range_rejected: on_for 1441");
    CHECK(c.set(G, Kind::OffIn, 1440, at(0), false) == Err::Ok, "range_rejected: 1440 is fine");
}

// ---- cancel rules ----

static void report_on_to_off_cancels_off() {
    Core c;
    c.set(G, Kind::OnFor, 30, at(0), false);
    c.on_report(G, true, at(20));
    drain(c);
    c.on_report(G, false, at(30));
    CHECK(!pending(c, G, Act::Off), "report_on_to_off_cancels_off: off cancelled");
    CHECK(lists(c, G) && c.take_dirty(), "report_on_to_off_cancels_off: gang changed, dirty");
    CHECK(none(c, at(1800)), "report_on_to_off_cancels_off: nothing fires");
}

static void repeated_off_report_does_not_cancel() {
    Core c;
    c.set(G, Kind::OffIn, 10, at(0), false);
    c.on_report(G, false, at(30));
    c.on_report(G, false, at(60));
    CHECK(pending(c, G, Act::Off), "repeated_off_report_does_not_cancel: off kept");
    CHECK(one(c, at(600), G, Act::Off), "repeated_off_report_does_not_cancel: harmless Off at Y");
}

static void off_report_within_grace_ignored() {
    Core c;
    c.set(G, Kind::OnFor, 30, at(100), false);
    c.on_report(G, false, at(105));
    CHECK(pending(c, G, Act::Off), "off_report_within_grace_ignored: stale OFF 5 s after the hub's ON");
    c.on_report(G, false, at(110));
    CHECK(!pending(c, G, Act::Off), "off_report_within_grace_ignored: an OFF after the grace cancels");
}

static void off_report_while_waiting_start_keeps_off() {
    Core c;
    c.set(G, Kind::OnIn, 5, at(0), true); c.set(G, Kind::OffIn, 10, at(0), true);
    c.on_report(G, false, at(30));
    CHECK(pending(c, G, Act::Off) && pending(c, G, Act::On), "off_report_while_waiting_start_keeps_off");
}

static void other_write_off_cancels_off() {
    Core c;
    c.set(G, Kind::OffIn, 10, at(0), false);
    drain(c);
    c.on_other_write(G, false, at(30));
    CHECK(!pending(c, G, Act::Off) && lists(c, G) && c.take_dirty(), "other_write_off_cancels_off");
    Core w;   // waiting to start: the off belongs to the coming run
    w.set(G, Kind::OnIn, 5, at(0), false); w.set(G, Kind::OffIn, 10, at(0), false);
    w.on_other_write(G, false, at(30));
    CHECK(pending(w, G, Act::Off), "other_write_off_cancels_off: not while waiting to start");
}

static void other_write_on_starts_grace() {
    Core c;
    c.set(G, Kind::OffIn, 30, at(0), false);
    c.on_other_write(G, true, at(100));
    c.on_report(G, false, at(103));
    CHECK(pending(c, G, Act::Off), "other_write_on_starts_grace: a stale OFF after another client's ON keeps the off");
}

// I2: on_for's ON goes out after set() returns, so another client's OFF in that gap may reach the radio first and
// leave the device on. Inside the grace that OFF keeps the off; a missed cancel only costs a redundant OFF.
static void other_write_off_in_grace_keeps_off() {
    Core c;
    c.set(G, Kind::OnFor, 30, at(100), false);
    c.on_other_write(G, false, at(100));
    CHECK(pending(c, G, Act::Off), "other_write_off_in_grace_keeps_off: the off stays");
    CHECK(one(c, at(1900), G, Act::Off), "other_write_off_in_grace_keeps_off: and fires");
    Core d;
    d.set(G, Kind::OnFor, 30, at(100), false);
    d.on_other_write(G, false, at(110));
    CHECK(!pending(d, G, Act::Off), "other_write_off_in_grace_keeps_off: past the grace it cancels");
}

static void manual_on_before_start_keeps_on() {
    Core c;
    c.set(G, Kind::OnIn, 5, at(0), false);
    c.on_report(G, true, at(30));
    c.on_other_write(G, true, at(40));
    CHECK(pending(c, G, Act::On), "manual_on_before_start_keeps_on: on kept");
    CHECK(one(c, at(300), G, Act::On), "manual_on_before_start_keeps_on: On sent again at X");
}

// ---- confirming ----

static void fire_off(Core& c) { c.set(G, Kind::OffIn, 1, at(0, W), false); one(c, at(60, W + 60), G, Act::Off); }
static bool empty(const Core& c) { uint8_t b[64]; return c.save(b, sizeof(b)) == 2; }

static void confirm_on_matching_report() {
    Core c; fire_off(c);
    c.on_report(G, false, at(61));
    CHECK(none(c, at(75)) && none(c, at(120)) && none(c, at(360)) && empty(c), "confirm_on_matching_report");
}

static void resend_schedule() {
    Core c; fire_off(c);
    c.take_dirty();
    CHECK(none(c, at(74)), "resend_schedule: nothing before +15");
    CHECK(one(c, at(75), G, Act::Off), "resend_schedule: +15");
    CHECK(none(c, at(119)), "resend_schedule: nothing before +60");
    CHECK(one(c, at(120), G, Act::Off), "resend_schedule: +60");
    CHECK(none(c, at(359)), "resend_schedule: nothing before +300");
    CHECK(!empty(c), "resend_schedule: the slot stays until the last repeat");
    CHECK(one(c, at(360), G, Act::Off), "resend_schedule: +300");
    CHECK(none(c, at(1000)) && empty(c) && c.take_dirty(), "resend_schedule: then nothing, slot freed");
}

static void last_resend_flagged() {   // M5.6: the glue logs that it gives up
    Core c; c.set(G, Kind::OffIn, 1, at(0, W), false);
    Out o[4];
    bool ok = true;
    const uint32_t ts[] = {60, 75, 120};   // the fire, +15, +60
    for (uint32_t t : ts) ok = ok && c.tick(at(t), o, 4) == 1 && !o[0].last;
    CHECK(ok && c.tick(at(360), o, 4) == 1 && o[0].last, "last_resend_flagged: only the +300 resend is the last");
}

static void opposite_report_keeps_resending() {   // R15: the ON may be stale, or the OFF frame lost
    Core c; fire_off(c);
    c.on_report(G, true, at(61));
    CHECK(one(c, at(75), G, Act::Off), "opposite_report_keeps_resending: +15 still comes");
}

static void manual_off_after_grace_ends_on_confirm() {   // R16: the hub never fights a user to keep it on
    Core c; c.set(G, Kind::OnIn, 1, at(0), false);
    CHECK(one(c, at(60), G, Act::On), "manual_off_after_grace_ends_on_confirm: On at 60");
    c.on_report(G, false, at(75));
    CHECK(none(c, at(75)) && none(c, at(120)) && none(c, at(360)) && empty(c),
          "manual_off_after_grace_ends_on_confirm: no ON resend after the OFF");
}

static void off_report_within_grace_keeps_on_confirm() {
    Core c; c.set(G, Kind::OnIn, 1, at(0), false);
    one(c, at(60), G, Act::On);
    c.on_report(G, false, at(65));
    CHECK(one(c, at(75), G, Act::On), "off_report_within_grace_keeps_on_confirm: +15 still comes");
}

static void confirm_ends_on_other_write() {
    Core c; fire_off(c);
    c.on_other_write(G, true, at(61));
    CHECK(none(c, at(75)) && none(c, at(360)) && empty(c), "confirm_ends_on_other_write");
}

static void send_failure_drops_slot() {
    Core c; fire_off(c);
    c.take_dirty();
    c.on_send_failed_permanent(G, Act::Off);
    CHECK(none(c, at(75)) && empty(c) && c.take_dirty(), "send_failure_drops_slot");
}

static void off_fire_ends_confirming_on() {
    Core c;
    c.set(G, Kind::OnIn, 1, at(0), false); c.set(G, Kind::OffIn, 2, at(0), false);
    CHECK(one(c, at(60), G, Act::On) && one(c, at(75), G, Act::On), "off_fire_ends_confirming_on: On fired, resent");
    CHECK(one(c, at(120), G, Act::Off), "off_fire_ends_confirming_on: the Off alone, no On resend with it");
    CHECK(one(c, at(135), G, Act::Off) && one(c, at(180), G, Act::Off) && none(c, at(360)),
          "off_fire_ends_confirming_on: no On after the Off");
}

static void on_fire_ends_confirming_off() {
    Core c; fire_off(c);
    CHECK(c.set(G, Kind::OnIn, 1, at(61), false) == Err::Ok, "on_fire_ends_confirming_off: on_in after the fired off");
    CHECK(one(c, at(121), G, Act::On), "on_fire_ends_confirming_off: the On alone, no Off resend with it");
    c.on_report(G, true, at(122));
    CHECK(none(c, at(400)), "on_fire_ends_confirming_off: no Off resend after the On");
}

static void on_due_with_its_off_dropped() {
    Core c;
    c.set(G, Kind::OnIn, 1, at(0), false); c.set(G, Kind::OffIn, 2, at(0), false);
    CHECK(one(c, at(120), G, Act::Off) && !pending(c, G, Act::On), "on_due_with_its_off_dropped: first tick at 120 -> Off only");
}

static void cancel_keeps_confirming_resends() {
    Core c; fire_off(c);
    CHECK(c.set(G, Kind::OnFor, 0, at(61), false) == Err::Ok, "cancel_keeps_confirming_resends: on_for 0");
    CHECK(one(c, at(75), G, Act::Off), "cancel_keeps_confirming_resends: the +15 resend still comes");
}

static void fired_on_opens_grace() {
    Core c;
    c.set(G, Kind::OnIn, 1, at(0), false); c.set(G, Kind::OffIn, 10, at(0), false);
    CHECK(one(c, at(60), G, Act::On), "fired_on_opens_grace: On at 60");
    c.on_report(G, false, at(62));
    CHECK(pending(c, G, Act::Off), "fired_on_opens_grace: a stale OFF 2 s after the fired ON keeps the off");
    c.on_report(G, false, at(71));
    CHECK(!pending(c, G, Act::Off), "fired_on_opens_grace: an OFF after the grace cancels it");
    CHECK(none(c, at(75)) && none(c, at(360)), "fired_on_opens_grace: and no ON resend turns it back on");
}

// ---- boot ----

static void restore_off_ahead_rearms() {
    Core c; c.set(G, Kind::OffIn, 10, at(1000, W), false);
    Core b; reboot(c, b);
    CHECK(none(b, at(1, W + 59)), "restore_off_ahead_rearms: nothing before restore");
    b.restore(at(5, W + 60));
    CHECK(wall_of(b, G, Act::Off) == W + 600 && lists(b, G), "restore_off_ahead_rearms: pending, republished");
    CHECK(none(b, at(5 + 539, W + 599)), "restore_off_ahead_rearms: nothing early");
    CHECK(one(b, at(5 + 540, W + 600), G, Act::Off), "restore_off_ahead_rearms: Off on time");
}

static void restore_off_passed_fires() {
    Core c; c.set(G, Kind::OffIn, 10, at(1000, W), false);
    Core b; reboot(c, b); b.restore(at(5, W + 700));
    CHECK(one(b, at(5, W + 700), G, Act::Off), "restore_off_passed_fires");
}

static void restore_on_passed_off_ahead_fires_on() {
    Core c; c.set(G, Kind::OnIn, 5, at(1000, W), false); c.set(G, Kind::OffIn, 10, at(1000, W), false);
    Core b; reboot(c, b); b.restore(at(5, W + 400));
    CHECK(one(b, at(5, W + 400), G, Act::On), "restore_on_passed_off_ahead_fires_on: late On");
    b.on_report(G, true, at(6, W + 401));
    CHECK(one(b, at(5 + 200, W + 600), G, Act::Off), "restore_on_passed_off_ahead_fires_on: Off on time");
}

static void restore_on_passed_no_off_dropped() {
    Core c; c.set(G, Kind::OnIn, 5, at(1000, W), false);
    Core b; reboot(c, b); b.restore(at(5, W + 400));
    CHECK(!pending(b, G, Act::On) && none(b, at(5, W + 400)) && lists(b, G) && b.take_dirty(),
          "restore_on_passed_no_off_dropped");
    Core c2; c2.set(G, Kind::OnIn, 5, at(1000, W), false); c2.set(G, Kind::OffIn, 10, at(1000, W), false);
    Core b2; reboot(c2, b2); b2.restore(at(5, W + 700));
    CHECK(one(b2, at(5, W + 700), G, Act::Off), "restore_on_passed_no_off_dropped: the off passed too -> Off only");
}

static void restore_on_ahead_rearms() {
    Core c; c.set(G, Kind::OnIn, 5, at(1000, W), false);
    Core b; reboot(c, b); b.restore(at(5, W + 60));
    CHECK(none(b, at(5 + 239, W + 299)), "restore_on_ahead_rearms: nothing early");
    CHECK(one(b, at(5 + 240, W + 300), G, Act::On), "restore_on_ahead_rearms: On on time");
}

static void restore_clock_unknown_drops_on_fires_off() {
    Core c; c.set(G, Kind::OnIn, 5, at(1000, W), false); c.set(G, Kind::OffIn, 10, at(1000, W), false);
    Core b; reboot(c, b); b.restore(at(5, 0));
    CHECK(!pending(b, G, Act::On) && one(b, at(5), G, Act::Off), "restore_clock_unknown_drops_on_fires_off: no SNTP");
    Core c2; c2.set(G, Kind::OnIn, 5, at(1000), false); c2.set(G, Kind::OffIn, 10, at(1000), false);
    Core b2; reboot(c2, b2); b2.restore(at(5, W));
    CHECK(!pending(b2, G, Act::On) && one(b2, at(5, W), G, Act::Off),
          "restore_clock_unknown_drops_on_fires_off: set before the clock was known");
}

static void restore_resends_confirming_slot() {
    Core c; fire_off(c);
    Core b; reboot(c, b); b.restore(at(5, W + 70));
    CHECK(one(b, at(5, W + 70), G, Act::Off), "restore_resends_confirming_slot: Off resent at once");
    Core c2; c2.set(G, Kind::OnIn, 1, at(0, W), false); one(c2, at(60, W + 60), G, Act::On);
    Core b2; reboot(c2, b2); b2.restore(at(5, W + 90));
    CHECK(one(b2, at(5, W + 90), G, Act::On), "restore_resends_confirming_slot: On resent inside its window");
    Core b3; reboot(c2, b3); b3.restore(at(5, W + 3600));
    CHECK(none(b3, at(5, W + 3600)), "restore_resends_confirming_slot: no late On after the window");
}

static void restore_confirming_on_kept_with_off_ahead() {
    Core c; c.set(G, Kind::OnIn, 1, at(0, W), false); c.set(G, Kind::OffIn, 60, at(0, W), false);
    one(c, at(60, W + 60), G, Act::On);
    Core b; reboot(c, b); b.restore(at(5, W + 1000));
    CHECK(one(b, at(5, W + 1000), G, Act::On), "restore_confirming_on_kept_with_off_ahead: outside its window, resent");
    b.on_report(G, true, at(6, W + 1001));
    CHECK(one(b, at(5 + 2600, W + 3600), G, Act::Off), "restore_confirming_on_kept_with_off_ahead: Off on time");
}

static void flash_slot_not_converted_before_restore() {
    Core c; c.set(G, Kind::OnIn, 5, at(1000), false); c.set(G, Kind::OffIn, 10, at(1001, W), false);
    Core b; reboot(c, b);
    none(b, at(3, W + 100));
    b.restore(at(3, W + 100));
    CHECK(!pending(b, G, Act::On) && wall_of(b, G, Act::Off) == W + 600,
          "flash_slot_not_converted_before_restore: an on set before the clock is dropped, its off kept");
}

static void restore_rejects_pre_2020_clock() {
    Core c; c.set(G, Kind::OnIn, 5, at(1000, W), false); c.set(G, Kind::OffIn, 10, at(1000, W), false);
    Core b; reboot(c, b); b.restore(at(5, 5));   // raw time() before SNTP
    CHECK(!pending(b, G, Act::On) && one(b, at(5, 5), G, Act::Off), "restore_rejects_pre_2020_clock: on dropped, Off at once");
    Core c2; c2.set(G, Kind::OffIn, 10, at(0, 1000), false);   // set and restored on 1970 time, 100 s apart
    Core b2; reboot(c2, b2); b2.restore(at(5, 1100));
    CHECK(one(b2, at(5, 1100), G, Act::Off), "restore_rejects_pre_2020_clock: a 1970 deadline is not re-armed");
}

static void restore_far_future_deadline_treated_unknown() {
    Core c; c.set(G, Kind::OnIn, 5, at(1000, W), false); c.set(G, Kind::OffIn, 10, at(1000, W), false);
    Core b; reboot(c, b); b.restore(at(5, W - 864000));   // the deadlines sit 10 days ahead
    CHECK(!pending(b, G, Act::On) && one(b, at(5, W - 864000), G, Act::Off),
          "restore_far_future_deadline_treated_unknown: on dropped, Off at once");
    Core c2; c2.set(G, Kind::OffIn, 1440, at(0, W), false);
    Core b2; reboot(c2, b2); b2.restore(at(5, W - 300));
    CHECK(pending(b2, G, Act::Off) && none(b2, at(5, W - 300)),
          "restore_far_future_deadline_treated_unknown: 1440 min + 300 s ahead is still re-armed");
    Core b3; reboot(c2, b3); b3.restore(at(5, W - 301));
    CHECK(one(b3, at(5, W - 301), G, Act::Off), "restore_far_future_deadline_treated_unknown: a second more fires at once");
}

static void restore_keeps_order_with_new_timer() {
    Core c; c.set(G, Kind::OffIn, 10, at(1000, W), false);
    Core b; reboot(c, b);
    CHECK(b.set(G, Kind::OnIn, 20, at(2), false) == Err::Ok, "restore_keeps_order_with_new_timer: set while waiting");
    b.restore(at(5, W + 60));
    CHECK(!pending(b, G, Act::On) && pending(b, G, Act::Off),
          "restore_keeps_order_with_new_timer: an on after the restored off is dropped");
    Core b2; reboot(c, b2);
    b2.set(G, Kind::OnIn, 2, at(2), false); b2.restore(at(5, W + 60));
    CHECK(pending(b2, G, Act::On) && one(b2, at(122), G, Act::On),
          "restore_keeps_order_with_new_timer: a new on before it stays on its own clock");
}

// ---- clock ----

static void clock_learned_converts() {
    Core c; c.set(G, Kind::OffIn, 10, at(100), false);
    drain(c);
    CHECK(pending(c, G, Act::Off) && wall_of(c, G, Act::Off) == 0, "clock_learned_converts: unknown at first");
    none(c, at(105));
    CHECK(!lists(c, G) && !c.take_dirty(), "clock_learned_converts: no change while the clock is unknown");
    none(c, at(110, W));
    CHECK(wall_of(c, G, Act::Off) == W + 590, "clock_learned_converts: wall deadline");
    CHECK(lists(c, G) && c.take_dirty(), "clock_learned_converts: republished, dirty");
}

// ---- storage and removal ----

static void save_load_roundtrip() {
    Core c; const Gang l2 = gang(kDev2, "state_l2");
    c.set(G, Kind::OnIn, 5, at(0, W), false); c.set(G, Kind::OffIn, 10, at(0, W), false);
    c.set(l2, Kind::OffIn, 30, at(0), false);
    uint8_t a[2048], b2[2048]; size_t na = c.save(a, sizeof(a));
    Core b;
    CHECK(b.load(a, na), "save_load_roundtrip: load");
    CHECK(wall_of(b, G, Act::On) == W + 300 && wall_of(b, G, Act::Off) == W + 600 && wall_of(b, l2, Act::Off) == 0,
          "save_load_roundtrip: when");
    size_t nb = b.save(b2, sizeof(b2));
    CHECK(na == nb && std::memcmp(a, b2, na) == 0, "save_load_roundtrip: same bytes");
    CHECK(c.save(a, 10) == 0, "save_load_roundtrip: too small a buffer saves nothing");
}

static void load_rejects_bad_blob() {
    Core c; c.set(G, Kind::OffIn, 10, at(0, W), false);
    uint8_t a[2048]; size_t n = c.save(a, sizeof(a));
    Core b; b.load(a, n);
    a[0] = 2;
    CHECK(!b.load(a, n) && !pending(b, G, Act::Off), "load_rejects_bad_blob: wrong version, empty");
    a[0] = 1; b.load(a, n);
    CHECK(!b.load(a, n - 1) && !pending(b, G, Act::Off), "load_rejects_bad_blob: short, empty");
    CHECK(!b.load(a, 1), "load_rejects_bad_blob: no header");
}

static void forget_drops_device() {
    Core c; const Gang o = gang(kDev2, "state");
    c.set(G, Kind::OffIn, 10, at(0), false); c.set(o, Kind::OffIn, 10, at(0), false);
    c.take_dirty();
    c.forget(kDev);
    CHECK(!pending(c, G, Act::Off) && pending(c, o, Act::Off) && c.take_dirty(), "forget_drops_device");
    // The hard remove drops the Ons and the confirming slots too.
    Core d; const Gang l1 = gang(kDev, "state_l1");
    d.set(l1, Kind::OnIn, 5, at(0), false); fire_off(d);
    d.forget(kDev);
    CHECK(empty(d) && none(d, at(75)) && none(d, at(400)), "forget_drops_device: pending On and confirming Off too");
}

// R19: a leave (also leave-with-rejoin) drops only the device's Ons; its Offs stay and fire.
static void leave_keeps_pending_off() {
    Core c; c.set(G, Kind::OffIn, 10, at(0), false);
    c.forget_ons(kDev);
    CHECK(pending(c, G, Act::Off) && one(c, at(600), G, Act::Off), "leave_keeps_pending_off");
}

static void leave_drops_pending_and_confirming_on() {
    Core c; const Gang l1 = gang(kDev, "state_l1"), l2 = gang(kDev, "state_l2"), o = gang(kDev2, "state");
    c.set(l1, Kind::OnIn, 5, at(0), false); c.set(l1, Kind::OffIn, 10, at(0), false);
    c.set(l2, Kind::OnIn, 1, at(0), false); c.set(o, Kind::OnIn, 5, at(0), false);
    CHECK(one(c, at(60), l2, Act::On), "leave_drops_pending_and_confirming_on: l2 On fired, confirming");
    drain(c);
    c.forget_ons(kDev);
    CHECK(!pending(c, l1, Act::On) && pending(c, l1, Act::Off) && pending(c, o, Act::On),
          "leave_drops_pending_and_confirming_on: l1 On gone, its Off and the other device's On stay");
    CHECK(c.take_dirty(), "leave_drops_pending_and_confirming_on: dirty");
    Gang ch[Core::kSlots]; size_t n = c.take_changed(ch, Core::kSlots);
    bool has_l1 = false;
    for (size_t i = 0; i < n; ++i) has_l1 |= same(ch[i], l1);
    CHECK(has_l1, "leave_drops_pending_and_confirming_on: l1 listed (on_at republished)");
    CHECK(none(c, at(75)) && none(c, at(120)), "leave_drops_pending_and_confirming_on: no l2 On resend");
    Out out[4]; size_t k = c.tick(at(300), out, 4);
    CHECK(k == 1 && same(out[0].gang, o) && out[0].act == Act::On, "leave_drops_pending_and_confirming_on: only the other device's On");
    c.on_report(o, true, at(301));
    CHECK(one(c, at(600), l1, Act::Off), "leave_drops_pending_and_confirming_on: l1 Off still fires");
}

static void leave_keeps_confirming_off() {
    Core c; fire_off(c);
    c.forget_ons(kDev);
    CHECK(one(c, at(75), G, Act::Off) && one(c, at(120), G, Act::Off), "leave_keeps_confirming_off: resends go on");
}

// ---- the anti-goal, fuzzed (N6) ----

// Seeded runs on two gangs: sets (0 included), reports, other-client writes, permanent send failures, reboots through
// save / load with a late restore and a lost clock, ticks before the restore too. After an off event (an Off fired
// from a pending off, or a pending off cancelled) no On may go out until a new on is set.
static void fuzz_no_on_outlives_its_off() {
    const Gang gs[2] = {gang(1, "state"), gang(2, "state")};
    int bad = -1;
    for (int run = 0; run < 2000 && bad < 0; ++run) {
        std::mt19937 rng(run * 7919u + 13);
        auto r = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
        Core c;
        long off_ev[2] = {-1, -1}, on_set[2] = {-1, -1}, seq = 0;
        uint32_t boot = 0, learn = r(100), restore_at = 0;
        bool waiting = false;
        const size_t max = size_t{1} << r(3);   // 1, 2 or 4 actions per tick
        for (uint32_t t = 0; t < 1500 && bad < 0; ++t) {
            if (r(400) == 0) {
                uint8_t buf[2048];
                const size_t n = c.save(buf, sizeof(buf));
                c = Core{};
                c.load(buf, n);
                boot = t; waiting = true; restore_at = t + r(25);
                if (r(3) == 0) learn = t + r(40);
                continue;
            }
            const Clock now{t - boot + (boot ? 0 : 1000), t >= learn ? W + t : 0};
            if (waiting && t >= restore_at) { c.restore(now); waiting = false; }
            uint32_t w;
            for (int i = 0; i < 2; ++i) {
                const uint32_t e = r(60);
                const bool had_off = c.when(gs[i], Act::Off, &w);
                if (e == 0) {
                    const Kind k = static_cast<Kind>(r(3));
                    const uint32_t m = r(8) == 0 ? 0 : 1 + r(6);
                    if (c.set(gs[i], k, m, now, r(2)) == Err::Ok && m && k != Kind::OffIn) on_set[i] = ++seq;
                } else if (e <= 4) c.on_report(gs[i], r(2), now);
                else if (e == 5) c.on_other_write(gs[i], r(2), now);
                else if (e == 6) c.on_send_failed_permanent(gs[i], r(2) ? Act::On : Act::Off);
                if (e >= 1 && e <= 5 && had_off && !c.when(gs[i], Act::Off, &w)) off_ev[i] = ++seq;
            }
            if (waiting && r(2)) continue;
            bool had_off[2] = {c.when(gs[0], Act::Off, &w), c.when(gs[1], Act::Off, &w)};
            Out o[4];
            const size_t n = c.tick(now, o, max);
            for (size_t j = 0; j < n; ++j) {
                const int i = o[j].gang.ieee == 1 ? 0 : 1;
                if (o[j].act == Act::Off) { if (had_off[i]) { off_ev[i] = ++seq; had_off[i] = false; } }
                else if (on_set[i] <= off_ev[i]) bad = run;
            }
        }
    }
    if (bad >= 0) std::printf("  run %d emitted an On after its Off\n", bad);
    CHECK(bad < 0, "fuzz_no_on_outlives_its_off: 2000 seeded runs");
}

// The timer store a hub saved before the z2m-parity widening (ATTR_KEY_MAX 28 -> 48) loads as it is, and a save
// writes the same bytes: [u8 version 1][u8 count][ieee u64, key[28], act, confirming, due_wall u32] = 2 + 42.
static void saved_layout_kept() {
    uint8_t old[2 + 42] = {1, 1};
    std::memcpy(old + 2, &kDev, 8);
    std::memcpy(old + 10, "state_l1", 9);                 // key[28], NUL-padded
    old[38] = 0;                                          // act: Off
    old[39] = 0;                                          // not confirming
    const uint32_t due = W + 600;
    std::memcpy(old + 40, &due, 4);
    Core c;
    CHECK(c.load(old, sizeof(old)), "saved_layout_kept: the old 44-byte store loads");
    CHECK(wall_of(c, gang(kDev, "state_l1"), Act::Off) == W + 600, "saved_layout_kept: its off, at its time");
    uint8_t buf[256];
    CHECK(c.save(buf, sizeof(buf)) == sizeof(old) && std::memcmp(buf, old, sizeof(old)) == 0,
          "saved_layout_kept: saving it writes the same bytes");
}

int main() {
    parsing();
    saved_layout_kept();
    on_for_sets_off();
    on_for_zero_cancels_both();
    on_for_again_restarts();
    on_in_then_off_in();
    order_rejected_and_unchanged();
    order_rejected_on_after_off();
    full_rejects();
    range_rejected();
    report_on_to_off_cancels_off();
    repeated_off_report_does_not_cancel();
    off_report_within_grace_ignored();
    off_report_while_waiting_start_keeps_off();
    other_write_off_cancels_off();
    other_write_on_starts_grace();
    other_write_off_in_grace_keeps_off();
    manual_on_before_start_keeps_on();
    confirm_on_matching_report();
    resend_schedule();
    last_resend_flagged();
    opposite_report_keeps_resending();
    manual_off_after_grace_ends_on_confirm();
    off_report_within_grace_keeps_on_confirm();
    confirm_ends_on_other_write();
    send_failure_drops_slot();
    off_fire_ends_confirming_on();
    on_fire_ends_confirming_off();
    on_due_with_its_off_dropped();
    cancel_keeps_confirming_resends();
    fired_on_opens_grace();
    restore_off_ahead_rearms();
    restore_off_passed_fires();
    restore_on_passed_off_ahead_fires_on();
    restore_on_passed_no_off_dropped();
    restore_on_ahead_rearms();
    restore_clock_unknown_drops_on_fires_off();
    restore_resends_confirming_slot();
    restore_confirming_on_kept_with_off_ahead();
    flash_slot_not_converted_before_restore();
    restore_rejects_pre_2020_clock();
    restore_far_future_deadline_treated_unknown();
    restore_keeps_order_with_new_timer();
    clock_learned_converts();
    save_load_roundtrip();
    load_rejects_bad_blob();
    forget_drops_device();
    leave_keeps_pending_off();
    leave_drops_pending_and_confirming_on();
    leave_keeps_confirming_off();
    fuzz_no_on_outlives_its_off();
    std::printf("%s (%d failed)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail ? 1 : 0;
}
