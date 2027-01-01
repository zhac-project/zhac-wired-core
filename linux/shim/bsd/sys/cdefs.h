// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include ZHAC_SYS_CDEFS_H
#include <stddef.h>
#include <stdint.h>
#define __containerof(x, s, m) ((s *)(void *)((char *)(uintptr_t)(x) - offsetof(s, m)))
#define __offsetof(t, f) offsetof(t, f)
#define __DECONST(type, var) ((type)(uintptr_t)(const void *)(var))
#define __predict_true(x) __builtin_expect(!!(x), 1)
#define __predict_false(x) __builtin_expect(!!(x), 0)
