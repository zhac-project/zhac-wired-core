// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A frame from a device the hub never identified (interview NONE: an imported record, R2) queues its interview, at
// most once per device per 10 minutes, in bounded memory (esp_zb_iv_requeue.h).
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

    IvRequeue q;
    expect("a never-interviewed device's frame: queue its interview", q.due(a, 0, t));
    bool others = true;
    for (uint8_t iv = 1; iv <= 4; iv++) others = others && !q.due(a, iv, t);
    expect("any other interview state (topology, pending, ready, failed): no", others);
    expect("no address: no", !q.due(0, 0, t));
    expect("a queue send that failed records nothing: the next frame tries again", q.due(a, 0, t + 1));

    q.queued(a, t);
    expect("queued: not again at its next frame", !q.due(a, 0, t + 1));
    expect("  nor just before 10 minutes", !q.due(a, 0, t + 10 * kMin - 1));
    expect("  again from 10 minutes on", q.due(a, 0, t + 10 * kMin));
    expect("another device is not held back by it", q.due(b, 0, t + 1));
    q.queued(a, t + 10 * kMin);
    expect("queued again: its 10 minutes count from then (one slot per device)", !q.due(a, 0, t + 15 * kMin) && q.due(a, 0, t + 20 * kMin));

    // Bounded: kSlots stamps. A newer device takes the oldest stamp's slot.
    IvRequeue r;
    const int n = IvRequeue::kSlots + 16;
    for (int i = 0; i < n; i++) r.queued(0x1000 + i, t + i);
    bool newest = true, oldest = true;
    for (int i = n - IvRequeue::kSlots; i < n; i++) newest = newest && !r.due(0x1000 + i, 0, t + n);
    for (int i = 0; i < n - IvRequeue::kSlots; i++) oldest = oldest && r.due(0x1000 + i, 0, t + n);
    expect("the last kSlots queued keep their 10 minutes", newest);
    expect("  the older ones lost theirs: due again", oldest);

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\ninterview requeue OK\n", g_fail);
    return g_fail;
}
