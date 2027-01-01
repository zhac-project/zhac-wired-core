// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <stddef.h>
static inline char *strnstr(const char *hay, const char *needle, size_t len) {
    const size_t k = __builtin_strlen(needle);
    if (!k) return (char *)hay;
    for (; len >= k && *hay; ++hay, --len)
        if (*hay == *needle && !__builtin_strncmp(hay, needle, k)) return (char *)hay;
    return 0;
}
