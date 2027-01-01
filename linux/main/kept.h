// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "esp_system.h"
void kept_read();                         // at the start, in the data folder, before anything asks why the hub started
void kept_write(esp_reset_reason_t why);  // at the end
