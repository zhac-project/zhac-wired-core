// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The same as embedded-zhc tests/fuzz/fuzz.h: keep the two in step.
//
// fuzz.h — the two things every fuzz target shares with the gcc replay driver.
#pragma once

#include <cstdio>
#include <cstdlib>

// A target calls this once an input got into the code under test (past its own
// framing checks). The replay driver defines it strongly and counts the calls,
// so a seed that never reaches the code cannot pass; libFuzzer keeps this no-op.
extern "C" __attribute__((weak)) void fuzz_reached() {}

// A property the code must keep for every input. Prints the message, then
// aborts, so libFuzzer and the replay driver both report it as a crash.
#define FUZZ_CHECK(cond, what)                                                \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::fprintf(stderr, "fuzz property failed: %s\n", what);         \
            std::abort();                                                     \
        }                                                                     \
    } while (0)
