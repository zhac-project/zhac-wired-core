// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The rest of shim/old_glibc.h: functions glibc has since 2.38 that libraries built elsewhere (libstdc++) or without a
// header ask for by name. Inside the program they tie it to no version.
#include <stdlib.h>
#include <string.h>

long          __isoc23_strtol(const char* s, char** end, int base);
unsigned long __isoc23_strtoul(const char* s, char** end, int base);
size_t        strlcpy(char* dst, const char* src, size_t size);
size_t        strlcat(char* dst, const char* src, size_t size);

long          __isoc23_strtol(const char* s, char** end, int base) { return strtol(s, end, base); }
unsigned long __isoc23_strtoul(const char* s, char** end, int base) { return strtoul(s, end, base); }

size_t strlcpy(char* dst, const char* src, size_t size) {
    const size_t len = strlen(src);
    if (size) {
        const size_t n = len < size ? len : size - 1;
        memcpy(dst, src, n);
        dst[n] = '\0';
    }
    return len;
}

size_t strlcat(char* dst, const char* src, size_t size) {
    const size_t have = strnlen(dst, size);
    return have + strlcpy(dst + have, src, size - have);
}
