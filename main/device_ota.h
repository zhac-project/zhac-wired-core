// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Zigbee device firmware update from the hub page (research 2026-11-18 C2): the user uploads a device's OTA file,
// the hub holds it in PSRAM and the stack's OTA server serves it to that device only. Rules: device_ota_core.h;
// the stack side: components/esp_zigbee_backend/esp_zb_ota.cpp.
#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_http_server.h"

namespace otafeed { struct Cand; }

// POST /api/device/ota?ieee=0x..., GET /api/device/ota, POST /api/device/ota/cancel; and the stack's callbacks.
bool device_ota_register(httpd_handle_t hd);

// From the main loop: ends an update whose device left the hub, and takes an ended update's image out of the stack.
void device_ota_tick();

// An update is running (waiting for the device, or sending). The feed client asks before it downloads.
bool device_ota_busy();

// The image a vendor's list named, downloaded to PSRAM (heap_caps_malloc, MALLOC_CAP_SPIRAM): the same checks and the
// same session as an uploaded file (POST /api/device/ota). Takes `img` whatever happens: the session keeps it, or it
// is freed. `expect` is what the list said the file is; its OTA header must say the same. nullptr: the update begins
// and the device is told to ask. Else a code: not_an_ota_file, mismatch, radio_down, busy, unknown_device. Blocks up
// to 3 s for an upload in progress (then busy); call it from a task, not the main loop.
const char* device_ota_start_image(uint64_t ieee, uint8_t* img, size_t len, const otafeed::Cand* expect);
