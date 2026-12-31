// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: see ../run.sh.
#pragma once
#include <sys/random.h>
#define esp_fill_random(p, n) ((void)!getrandom(p, n, 0))
