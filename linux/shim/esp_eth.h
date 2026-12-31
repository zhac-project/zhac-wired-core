// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "esp_event.h"
ESP_EVENT_DECLARE_BASE(ETH_EVENT);
enum { ETHERNET_EVENT_DISCONNECTED = 3 };
