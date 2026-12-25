// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A frame from a device the hub never identified (interview NONE: an imported record, R2; IDENTITY_PENDING: it slept
// through its interview) queues its interview, at most once per device per 10 minutes, in bounded memory, and only while the join queue keeps more than 4 slots free for
// announces, adoptions and Re-interview (esp_zb_iv_requeue.h).
#include "../../esp_zb_iv_requeue.h"

#include <cstdio>

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

int main() {
    constexpr int64_t kMin = 60 * 1000000LL;
    const int64_t t = 1000 * 1000000LL;   // some time after boot
    const uint64_t a = 0x00158d0000000001ull, b = 0x00158d0000000002ull;

    const int kFree = 16;   // an empty join queue
    IvRequeue q;
    expect("a never-interviewed device's frame: queue its interview", q.due(a, 0, t, kFree));
    expect("a device that slept through its interview (identity pending): its frame queues one too", q.due(a, 2, t, kFree));
    expect("any other interview state (topology, ready, failed, not in the pool): no",
           !q.due(a, 1, t, kFree) && !q.due(a, 3, t, kFree) && !q.due(a, 4, t, kFree) && !q.due(a, 0xFF, t, kFree));
    expect("no address: no", !q.due(0, 0, t, kFree));
    expect("a queue send that failed records nothing: the next frame tries again", q.due(a, 0, t + 1, kFree));

    q.queued(a, t);
    expect("queued: not again at its next frame", !q.due(a, 0, t + 1, kFree));
    expect("  nor after that attempt failed (identity pending now)", !q.due(a, 2, t + kMin, kFree));
    expect("  nor just before 10 minutes", !q.due(a, 0, t + 10 * kMin - 1, kFree));
    expect("  again from 10 minutes on", q.due(a, 0, t + 10 * kMin, kFree));
    expect("another device is not held back by it", q.due(b, 0, t + 1, kFree));
    q.queued(a, t + 10 * kMin);
    expect("queued again: its 10 minutes count from then (one slot per device)", !q.due(a, 0, t + 15 * kMin, kFree) && q.due(a, 0, t + 20 * kMin, kFree));

    // Headroom: a frame-queued request needs MORE than 4 free join-queue slots. Below that nothing is recorded, so a
    // later frame (queue drained) queues it at once, not after the 10 minutes.
    IvRequeue h;
    expect("5 free slots: queue", h.due(a, 0, t, 5));
    expect("4 free slots: no queue (the last 4 belong to announces, adoption, Re-interview)", !h.due(a, 0, t, 4));
    expect("  nor with none free", !h.due(a, 0, t, 0));
    expect("  and it recorded nothing: with 6 free a moment later it queues", h.due(a, 0, t + 1, 6));
    h.queued(a, t + 1);
    expect("  queued then: held for 10 minutes whatever the free count", !h.due(a, 0, t + 2, 16));

    // How long the task tries: a device that slept through its ten attempts gets one per frame, so one that never answers
    // cannot keep the task busy.
    expect("never interviewed: all attempts", IvRequeue::attempts_done(0, 10) == 0);
    expect("identity pending: the last one only", IvRequeue::attempts_done(2, 10) == 9);

    // Bounded: kSlots stamps. A newer device takes the oldest stamp's slot.
    IvRequeue r;
    const int n = IvRequeue::kSlots + 16;
    for (int i = 0; i < n; i++) r.queued(0x1000 + i, t + i);
    bool newest = true, oldest = true;
    for (int i = n - IvRequeue::kSlots; i < n; i++) newest = newest && !r.due(0x1000 + i, 0, t + n, kFree);
    for (int i = 0; i < n - IvRequeue::kSlots; i++) oldest = oldest && r.due(0x1000 + i, 0, t + n, kFree);
    expect("the last kSlots queued keep their 10 minutes", newest);
    expect("  the older ones lost theirs: due again", oldest);

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\ninterview requeue OK\n", g_fail);
    return g_fail;
}
