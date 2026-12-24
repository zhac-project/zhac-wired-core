// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
inline const char* esp_err_to_name(esp_err_t) { return "err"; }
