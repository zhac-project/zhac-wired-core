// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: see ../run.sh.
#pragma once
// Errors and warnings are shown with LOG=1 in the environment.
#include <stdio.h>
#include <stdlib.h>
#define FAKE_LOG(l, tag, ...) do { if (getenv("LOG")) { printf("%s %s: ", l, tag); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define ESP_LOGE(tag, ...) FAKE_LOG("E", tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) FAKE_LOG("W", tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) FAKE_LOG("I", tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) do { if (0) FAKE_LOG("D", tag, __VA_ARGS__); } while (0)
#define ESP_LOGV ESP_LOGD
