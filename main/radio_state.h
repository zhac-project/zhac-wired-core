// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// radio_state -- protocol-neutral "is there a radio, and is it working?"
//
// Both answers come from the device_backend registry, where esp_zigbee_backend
// registers itself at boot.
#pragma once

// True once any device backend has registered itself. Distinguishes "no radio
// fitted" from "radio fitted but broken".
bool radio_present();

// True when a backend is registered AND reports itself running. This is what
// the `zigbee_ok` field in /api/status and the WS status frame carry.
bool radio_ok();

#include <cstdint>

// ── Permit join ──────────────────────────────────────────────────────────
//
// Wraps zigbee_permit_join() and remembers when the window closes, because
// nothing else does: the backend can open the network but cannot answer "is it
// still open, and for how long?". The SPA polls exactly that to drive its
// countdown badge.
//
