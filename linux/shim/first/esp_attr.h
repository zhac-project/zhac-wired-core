// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// IDF's, but for the memory that a board keeps over a restart: that is a section of its own here (main/kept_linux.cpp).
#pragma once
#include_next "esp_attr.h"
#undef __NOINIT_ATTR
#define __NOINIT_ATTR __attribute__((section("zhac_kept")))
