// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stand-in: the log macros that the code under test uses, checked for their format and dropped.
#pragma once
inline void esp_log_sink(const char*, const char*, ...) __attribute__((format(printf, 2, 3)));
inline void esp_log_sink(const char*, const char*, ...) {}
#define ESP_LOGI(tag, ...) esp_log_sink(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) esp_log_sink(tag, __VA_ARGS__)
#define ESP_LOGE(tag, ...) esp_log_sink(tag, __VA_ARGS__)
