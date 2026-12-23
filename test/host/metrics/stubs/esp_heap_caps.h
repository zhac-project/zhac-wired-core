// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdlib>
#define MALLOC_CAP_8BIT 1
#define MALLOC_CAP_INTERNAL 2
#define MALLOC_CAP_SPIRAM 4
extern bool g_oom;
inline void* heap_caps_malloc(size_t n, unsigned) { return g_oom ? nullptr : malloc(n); }
inline void heap_caps_free(void* p) { free(p); }
inline size_t heap_caps_get_free_size(unsigned) { return 380000; }
inline size_t heap_caps_get_largest_free_block(unsigned) { return 300000; }
