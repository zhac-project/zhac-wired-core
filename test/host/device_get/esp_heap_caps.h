// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: heap_caps, defined in harness.cpp so a test can make allocations fail.
#pragma once
#include <cstddef>
#include <cstdint>

#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT   4
void* heap_caps_malloc(size_t size, uint32_t caps);
void* heap_caps_realloc(void* p, size_t size, uint32_t caps);
void  heap_caps_free(void* p);
