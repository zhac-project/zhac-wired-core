// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The home's modes as a device of the hub's own, "Home": rules, Lua, MQTT and the clients read and set them like any
// attribute, and the shadow keeps the values over a restart. The device is there while at least one mode is set up.
#pragma once

#include <cstddef>
#include <cstdint>

#include <ArduinoJson.h>

#include "home_modes_config.h"

// Locally administered IEEE ("ZHACM"), protocol PROTO_LOCAL.
constexpr uint64_t kHomeIeee = 0x025A4841434D4400ULL;

// app_main, in this order: before anything can send a command; after the pool restore; after the shadow restore.
void home_modes_early_init();
void home_modes_attach_device();
void home_modes_start();

// Saves and applies a whole setup. An entry that stays keeps its value if it still takes it. Caller holds g_edit_mutex.
bool home_modes_apply(const HomeModes& next, char* err, size_t cap);
// The rows as home_modes_to_json writes them, each with its "value".
void home_modes_state(JsonArray rows);
