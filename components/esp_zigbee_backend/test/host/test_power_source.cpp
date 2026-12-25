// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_interview.cpp's parse_power_source, cut out at build time (see CMakeLists.txt): powerSource out of a Basic
// Read Attributes Response, whatever string came before it. Length 0xFF is ZCL's "no value": no bytes follow it.
#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "power_source.inc"

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}
template <size_t N> static uint8_t source(const uint8_t (&f)[N]) { return parse_power_source(f, N); }

int main() {
    const uint8_t named[] = {0x18, 1, 1, 0x04, 0, 0, 0x42, 2, 'h', 'i', 0x07, 0, 0, 0x30, 3};
    const uint8_t empty[] = {0x18, 1, 1, 0x04, 0, 0, 0x42, 0, 0x07, 0, 0, 0x30, 3};
    const uint8_t none[]  = {0x18, 1, 1, 0x04, 0, 0, 0x42, 0xFF, 0x07, 0, 0, 0x30, 3};
    const uint8_t cut[]   = {0x18, 1, 1, 0x04, 0, 0, 0x42, 9, 'h', 'i'};
    expect("after a name", source(named) == 3);
    expect("after an empty name", source(empty) == 3);
    expect("after a name with no value (length 0xFF)", source(none) == 3);
    expect("a string longer than the frame: unknown", source(cut) == 0);
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\npower source OK\n", g_fail);
    return g_fail;
}
