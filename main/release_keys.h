// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The release public keys the hub trusts for an OTA image (R3, signed releases). Public keys only: uncompressed
// P-256 points (0x04 | X | Y), at most two (the current key and the next one, so a rotation needs no flag day).
// An image installs when its detached <asset>.sig verifies against any key listed here (release_sig_core.h).
//
// Until the owner's keys exist the table holds only "test": the public half of a throwaway pair whose private half
// was deleted at once, so nothing can sign for it, and CONFIG_ZHAC_OTA_REQUIRE_SIGNATURE is off. The commit that adds
// the owner's keys (generated offline with the script of R3 task 3) replaces "test" with them and turns the
// Kconfig default on.
#pragma once

#include <cstddef>

#include "release_sig_core.h"

inline constexpr relsig::Key kReleaseKeys[] = {
    {"test",
     {
        0x04, 0x36, 0xa2, 0x82, 0x8b, 0xce, 0x9e, 0x7e, 0x64, 0x89, 0xa6, 0x38,
        0x06, 0x7a, 0x55, 0x8a, 0x86, 0xf1, 0x67, 0xac, 0xd6, 0x13, 0x64, 0xed,
        0x49, 0x23, 0x00, 0xe0, 0x16, 0x8e, 0x22, 0xbf, 0x17, 0x34, 0xd7, 0xe7,
        0xf4, 0x1e, 0x4c, 0xab, 0x88, 0x99, 0xf7, 0x1a, 0x97, 0x80, 0xba, 0xf3,
        0x57, 0xc6, 0x69, 0xc9, 0xd0, 0x0f, 0xc1, 0xef, 0xb5, 0x0f, 0x0b, 0xc1,
        0x30, 0xcd, 0x50, 0x79, 0xcd,
     }},
};
inline constexpr size_t kReleaseKeyCount = sizeof kReleaseKeys / sizeof kReleaseKeys[0];

static_assert(kReleaseKeyCount >= 1 && kReleaseKeyCount <= 2, "one or two release keys");
