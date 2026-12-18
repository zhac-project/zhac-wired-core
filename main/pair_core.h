// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Link-button pairing (R7), pure so it can be host-tested with an injected clock and button. A client asks
// to pair (start); the owner then holds the hub's button for 3 to 10 s inside a 60 s window (tick, fed
// with the button level every 50 ms); the client that asked collects the answer once (poll). Nothing here
// holds a token: auth.cpp hands it out only when poll says APPROVED.
//
//   - A press counts only if the button was seen released after the request ("armed"): a button already
//     down when the request arrives (stuck low, or someone's finger) approves nothing until released.
//   - Approval is on release, when the hold lasted [kHoldMinMs, kHoldMaxMs] and the release is seen
//     before the window ends. A longer hold approves nothing; it needs a release and a new press.
//   - One request at a time. An approval nobody collects within kTakeMs lapses.
//   - poll answers APPROVED once, then the slot is empty. The id is compared in constant time and the
//     peer must be the one that asked: anything else is UNKNOWN and takes nothing.
// Same-thread-only: auth.cpp holds a mutex around every call.
#pragma once

#include <cstdint>
#include <cstring>

namespace pair {

constexpr int64_t kWindowMs  = 60000;   // a request waits for the button this long
constexpr int64_t kHoldMinMs = 3000;
constexpr int64_t kHoldMaxMs = 10000;
constexpr int64_t kTakeMs    = 60000;   // an approval waits for its client this long

enum class St : uint8_t { NONE, PENDING, APPROVED, EXPIRED };

struct Req {
    St       st;
    char     id[33];    // 32 hex + NUL
    uint32_t peer;      // the address that asked (auth.cpp's lockout key)
    int64_t  t0, t_ok, down_at;
    bool     armed;     // the button was seen released since start
    bool     down;      // a counted press is in progress
};

enum class Start : uint8_t { OK, BUSY };

// BUSY while a request is pending inside its window, or an approval waits to be collected inside kTakeMs;
// otherwise this replaces whatever the slot held.
inline Start start(Req& r, uint32_t peer, const char id[33], int64_t now_ms) {
    if (r.st == St::PENDING && now_ms < r.t0 + kWindowMs) return Start::BUSY;
    if (r.st == St::APPROVED && now_ms < r.t_ok + kTakeMs) return Start::BUSY;
    r = Req{};
    r.st = St::PENDING;
    std::memcpy(r.id, id, 32);
    r.id[32] = 0;
    r.peer = peer;
    r.t0 = now_ms;
    return Start::OK;
}

// One sample of the button. True while the request is still pending (the caller keeps sampling).
inline bool tick(Req& r, bool pressed, int64_t now_ms) {
    if (r.st != St::PENDING) return false;
    if (now_ms >= r.t0 + kWindowMs) {
        r.st = St::EXPIRED;
        r.down = false;
        return false;
    }
    if (pressed) {
        if (r.armed && !r.down) {
            r.down = true;
            r.down_at = now_ms;
        }
        return true;
    }
    r.armed = true;
    if (r.down) {
        r.down = false;
        const int64_t held = now_ms - r.down_at;
        if (held >= kHoldMinMs && held <= kHoldMaxMs) {
            r.st = St::APPROVED;
            r.t_ok = now_ms;
            return false;
        }
    }
    return true;
}

enum class Poll : uint8_t { UNKNOWN, PENDING, APPROVED, EXPIRED };

// `id` is read up to 32 characters. APPROVED is given once; the slot is wiped with it.
inline Poll poll(Req& r, const char* id, uint32_t peer, int64_t now_ms) {
    if (r.st == St::NONE) return Poll::UNKNOWN;
    uint8_t diff = r.peer != peer;
    bool ended = id == nullptr;
    for (int i = 0; i < 32; i++) {   // no early exit: the time does not tell how much matched
        const char c = ended ? 0 : id[i];
        ended = ended || id[i] == 0;
        diff |= static_cast<uint8_t>(c) ^ static_cast<uint8_t>(r.id[i]);
    }
    if (diff) return Poll::UNKNOWN;
    if (r.st == St::PENDING && now_ms >= r.t0 + kWindowMs) {
        r.st = St::EXPIRED;
        r.down = false;
    }
    if (r.st == St::APPROVED && now_ms >= r.t_ok + kTakeMs) r.st = St::EXPIRED;
    switch (r.st) {
    case St::PENDING:  return Poll::PENDING;
    case St::EXPIRED:  return Poll::EXPIRED;
    case St::APPROVED: r = Req{}; return Poll::APPROVED;
    default:           return Poll::UNKNOWN;
    }
}

}  // namespace pair
