// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_iv_requeue -- the interview a frame queues for a device the hub never identified.
//
// A record with interview NONE was never interviewed: an imported device (R2) whose file had no endpoints or no
// identity for it. A joined device does not announce again, so its frames are the only sign it is there and awake: a
// frame from it queues an interview (zb_interview_note_traffic). At most once per device per kWindowUs: a device waiting
// in the queue keeps sending, and must not fill the queue with copies. A queue send that failed records nothing, so a
// later frame tries again. Not thread-safe: the caller keeps it on one task.
#pragma once

#include <cstdint>

class IvRequeue {
public:
    // Twice the join queue (16 requests): a device still waiting in it is among the last 16 queued, so its stamp is
    // never the one a newer device takes.
    static constexpr int     kSlots    = 32;
    static constexpr int64_t kWindowUs = 10 * 60 * 1000000LL;

    // A frame from `ieee`, whose record has interview state `iv` (InterviewState: NONE = 0), at `now_us`: queue an
    // interview? Only for NONE, and not when one was queued for it in the last kWindowUs.
    bool due(uint64_t ieee, uint8_t iv, int64_t now_us) const {
        if (ieee == 0 || iv != 0) return false;
        for (const Slot& s : slot_)
            if (s.ieee == ieee) return now_us - s.us >= kWindowUs;
        return true;
    }

    // Its interview was queued at `now_us`: into its own slot, else the one with the oldest stamp (an empty one first).
    void queued(uint64_t ieee, int64_t now_us) {
        Slot* t = &slot_[0];
        for (Slot& s : slot_) {
            if (s.ieee == ieee) { t = &s; break; }
            if (s.us < t->us) t = &s;
        }
        *t = {ieee, now_us};
    }

private:
    struct Slot { uint64_t ieee; int64_t us; };
    Slot slot_[kSlots] = {};
};
