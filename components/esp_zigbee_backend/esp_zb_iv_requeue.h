// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_iv_requeue -- the interview a frame queues for a device the hub never identified.
//
// A record with interview NONE was never interviewed: an imported device (R2) whose file had no endpoints or no
// identity for it. One with IDENTITY_PENDING slept through its interview. A joined device does not announce again, so its
// frames are the only sign it is there and awake: a frame from it queues an interview (zb_interview_note_traffic), with
// all attempts for the first kind and one for the second. At most once per device per kWindowUs: a device waiting
// in the queue keeps sending, and must not fill the queue with copies. A queue send that failed records nothing, so a
// later frame tries again. Not thread-safe: the caller keeps it on one task.
//
// Headroom: after an import every sleepy device cycles through the queue (a failed attempt yields back to the end), so
// frame-queued requests alone could keep all 16 slots full and starve announces, adoption and Re-interview. A frame
// queues only while MORE than kHeadroom slots are free; below that it records nothing, and a later frame tries again.
#pragma once

#include <cstdint>

class IvRequeue {
public:
    // Twice the join queue (16 requests): a device still waiting in it is among the last 16 queued, so its stamp is
    // never the one a newer device takes.
    static constexpr int     kSlots    = 32;
    static constexpr int64_t kWindowUs = 10 * 60 * 1000000LL;
    // Join-queue slots a frame-queued request leaves to announces, adoption and Re-interview.
    static constexpr int     kHeadroom = 4;

    // The interview states (InterviewState) a frame asks for an interview in: never interviewed, no identity yet.
    static constexpr uint8_t kNone = 0, kIdentityPending = 2;
    static bool unidentified(uint8_t iv) { return iv == kNone || iv == kIdentityPending; }

    // The attempts such an interview starts with as spent: one that had them all gets one per frame, so a device that
    // never answers cannot keep the interview task busy.
    static uint8_t attempts_done(uint8_t iv, int max_attempts) {
        return iv == kIdentityPending ? static_cast<uint8_t>(max_attempts - 1) : 0;
    }

    // A frame from `ieee`, whose record has interview state `iv`, at `now_us`, with `free_slots` free in the join queue:
    // queue an interview? Only for an unidentified device, only with more than kHeadroom slots free, and not when one was
    // queued for it in the last kWindowUs.
    bool due(uint64_t ieee, uint8_t iv, int64_t now_us, int free_slots) const {
        if (ieee == 0 || !unidentified(iv) || free_slots <= kHeadroom) return false;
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
