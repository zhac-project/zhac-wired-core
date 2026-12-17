// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Link-button pairing (pair_core.h, R7): the request window, the button hold and the one-time pickup, with an
// injected clock and button. The token leaves the hub only to the peer and request id that were approved by a
// real hold of 3.0 to 10.0 s that started after the request and ended inside its window.
#include "pair_core.h"

#include <cstdio>
#include <cstring>

using namespace pair;

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

constexpr int64_t  T = 1000000;   // a clock that does not start at 0
constexpr uint32_t kPeer = 0x0A000007, kOther = 0x0A000008;
static const char* kId  = "0123456789abcdef0123456789abcdef";
static const char* kId2 = "fedcba9876543210fedcba9876543210";

// A request started at T and armed (the button was seen up at T + 100 ms).
static Req armed(uint32_t peer = kPeer) {
    Req r{};
    start(r, peer, kId, T);
    tick(r, false, T + 100);
    return r;
}
// Press at `at`, hold for `hold_ms`, sampled every 50 ms as the firmware does, release seen at at + hold_ms.
static bool press(Req& r, int64_t at, int64_t hold_ms) {
    bool pending = true;
    for (int64_t t = at; t < at + hold_ms; t += 50) pending = tick(r, true, t);
    return tick(r, false, at + hold_ms) && pending;
}

int main() {
    // ── one request at a time ──
    {
        Req r{};
        CHECK(r.st == St::NONE, "a fresh request slot is empty");
        CHECK(start(r, kPeer, kId, T) == Start::OK && r.st == St::PENDING, "start opens a request");
        CHECK(std::strcmp(r.id, kId) == 0 && r.peer == kPeer && r.t0 == T, "  holding its id, peer and start time");
        CHECK(start(r, kOther, kId2, T + 1) == Start::BUSY, "a second start while pending is busy");
        CHECK(start(r, kOther, kId2, T + kWindowMs - 1) == Start::BUSY, "  up to the last millisecond of the window");
        CHECK(std::strcmp(r.id, kId) == 0 && r.peer == kPeer, "  and it leaves the first request alone");
        CHECK(start(r, kOther, kId2, T + kWindowMs) == Start::OK && std::strcmp(r.id, kId2) == 0 && r.peer == kOther &&
              r.st == St::PENDING, "at the window's end a new start replaces the old one");
    }
    // start_then_busy_until_expiry: a ticked-out request frees the slot too
    {
        Req r{};
        start(r, kPeer, kId, T);
        CHECK(!tick(r, false, T + kWindowMs) && r.st == St::EXPIRED, "start_then_busy_until_expiry: expired, not pending");
        CHECK(start(r, kPeer, kId2, T + kWindowMs + 1) == Start::OK, "  and a new start works");
    }

    // ── the hold: 3.0 to 10.0 s, approved on release ──
    {
        struct { int64_t hold; bool ok; } edges[] = {{2900, false}, {3000, true}, {10000, true}, {10100, false}};
        for (const auto& e : edges) {
            Req r = armed();
            const bool pending = press(r, T + 1000, e.hold);
            char m[96];
            std::snprintf(m, sizeof(m), "hold_window_edges: released after %lld ms %s", (long long)e.hold,
                          e.ok ? "approves" : "does not approve");
            CHECK((r.st == St::APPROVED) == e.ok, m);
            if (!e.ok) CHECK(pending && r.st == St::PENDING, "  and the request is still pending");
            else CHECK(!pending && r.t_ok == T + 1000 + e.hold, "  and tick says it is no longer pending, noting the time");
        }
    }
    {   // not before the release
        Req r = armed();
        for (int64_t t = T + 1000; t < T + 6000; t += 50) tick(r, true, t);
        CHECK(r.st == St::PENDING, "holding is not enough: approval comes on release");
    }
    {
        Req r = armed();
        press(r, T + 1000, 500); press(r, T + 2000, 1000); press(r, T + 4000, 2900);
        CHECK(r.st == St::PENDING, "short_press_ignored: taps of 0.5, 1 and 2.9 s");
        press(r, T + 8000, 3000);
        CHECK(r.st == St::APPROVED, "  and a proper hold after them still works");
    }
    {   // a button already down at the request (stuck low, or the owner still holding it)
        Req r{};
        start(r, kPeer, kId, T);
        for (int64_t t = T; t < T + 20000; t += 50) tick(r, true, t);   // held 20 s through the request
        CHECK(r.st == St::PENDING, "button_down_at_start_is_ignored: still pending while held");
        tick(r, false, T + 20000);
        CHECK(r.st == St::PENDING, "  and not approved on its release");
        press(r, T + 21000, 4000);
        CHECK(r.st == St::APPROVED, "  a new proper press works");
    }
    {   // the same for a hold that began before the first sample of the request
        Req r{};
        start(r, kPeer, kId, T);
        tick(r, true, T + 50);   // first sample already low
        tick(r, true, T + 3100);
        tick(r, false, T + 3150);
        CHECK(r.st == St::PENDING, "a press first seen already down never counts, however long");
    }
    {   // over 10 s
        Req r = armed();
        bool pending = true;
        for (int64_t t = T + 1000; t < T + 12000; t += 50) pending = tick(r, true, t);
        CHECK(pending && r.st == St::PENDING, "over_10s_needs_release_then_new_press: held 11 s, no approval while down");
        tick(r, false, T + 12000);
        CHECK(r.st == St::PENDING, "  nor on its release");
        press(r, T + 13000, 3500);
        CHECK(r.st == St::APPROVED, "  a new press after the release approves");
    }

    // ── the window ──
    {
        Req r = armed();
        press(r, T + kWindowMs - 2000, 4000);   // down at 58 s, up at 62 s
        CHECK(r.st == St::EXPIRED, "press_ending_after_the_window_does_not_approve: expired at 60 s");
        CHECK(!tick(r, false, T + kWindowMs + 2000) && r.st == St::EXPIRED, "  and the late release changes nothing");
    }
    {
        Req r = armed();
        tick(r, true, T + kWindowMs - 3100);
        tick(r, false, T + kWindowMs - 100);   // 3.0 s hold, released 100 ms before the end
        CHECK(r.st == St::APPROVED, "a hold released just inside the window approves");
        Req q = armed();
        tick(q, true, T + kWindowMs - 3000);
        tick(q, false, T + kWindowMs);         // 3.0 s hold, release seen at the window's end
        CHECK(q.st == St::EXPIRED, "  one seen at the window's end does not");
    }
    {
        Req r = armed();
        CHECK(tick(r, false, T + kWindowMs - 50) && r.st == St::PENDING, "expires_at_60s_without_a_press: pending at 59.95 s");
        CHECK(!tick(r, false, T + kWindowMs) && r.st == St::EXPIRED, "  expired at 60.00 s");
    }

    // ── a press with no request waiting does nothing ──
    {
        Req r{};
        bool any = false;
        for (int64_t t = T; t < T + 5000; t += 50) any = tick(r, true, t) || any;
        tick(r, false, T + 5000);
        CHECK(!any && r.st == St::NONE, "tick_without_a_request: a press leaves an empty slot empty");
        Req e = armed();
        tick(e, false, T + kWindowMs);
        press(e, T + kWindowMs + 1000, 4000);
        CHECK(e.st == St::EXPIRED, "  an expired request is not revived by a press");
        Req a = armed();
        press(a, T + 1000, 4000);
        CHECK(poll(a, kId, kPeer, T + 6000) == Poll::APPROVED && a.st == St::NONE, "  (approve and take)");
        press(a, T + 7000, 4000);
        CHECK(a.st == St::NONE, "  a taken request is not revived by a press");
    }

    // ── pickup ──
    {
        Req r = armed();
        CHECK(poll(r, kId, kPeer, T + 500) == Poll::PENDING, "poll: pending before the press");
        press(r, T + 1000, 4000);
        CHECK(poll(r, kId, kPeer, T + 5100) == Poll::APPROVED, "poll_gives_token_once: approved");
        CHECK(poll(r, kId, kPeer, T + 5200) == Poll::UNKNOWN && r.st == St::NONE && r.id[0] == 0 && r.peer == 0,
              "  then unknown, and the slot is wiped");
    }
    {
        Req r = armed();
        CHECK(poll(r, kId, kPeer, T + kWindowMs) == Poll::EXPIRED && r.st == St::EXPIRED, "poll: a request past its window is expired");
        CHECK(poll(r, kId, kPeer, T + kWindowMs + 5) == Poll::EXPIRED, "  every time, and never a token");
    }
    {
        Req r = armed();
        press(r, T + 1000, 4000);
        CHECK(poll(r, kId, kOther, T + 5100) == Poll::UNKNOWN, "poll_other_peer_or_id_unknown: another peer");
        CHECK(poll(r, kId2, kPeer, T + 5100) == Poll::UNKNOWN, "  another id");
        CHECK(poll(r, "0123456789abcdef0123456789abcdee", kPeer, T + 5100) == Poll::UNKNOWN, "  an id off by the last character");
        CHECK(poll(r, "0123456789abcdef", kPeer, T + 5100) == Poll::UNKNOWN && poll(r, "", kPeer, T + 5100) == Poll::UNKNOWN &&
              poll(r, nullptr, kPeer, T + 5100) == Poll::UNKNOWN, "  a short, empty or missing id");
        CHECK(r.st == St::APPROVED, "  none of them takes the approval");
        CHECK(poll(r, kId, kPeer, T + 5100) == Poll::APPROVED, "  the right peer and id still can");
        Req e{};
        CHECK(poll(e, kId, kPeer, T) == Poll::UNKNOWN, "  an empty slot knows nobody");
        Req p = armed();
        CHECK(poll(p, kId, kOther, T + 500) == Poll::UNKNOWN && poll(p, kId2, kPeer, T + 500) == Poll::UNKNOWN,
              "  a pending request says nothing to a stranger either");
    }
    {
        Req r = armed();
        press(r, T + 1000, 4000);
        const int64_t ok = r.t_ok;
        CHECK(poll(r, kId, kPeer, ok + kTakeMs - 1) == Poll::APPROVED, "untaken_approval_expires_after_kTakeMs: collected just in time");
        Req q = armed();
        press(q, T + 1000, 4000);
        CHECK(poll(q, kId, kPeer, q.t_ok + kTakeMs) == Poll::EXPIRED, "  one millisecond later it is expired");
        CHECK(poll(q, kId, kPeer, q.t_ok + kTakeMs + 1) == Poll::EXPIRED, "  and stays so, without a token");
    }
    {
        Req r = armed();
        press(r, T + 1000, 4000);
        CHECK(start(r, kOther, kId2, T + 6000) == Start::BUSY && std::strcmp(r.id, kId) == 0,
              "approved_blocks_new_start_until_taken: busy while an approval waits");
        CHECK(poll(r, kId, kPeer, T + 6100) == Poll::APPROVED, "  taken");
        CHECK(start(r, kOther, kId2, T + 6200) == Start::OK, "  then a new start is welcome");
        Req q = armed();
        press(q, T + 1000, 4000);
        CHECK(start(q, kOther, kId2, q.t_ok + kTakeMs) == Start::OK, "  an approval nobody took frees the slot after kTakeMs");
    }

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\npair_core OK\n", g_fail);
    return g_fail;
}
