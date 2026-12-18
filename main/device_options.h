// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// device_options — per-device runtime options (occupancy_timeout /
// debounce_ms / throttle_ms), persisted to NVS namespace "zhac_opt" keyed by
// ieee, and applied to device_shadow.
//
// Single-chip parity with net-core's `api_device_options_set`: net-core
// stores the body to `zhac_opt` and sends DEVICE_OPTIONS_SET over HAP so the
// P4 device_shadow applies the three setters. Here there is no HAP hop —
// device_shadow is local, so we apply the setters directly and re-apply from
// NVS on boot. Key scheme ("%014llx") matches net-core for store compatibility.
#pragma once
#include <cstddef>
#include <cstdint>

// Parse an options JSON object (occupancy_timeout? / debounce_ms? /
// flood_protection? / throttle_ms? / no_occupancy_since? / transition?; any
// other keys ignored), apply the present fields to device_shadow, and persist
// the blob to NVS. Returns true if all present fields applied. `json`/`len` is
// the raw object body.
//
// `ota_policy` ("manual" | "auto"), `ota_start` and `ota_end` (minutes after local midnight, 0..1440) are the device's
// update policy (ota_policy_core.h): they travel together, are applied to ota_feed's table and restored at boot; a
// call that carries any of them with an invalid policy is refused whole (a key sent as null is present, and invalid).
//
// `transition` is a light's default fade in seconds, 0..6553.4 (one decimal;
// the shadow keeps tenths); null takes it back to none. The stored blob is
// plain JSON, so a record written before an option existed restores with that
// option unset -- nothing is versioned, nothing is rewritten on boot.
bool device_options_set(uint64_t ieee, const char* json, size_t len);

// Copy the stored options JSON for `ieee` into `out` (NUL-terminated).
// Returns the string length, or 0 if nothing stored (out set to "").
size_t device_options_get_json(uint64_t ieee, char* out, size_t cap);

// Boot: re-apply every persisted options blob to device_shadow. Call once
// after device_shadow_init + the device-pool restore.
void device_options_restore_all();

// A hard remove: erase the device's stored options, so a device paired again
// later does not inherit them (review PB-08). A soft remove keeps them.
void device_options_forget(uint64_t ieee);
