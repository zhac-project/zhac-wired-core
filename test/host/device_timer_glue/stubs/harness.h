// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// What the stubs and harness.cpp share: the fake monotonic clock and the timer mutex's depth.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
extern int      g_lock_depth;   // the timer mutex: >0 while held
extern uint64_t g_now_us;
#define OUTSIDE_LOCK(what) do { if (g_lock_depth) { std::fprintf(stderr, "FAIL: %s called under the timer mutex\n", what); std::abort(); } } while (0)
