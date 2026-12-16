// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Device timers ("On for", "Turn on in", "Turn off in"): the glue around dtimer::Core
// (device_timer_core.h). It takes the write keys on_for* / on_in* / off_in* in device_cmd's pre-hook,
// fires them from its own 1 s task, keeps them in NVS ("dev_timer" / "slots") and publishes on_at* /
// off_at* into the shadow. Spec: extra/docs/superpowers/specs/2026-12-03-device-timers-design.md.
// Host check: test/host/device_timer_glue/run.sh.
#pragma once
#include <cstddef>
#include <cstdint>

#include "zcl_attribute.h"   // ATTR_KEY_MAX

constexpr size_t kDeviceTimerMaxGangs = 32;   // more than any definition has (24)

void device_timer_init(void);    // after the pool restore: load the stored timers, register the pre-hook, start the task "dtimer"
void device_timer_start(void);   // subscribe to reports, leaves and rejoins
// A hard remove (the removed hook): every timer of the device goes. A leave (DEVICE_LEAVE, also a leave
// with rejoin) drops only its Ons; its Offs stay and fire (R19).
void device_timer_forget(uint64_t ieee);
// A deliberate restart's flush (main.cpp, esp_register_shutdown_handler): writes what the task has not saved yet.
void device_timer_flush_now(void);
// The device's on/off gangs that take timers ("state", "state_l1", ...); 0 for a battery, local or
// unknown device. May allocate a few KB for a Tuya datapoint device; `whole`, when given, turns false when
// that found no memory: the list then lacks gangs (C8 review R5, zhac_adapter_onoff_gangs).
size_t device_timer_gangs(uint64_t ieee, char (*out)[ATTR_KEY_MAX], size_t max, bool* whole = nullptr);
