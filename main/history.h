// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The last 24 hours of the devices' numbers for the device page's chart: in PSRAM, empty after a restart (history_core.h).
#pragma once

#include "ArduinoJson.h"

#include <cstdint>

// Listens to every report. After event_bus_init.
void history_start();

// device.history: {keys, step, phase} of the device, and with a key it holds also {key, before, points: [[ago, lo, hi, last], ...]}.
void history_fill(uint64_t ieee, const char* key, JsonObject out);

// The value in effect every ten minutes of the last day, oldest first; NaN before the first report. False: no such value.
bool history_day(uint64_t ieee, const char* key, float out[144]);
