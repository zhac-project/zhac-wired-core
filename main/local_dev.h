// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The hub's own (PROTO_LOCAL) devices -- Hub I/O, Alarm, Hub Sound and Home. device_cmd and
// zhc_adapter take one hook each; this routes them by ieee.
#pragma once

#include <cstdint>

#include "device_cmd.h"
#include "zhc_adapter.h"

// At early boot, before anything can send a command.
void local_dev_register(uint64_t ieee, device_cmd_local_fn cmd, zhac_local_exposes_fn exposes);
// Is this one of the hub's own devices (no radio behind it)?
bool local_dev_is(uint64_t ieee);
// For a device that comes and goes with a setup (Hub I/O, Home): its pool entry as the hub expects it, under `name`
// when it is new. Not wanted: removed, but only with `announce`, which also tells everybody (a join or a leave) that the
// device or its exposes changed. app_main at boot, else under g_edit_mutex.
void local_dev_reconcile(uint64_t ieee, const char* name, const char* model, bool want, bool announce);
// The device is always there: its last_seen is now (when there is a clock). Nothing if it is not set up.
void local_dev_seen(uint64_t ieee);
