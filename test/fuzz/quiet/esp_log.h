// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A silent esp_log.h for the rules target, in front of simple_rules' host stub (which prints every warning to stderr):
// dsl_parse warns about each bad number it reads, so at fuzzing speed the log would be the run's whole output. The
// arguments stay "used" and type-checked (sizeof, never evaluated), so the code compiles as it does with the stub.
#pragma once
#include <cstdio>

#define ESP_LOGE(tag, fmt, ...) ((void)(tag), (void)sizeof(std::printf(fmt, ##__VA_ARGS__)))
#define ESP_LOGW(tag, fmt, ...) ((void)(tag), (void)sizeof(std::printf(fmt, ##__VA_ARGS__)))
#define ESP_LOGI(tag, fmt, ...) ((void)(tag), (void)sizeof(std::printf(fmt, ##__VA_ARGS__)))
#define ESP_LOGD(tag, fmt, ...) ((void)(tag), (void)sizeof(std::printf(fmt, ##__VA_ARGS__)))
#define ESP_LOGV(tag, fmt, ...) ((void)(tag), (void)sizeof(std::printf(fmt, ##__VA_ARGS__)))
