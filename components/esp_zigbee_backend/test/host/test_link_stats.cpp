// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The link statistics core (zb_link_stats.h, R8): the 24 hour window, the flag rules at their edges, the threshold
// validation and the bounded table. Pure C++, an injected clock (seconds), no ESP.

#include "../../include/zb_link_stats.h"

#include <cstdio>
#include <cstring>

using namespace zblink;

static int g_fail = 0;

static void expect(const char* what, bool ok) {
    if (!ok) { g_fail++; std::printf("FAIL %s\n", what); }
    else     { std::printf("ok   %s\n", what); }
}

static void expect_eq(const char* what, long got, long want) {
    if (got != want) { g_fail++; std::printf("FAIL %s: got %ld want %ld\n", what, got, want); }
    else             { std::printf("ok   %s == %ld\n", what, want); }
}

constexpr uint32_t H = 3600;
const Thresholds kDef{};

// A device in the hub's neighbour table: the only kind whose frames say anything about its own link.
static Entry direct_entry() {
    Entry e{};
    note_neighbor(e, 1);
    return e;
}

// Review Focus 1 -----------------------------------------------------------------------------------------------------

static void window_expires_after_24h() {
    Entry e{};
    const uint32_t t = 5 * H + 3599;   // the last second of an hour: the worst case for the bucket edge
    note_delivery(e, true, t);
    expect_eq("seen at once", sum24(e, t).ok, 1);
    expect_eq("seen 23 h 59 min later", sum24(e, t + 23 * H + 59 * 60).ok, 1);
    expect_eq("gone after 25 h", sum24(e, t + 25 * H).ok, 0);
    expect_eq("gone after 30 h", sum24(e, t + 30 * H).ok, 0);
}

static void bucket_reused_after_wrap() {
    Entry e{};
    const uint32_t t = 7 * H + 10;
    for (int i = 0; i < 3; ++i) note_delivery(e, true, t);
    note_delivery(e, false, t);
    note_route_change(e, t);
    note_rejoin(e, t);
    note_delivery(e, true, t + 24 * H);   // the same slot, a day later
    const Sum s = sum24(e, t + 24 * H);
    expect_eq("the new hour holds only the new count: ok", s.ok, 1);
    expect_eq("... fail", s.fail, 0);
    expect_eq("... route", s.route, 0);
    expect_eq("... rejoin", s.rejoin, 0);
}

static void sums_span_the_day() {
    Entry e{};
    for (uint32_t h = 0; h < 30; ++h) note_delivery(e, true, h * H + 5);
    // hours 6..29 are inside (the 24 h before hour 29, and the current one)
    const unsigned ok = sum24(e, 29 * H + 100).ok;
    expect("24 or 25 hourly buckets are summed", ok == 24 || ok == 25);
}

static void counters_saturate() {
    Entry e{};
    for (int i = 0; i < 70000; ++i) note_delivery(e, true, 100);
    expect_eq("70000 ok in one hour stop at 65535", sum24(e, 100).ok, 65535);
    for (int i = 0; i < 300; ++i) note_rejoin(e, 100);
    expect_eq("300 rejoins in one hour stop at 255", sum24(e, 100).rejoin, 255);
    for (int i = 0; i < 300; ++i) note_route_change(e, 100);
    expect_eq("300 route changes in one hour stop at 255", sum24(e, 100).route, 255);
    for (int i = 0; i < 70000; ++i) note_delivery(e, false, 100);
    expect_eq("70000 fail in one hour stop at 65535", sum24(e, 100).fail, 65535);
}

// Review Focus 2 -----------------------------------------------------------------------------------------------------

static void lqi_flag_boundary() {
    Entry a = direct_entry();
    note_rx(a, -80, 100);
    expect_eq("-80 dBm reads LQI 79", zhc_zb::lqi_from_rssi(a.rssi_avg), 79);
    expect("LQI 79 < 80 flags lqi", (flags(a, kDef, 100) & kLqi) != 0);
    Entry b = direct_entry();
    note_rx(b, -79, 100);
    expect_eq("-79 dBm reads LQI 83", zhc_zb::lqi_from_rssi(b.rssi_avg), 83);
    expect("LQI 83 does not flag", (flags(b, kDef, 100) & kLqi) == 0);
    // The edge itself: a threshold equal to the LQI does not flag (strictly below).
    Thresholds t;
    t.lqi = 79;
    expect("LQI equal to the limit does not flag", (flags(a, t, 100) & kLqi) == 0);
}

static void rssi_flag_boundary() {
    Entry a = direct_entry();
    note_rx(a, -85, 100);
    expect("-85 dBm is not below -85", (flags(a, kDef, 100) & kRssi) == 0);
    Entry b = direct_entry();
    note_rx(b, -86, 100);
    expect("-86 dBm is below -85", (flags(b, kDef, 100) & kRssi) != 0);
}

static void rssi_flag_uses_average() {
    Entry e = direct_entry();
    for (int i = 0; i < 5; ++i) note_rx(e, -70, 100 + i);
    note_rx(e, -95, 110);
    expect("one -95 after five -70 does not flag rssi", (flags(e, kDef, 110) & kRssi) == 0);
    expect("... nor lqi", (flags(e, kDef, 110) & kLqi) == 0);
    expect("... the last frame is still -95", e.rssi == -95);
    Entry w = direct_entry();
    for (int i = 0; i < 5; ++i) note_rx(w, -95, 100 + i);
    expect("five -95 flag rssi", (flags(w, kDef, 105) & kRssi) != 0);
    expect("... and lqi", (flags(w, kDef, 105) & kLqi) != 0);
}

static void average_follows_the_signal() {
    Entry e{};
    note_rx(e, -100, 10);
    for (int i = 0; i < 40; ++i) note_rx(e, -60, 20 + i);
    expect("the average gets to a steady -60 (no rounding stall)", e.rssi_avg == -60);
    for (int i = 0; i < 40; ++i) note_rx(e, -61, 100 + i);
    expect("... and to -61", e.rssi_avg == -61);
}

static void rx_of_zero_or_positive_ignored() {
    Entry e{};
    note_rx(e, 0, 5);
    note_rx(e, 127, 5);
    expect("no reading: nothing stored", !e.have_rx && e.rssi == 0 && e.rx_s == 0);
}

static void old_average_restarts() {
    Entry e{};
    note_rx(e, -100, 10);
    note_rx(e, -60, 10 + 26 * H);
    expect("a frame after a day restarts the average", e.rssi_avg == -60);
}

static void failures_need_ten_sends() {
    Entry a{};
    for (int i = 0; i < 3; ++i) note_delivery(a, false, 50);
    expect("3 of 3 failed: too few sends, no flag", (flags(a, kDef, 50) & kFailures) == 0);
    Entry b{};
    for (int i = 0; i < 8; ++i) note_delivery(b, true, 50);
    for (int i = 0; i < 2; ++i) note_delivery(b, false, 50);
    expect("2 failed of 10 flags at 20 %", (flags(b, kDef, 50) & kFailures) != 0);
    Entry c{};
    for (int i = 0; i < 9; ++i) note_delivery(c, true, 50);
    note_delivery(c, false, 50);
    expect("1 failed of 10 does not", (flags(c, kDef, 50) & kFailures) == 0);
    Entry d{};
    for (int i = 0; i < 9; ++i) note_delivery(d, false, 50);
    expect("9 sends are always too few", (flags(d, kDef, 50) & kFailures) == 0);
    note_delivery(d, false, 50);
    expect("10 of 10 failed flags", (flags(d, kDef, 50) & kFailures) != 0);
}

static void routes_and_rejoins_flag_at_the_limit() {
    Entry e{};
    for (int i = 0; i < 11; ++i) note_route_change(e, 60);
    expect("11 route changes: below 12", (flags(e, kDef, 60) & kRoutes) == 0);
    note_route_change(e, 60);
    expect("12 route changes flag", (flags(e, kDef, 60) & kRoutes) != 0);
    Entry r{};
    note_rejoin(r, 60);
    note_rejoin(r, 60);
    expect("2 rejoins: below 3", (flags(r, kDef, 60) & kRejoins) == 0);
    note_rejoin(r, 60);
    expect("3 rejoins flag", (flags(r, kDef, 60) & kRejoins) != 0);
}

static void stale_signal_not_flagged() {
    Entry e = direct_entry();
    note_rx(e, -100, 1000);
    expect("fresh -100 dBm flags", flags(e, kDef, 1000 + H) == (kLqi | kRssi));
    expect_eq("the same signal 25 h later flags nothing", flags(e, kDef, 1000 + 25 * H), 0);
}

// The exact edge: a signal exactly 24 h old still counts, one second older says nothing about the link now.
static void stale_boundary_is_exact() {
    Entry e = direct_entry();
    note_rx(e, -100, 1000);
    expect_eq("heard 24 h ago to the second: still flags", flags(e, kDef, 1000 + kStaleS), kLqi | kRssi);
    expect_eq("24 h and 1 s: no signal flag", flags(e, kDef, 1000 + kStaleS + 1), 0);
    Entry a = direct_entry();
    note_rx(a, -100, 10);
    note_rx(a, -60, 10 + kStaleS);
    expect("a reading exactly 24 h after the last still averages with it", a.rssi_avg == -90);
    Entry b = direct_entry();
    note_rx(b, -100, 10);
    note_rx(b, -60, 10 + kStaleS + 1);
    expect("one second later the average restarts", b.rssi_avg == -60);
}

// A frame's RSSI is the last radio hop's: for a device behind a relay it is the relay's link, which has its own flag.
static void signal_flags_only_for_direct_devices() {
    Entry routed{};
    for (int i = 0; i < 6; ++i) note_rx(routed, -95, 100 + i);
    expect_eq("a routed device averaging -95 dBm: no lqi or rssi flag", flags(routed, kDef, 110), 0);
    Entry direct = direct_entry();
    for (int i = 0; i < 6; ++i) note_rx(direct, -95, 100 + i);
    expect_eq("a direct one flags both", flags(direct, kDef, 110), kLqi | kRssi);
    // The same device once a record puts it behind a relay.
    const uint16_t relays[] = {0x1234};
    note_record(direct, 2, relays, 1);
    end_round(direct, 2, 100);
    expect_eq("... and none after it is seen behind a relay", flags(direct, kDef, 120), 0);
    // The other flags do not care how the device is reached.
    for (int i = 0; i < 3; ++i) note_rejoin(routed, 130);
    for (int i = 0; i < 20; ++i) note_delivery(routed, false, 130);
    expect_eq("rejoins and failures still flag a routed device", flags(routed, kDef, 130), kFailures | kRejoins);
}

static void no_frame_no_signal_flag() {
    Entry e{};
    note_delivery(e, true, 5);
    expect_eq("no frame heard yet: no signal flags", flags(e, kDef, 5), 0);
}

static void zero_turns_a_flag_off() {
    Entry e = direct_entry();
    note_rx(e, -100, 100);
    for (int i = 0; i < 20; ++i) note_delivery(e, false, 100);
    for (int i = 0; i < 20; ++i) note_route_change(e, 100);
    for (int i = 0; i < 20; ++i) note_rejoin(e, 100);
    expect_eq("all five flags with the defaults", flags(e, kDef, 100), kLqi | kRssi | kRoutes | kFailures | kRejoins);
    Thresholds off;
    off.lqi = 0; off.rssi = 0; off.route_changes = 0; off.fail_pct = 0; off.rejoins = 0;
    expect_eq("all five at 0: nothing flags", flags(e, off, 100), 0);
    Thresholds only_lqi = off;
    only_lqi.lqi = 80;
    expect_eq("each one on its own", flags(e, only_lqi, 100), kLqi);
}

static void flag_names() {
    expect("lqi", std::strcmp(flag_name(kLqi), "lqi") == 0);
    expect("rssi", std::strcmp(flag_name(kRssi), "rssi") == 0);
    expect("routes", std::strcmp(flag_name(kRoutes), "routes") == 0);
    expect("failures", std::strcmp(flag_name(kFailures), "failures") == 0);
    expect("rejoins", std::strcmp(flag_name(kRejoins), "rejoins") == 0);
    expect("no such bit", flag_name(32) == nullptr && flag_name(0) == nullptr);
}

// The signals the glue counts -----------------------------------------------------------------------------------------

// A path change is counted when the poll round ends (end_round), once per device per round.
static void route_changes_from_path_signatures() {
    Entry e{};
    uint8_t r = 0;
    note_route(e, 0x1234, 0x9999);
    end_round(e, ++r, 100);
    expect_eq("first sight is not a change", sum24(e, 100).route, 0);
    note_route(e, 0x1234, 0x9999);
    end_round(e, ++r, 130);
    expect_eq("the same next hop is not a change", sum24(e, 130).route, 0);
    note_route(e, 0x2345, 0x9999);
    expect_eq("a change is not counted before the round ends", sum24(e, 160).route, 0);
    end_round(e, ++r, 160);
    expect_eq("a different next hop is one change", sum24(e, 160).route, 1);
    note_route(e, 0x2345, 0x9999);
    end_round(e, ++r, 190);
    expect_eq("... counted once", sum24(e, 190).route, 1);
    note_route(e, 0x9999, 0x9999);   // straight to the device: signature 0, a value like another
    end_round(e, ++r, 220);
    expect_eq("a direct route is a change from a relayed one", sum24(e, 220).route, 2);
    note_route(e, 0x9999, 0x9999);
    end_round(e, ++r, 250);
    expect_eq("... and stays one", sum24(e, 250).route, 2);
    note_path(e, 5, 1);
    note_path(e, 5, 2);
    end_round(e, ++r, 280);
    expect_eq("an unknown kind is ignored", sum24(e, 280).route, 2);
    end_round(e, ++r, 310);
    expect_eq("a round that names no path is no change", sum24(e, 310).route, 2);
}

// The routing table and the route record both move when a route does: that is still one change for the round, and the
// record is the one that counts when the device has one.
static void one_route_change_per_device_per_round() {
    Entry e{};
    const uint16_t a[] = {0x1111, 0x2222}, b[] = {0x1111, 0x3333};
    note_route(e, 0x1111, 0x4444);
    note_record(e, 1, a, 2);
    end_round(e, 1, 100);
    expect_eq("round 1: first sight of both", sum24(e, 100).route, 0);
    note_route(e, 0x5555, 0x4444);
    note_record(e, 2, b, 2);
    end_round(e, 2, 130);
    expect_eq("round 2: the next hop and the record both changed: one change", sum24(e, 130).route, 1);
    note_route(e, 0x6666, 0x4444);
    note_record(e, 3, b, 2);
    end_round(e, 3, 160);
    expect_eq("round 3: only the next hop moved while a record says otherwise: the record decides, no change",
              sum24(e, 160).route, 1);
    note_route(e, 0x7777, 0x4444);
    end_round(e, 4, 190);
    expect_eq("round 4: no record this round, the next hop changed: one change", sum24(e, 190).route, 2);
    note_record(e, 5, a, 2);
    end_round(e, 5, 220);
    expect_eq("round 5: the record is back with other relays than the last one seen: one change", sum24(e, 220).route, 3);
    note_route(e, 0x7777, 0x4444);
    note_record(e, 6, a, 2);
    end_round(e, 6, 250);
    expect_eq("round 6: nothing moved", sum24(e, 250).route, 3);
}

// An entry no poll has ended a round on says nothing about how the hub reaches the device; one that has says "not direct"
// when no table names it.
static void polled_means_direct_is_a_fact() {
    Entry e{};
    expect("a new entry: not polled yet", !e.polled && !e.direct && !e.hop_known);
    end_round(e, 1, 100);
    expect("a round ended and no table named it: polled, not direct, hop unknown", e.polled && !e.direct && !e.hop_known);
    const uint16_t relays[] = {0x1234};
    note_record(e, 2, relays, 1);
    end_round(e, 2, 130);
    expect("behind a relay: polled, not direct, hop known", e.polled && !e.direct && e.hop_known && e.last_hop == 0x1234);
    note_neighbor(e, 3);
    end_round(e, 3, 160);
    expect("a neighbour: polled, direct", e.polled && e.direct && e.hop_known && e.last_hop == 0);
    end_round(e, 4, 190);
    expect("and unnamed again: still polled, no longer direct", e.polled && !e.direct && !e.hop_known);
}

static void path_signature() {
    const uint16_t a[] = {0x1111, 0x2222, 0x3333};
    const uint16_t b[] = {0x3333, 0x2222, 0x1111};
    const uint16_t c[] = {0x1111, 0x2222};
    expect("the same relays, the same signature", path_sig(a, 3) == path_sig(a, 3));
    expect("the order matters", path_sig(a, 3) != path_sig(b, 3));
    expect("a shorter path differs", path_sig(a, 3) != path_sig(c, 2));
    expect("no relay (direct to the concentrator) has a signature too", path_sig(a, 0) == path_sig(b, 0));
    expect("... not the one of a relay", path_sig(a, 0) != path_sig(a, 1));
}

static void rejoin_counts() {
    Entry e{};
    note_rejoin(e, 100);
    note_rejoin(e, 200);
    expect_eq("two rejoins", sum24(e, 300).rejoin, 2);
    expect_eq("... a day and a bit later none", sum24(e, 300 + 26 * H).rejoin, 0);
}


// How the hub reaches a device, round by round (the poll's bookkeeping) -------------------------------------------------

static void round_neighbour_then_record() {
    Entry e{};
    note_neighbor(e, 1);
    end_round(e, 1, 100);
    expect("round 1: a neighbour of the hub", e.direct && e.hop_known && e.last_hop == 0);
    const uint16_t relays[] = {0x1111, 0x1234};
    note_record(e, 2, relays, 2);   // round 2: only a route record names it now
    end_round(e, 2, 100);
    expect("round 2: no longer direct (a record says it sits behind a relay)", !e.direct);
    expect("... its last hop is the record's last relay", e.hop_known && e.last_hop == 0x1234);
    end_round(e, 2, 100);
    expect("... and the end of the round keeps what this round saw", !e.direct && e.hop_known && e.last_hop == 0x1234);
}

static void round_neighbour_then_nothing() {
    Entry e{};
    note_neighbor(e, 1);
    end_round(e, 1, 100);
    end_round(e, 2, 100);   // round 2: no table names it
    expect("a device no table names is cleared: not direct, hop unknown", !e.direct && !e.hop_known && e.last_hop == 0);
    const uint16_t relays[] = {0x2222};
    note_record(e, 3, relays, 1);
    end_round(e, 3, 100);
    end_round(e, 4, 100);
    expect("a record's hop is cleared the same way", !e.direct && !e.hop_known && e.last_hop == 0);
}

static void round_record_then_neighbour() {
    Entry e{};
    const uint16_t relays[] = {0x1234};
    note_record(e, 1, relays, 1);
    end_round(e, 1, 100);
    expect("round 1: behind a relay", !e.direct && e.hop_known && e.last_hop == 0x1234);
    note_neighbor(e, 2);
    end_round(e, 2, 100);
    expect("round 2: it came into the hub's neighbour table", e.direct && e.hop_known && e.last_hop == 0);
}

static void round_neighbour_wins_inside_a_round() {
    const uint16_t relays[] = {0x1234};
    Entry a{};
    note_neighbor(a, 5);
    note_record(a, 5, relays, 1);   // the record comes second
    end_round(a, 5, 100);
    expect("neighbour then record in one round: direct stays", a.direct && a.hop_known && a.last_hop == 0);
    Entry b{};
    note_record(b, 5, relays, 1);   // the record comes first
    note_neighbor(b, 5);
    end_round(b, 5, 100);
    expect("record then neighbour in one round: direct", b.direct && b.hop_known && b.last_hop == 0);
}

static void round_counter_wraps() {
    Table<2> t{};
    Entry* e = t.get(0xA1, 1);
    Entry* idle = t.get(0xB2, 1);
    expect("a new entry is not taken as seen in any round", idle->hop_seq == 0);
    t.round = 253;
    const uint8_t r254 = t.begin_round();
    const uint8_t r255 = t.begin_round();
    expect("rounds count up", r254 == 254 && r255 == 255);
    note_neighbor(*e, r255);
    for (Entry& x : t.e) end_round(x, r255, 100);
    expect("seen in round 255", e->direct);
    const uint8_t r1 = t.begin_round();
    expect("after 255 the counter skips 0 (a fresh entry's mark) and goes on at 1", r1 == 1);
    for (Entry& x : t.e) end_round(x, r1, 100);
    expect("absent in the first round after the wrap: cleared", !e->direct && !e->hop_known);
    note_neighbor(*e, r1);
    const uint8_t r2 = t.begin_round();
    expect("... and 2 follows 1", r2 == 2);
    for (Entry& x : t.e) end_round(x, r2, 100);
    expect("one round later it is cleared again", !e->direct);
}

static void record_without_relays() {
    Entry e{};
    note_record(e, 1, nullptr, 0);
    end_round(e, 1, 100);
    expect("a record with no relay: straight to the hub, hop 0, not a neighbour", !e.direct && e.hop_known && e.last_hop == 0);
    const uint16_t many[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    note_record(e, 2, many, 16);
    expect("more relays than the stack holds: the first 12 count", e.last_hop == 12);
}

static void record_and_route_count_changes() {
    Entry e{};
    const uint16_t a[] = {0x1111, 0x2222}, b[] = {0x1111, 0x3333};
    note_record(e, 1, a, 2);
    end_round(e, 1, 100);
    note_record(e, 2, a, 2);
    end_round(e, 2, 130);
    expect_eq("the same relays again: no change", sum24(e, 130).route, 0);
    note_record(e, 3, b, 2);
    end_round(e, 3, 160);
    expect_eq("other relays: one change", sum24(e, 160).route, 1);
    Entry f{};
    note_route(f, 0x1111, 0x4444);
    end_round(f, 1, 170);
    note_route(f, 0x1111, 0x4444);
    end_round(f, 2, 200);
    expect_eq("a route's first next hop and the same again: no change", sum24(f, 200).route, 0);
    note_route(f, 0x5555, 0x4444);
    end_round(f, 3, 230);
    expect_eq("another next hop: a change", sum24(f, 230).route, 1);
    Entry d{};
    note_route(d, 0x4444, 0x4444);   // a route straight to the device
    end_round(d, 1, 100);
    note_route(d, 0x7777, 0x7777);   // the device rejoined under a new short address
    end_round(d, 2, 130);
    expect_eq("a straight route is the same route whatever the device's address", sum24(d, 130).route, 0);
    note_route(d, 0x1111, 0x7777);
    end_round(d, 3, 160);
    expect_eq("... and a relay in between is a change", sum24(d, 160).route, 1);
}

static void join_grace_ignores_announces() {
    Entry e{};
    note_joined(e, 1000);
    note_rejoin(e, 1000);
    note_rejoin(e, 1010);
    note_rejoin(e, 1059);
    expect_eq("announces while the interview made the entry (first 60 s) are no rejoins", sum24(e, 1059).rejoin, 0);
    note_rejoin(e, 1060);
    expect_eq("the first one after 60 s is", sum24(e, 1060).rejoin, 1);
    Entry known{};
    note_rejoin(known, 5);
    expect_eq("a device that was not just paired counts from the start", sum24(known, 5).rejoin, 1);
    // A re-pair (after a Leave, or a delete): the old membership's counters are not the new device's.
    Entry old{};
    for (int i = 0; i < 3; ++i) note_rejoin(old, 100);
    for (int i = 0; i < 12; ++i) note_delivery(old, false, 100);
    for (int i = 0; i < 12; ++i) note_route_change(old, 100);
    expect_eq("before the re-pair: rejoins, failures and routes flag", flags(old, kDef, 200), kRoutes | kFailures | kRejoins);
    note_joined(old, 300);
    const Sum z = sum24(old, 300);
    expect("a re-pair clears the 24 h counters", z.ok == 0 && z.fail == 0 && z.route == 0 && z.rejoin == 0);
    expect_eq("... and the flags", flags(old, kDef, 300), 0);
    note_rejoin(old, 310);
    expect_eq("... and its own announces are still the pairing", sum24(old, 310).rejoin, 0);
    static_assert(sizeof(Entry) == 224, "the 200-device table stays ~45 KB");
}

// Review Focus 3 -----------------------------------------------------------------------------------------------------

static void table_evicts_quietest_when_full() {
    Table<3> t{};
    Entry* a = t.get(0xA1, 100);
    Entry* b = t.get(0xB2, 200);
    Entry* c = t.get(0xC3, 300);
    expect("three distinct entries", a && b && c && a != b && b != c && a != c);
    expect("get finds the same entry", t.get(0xB2, 400) == b);
    note_rx(*a, -70, 500);   // A heard last; B is the quietest
    note_delivery(*b, true, 500);
    Entry* d = t.get(0xD4, 600);
    expect("a fourth device gets a slot", d != nullptr);
    expect("the quietest (B) was evicted", t.find(0xB2) == nullptr);
    expect("the others stay", t.find(0xA1) == a && t.find(0xC3) == c && t.find(0xD4) == d);
    expect("the new slot is clean", d->ieee == 0xD4 && !d->have_rx && sum24(*d, 600).ok == 0);
    note_rx(*d, -70, 700);
    t.get(0xE5, 800);
    expect("the next quietest (C) goes then", t.find(0xC3) == nullptr && t.find(0xA1) == a);
}

static void ieee_zero_ignored() {
    Table<3> t{};
    expect("get(0) gives nothing", t.get(0, 10) == nullptr);
    expect("find(0) gives nothing", t.find(0) == nullptr);
    expect("nothing was stored", t.n == 0);
    t.get(0x77, 10);
    expect("find of an unknown ieee gives nothing", t.find(0x78) == nullptr);
}

// Review Focus 4 -----------------------------------------------------------------------------------------------------

static void set_field_ranges() {
    Thresholds t;
    expect("rssi 0 (off) is fine", set_field(t, "rssi", 0) && t.rssi == 0);
    expect("rssi -111 is out", !set_field(t, "rssi", -111) && t.rssi == 0);
    expect("rssi -110 is in", set_field(t, "rssi", -110) && t.rssi == -110);
    expect("rssi -30 is in", set_field(t, "rssi", -30) && t.rssi == -30);
    expect("rssi -29 is out", !set_field(t, "rssi", -29) && t.rssi == -30);
    expect("rssi 1 is out", !set_field(t, "rssi", 1) && t.rssi == -30);
    expect("lqi 255 is in", set_field(t, "lqi", 255) && t.lqi == 255);
    expect("lqi 256 is out", !set_field(t, "lqi", 256) && t.lqi == 255);
    expect("lqi -1 is out", !set_field(t, "lqi", -1) && t.lqi == 255);
    expect("lqi 0 is in", set_field(t, "lqi", 0) && t.lqi == 0);
    expect("fail_pct 100 is in", set_field(t, "fail_pct", 100) && t.fail_pct == 100);
    expect("fail_pct 101 is out", !set_field(t, "fail_pct", 101) && t.fail_pct == 100);
    expect("route_changes 99 is in", set_field(t, "route_changes", 99) && t.route_changes == 99);
    expect("route_changes 100 is out", !set_field(t, "route_changes", 100) && t.route_changes == 99);
    expect("rejoins 99 is in", set_field(t, "rejoins", 99) && t.rejoins == 99);
    expect("rejoins 100 is out", !set_field(t, "rejoins", 100) && t.rejoins == 99);
    expect("a huge number does not wrap into range", !set_field(t, "lqi", 0x100000050L) && t.lqi == 0);
}

static void unknown_key_refused() {
    Thresholds t;
    const Thresholds before = t;
    expect("unknown key", !set_field(t, "lqi_min", 10));
    expect("empty key", !set_field(t, "", 10));
    expect("null key", !set_field(t, nullptr, 10));
    expect("a prefix is not the key", !set_field(t, "rssi_avg", -90));
    expect("nothing changed", t == before);
}

static void pack_roundtrip() {
    Thresholds t;
    t.lqi = 250; t.rssi = -110; t.route_changes = 99; t.fail_pct = 100; t.rejoins = 7;
    expect("a set of limits survives pack/unpack", unpack(pack(t)) == t);
    expect("the defaults too", unpack(pack(Thresholds{})) == Thresholds{});
    Thresholds z;
    z.lqi = 0; z.rssi = 0; z.route_changes = 0; z.fail_pct = 0; z.rejoins = 0;
    expect("all off too", unpack(pack(z)) == z);
    expect("the defaults are the spec's", kDef.lqi == 80 && kDef.rssi == -85 && kDef.route_changes == 12 &&
                                          kDef.fail_pct == 20 && kDef.rejoins == 3);
    static_assert(unpack(pack(Thresholds{})) == Thresholds{}, "usable at compile time (a static atomic's initialiser)");
}

int main() {
    window_expires_after_24h();
    bucket_reused_after_wrap();
    sums_span_the_day();
    counters_saturate();
    lqi_flag_boundary();
    rssi_flag_boundary();
    rssi_flag_uses_average();
    average_follows_the_signal();
    rx_of_zero_or_positive_ignored();
    old_average_restarts();
    failures_need_ten_sends();
    routes_and_rejoins_flag_at_the_limit();
    stale_signal_not_flagged();
    stale_boundary_is_exact();
    signal_flags_only_for_direct_devices();
    no_frame_no_signal_flag();
    zero_turns_a_flag_off();
    flag_names();
    route_changes_from_path_signatures();
    path_signature();
    rejoin_counts();
    round_neighbour_then_record();
    round_neighbour_then_nothing();
    round_record_then_neighbour();
    round_neighbour_wins_inside_a_round();
    round_counter_wraps();
    record_without_relays();
    one_route_change_per_device_per_round();
    polled_means_direct_is_a_fact();
    record_and_route_count_changes();
    join_grace_ignores_announces();
    table_evicts_quietest_when_full();
    ieee_zero_ignored();
    set_field_ranges();
    unknown_key_refused();
    pack_roundtrip();
    if (g_fail) { std::printf("\n%d FAILURE(S)\n", g_fail); return 1; }
    std::printf("\nlink stats OK\n");
    return 0;
}
