// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: the stack and the wall clock, set by the test (harness.cpp).
#pragma once
#include <cstdint>
bool     esp_zigbee_backend_network_up(void);
uint32_t esp_zigbee_backend_wall_clock_s(void);   // 0 = not set
