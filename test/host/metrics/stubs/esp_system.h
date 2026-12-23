// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <cstdint>
inline uint32_t esp_get_free_heap_size() { return 33000000; }
inline uint32_t esp_get_minimum_free_heap_size() { return 32000000; }
