// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Zigbee device firmware update from the hub page (research 2026-11-18 C2): the user uploads a device's OTA file,
// the hub holds it in PSRAM and the stack's OTA server serves it to that device only. Rules: device_ota_core.h;
// the stack side: components/esp_zigbee_backend/esp_zb_ota.cpp.
#pragma once

#include <cstddef>
#include <cstdint>

#include "device_ota_core.h"
#include "esp_http_server.h"

namespace otafeed { struct Cand; }

// POST /api/device/ota?ieee=0x..., GET /api/device/ota, POST /api/device/ota/cancel; and the stack's callbacks.
bool device_ota_register(httpd_handle_t hd);

// From the main loop: ends an update whose device left the hub, and takes an ended update's image out of the stack.
void device_ota_tick();

// A transfer is running: downloading, waiting for the device, or sending.
bool device_ota_busy();

// The engine runs one transfer at a time: a download from a vendor's list, an update waiting for the device, or one
// sending (device_ota_core.h). The download takes the engine before it fetches a byte, and the REST upload, a second
// start and the scheduler are refused meanwhile. nullptr: held for `ieee`, shown as "fetching" with what `c` says.
// Else why not: too_many (a transfer runs or is downloading), unknown_device, radio_down, busy (an upload in
// progress or the stack's lock held it for 3 s). Frees the last update's image first. Call it from a task.
const char* device_ota_reserve(uint64_t ieee, const otafeed::Cand& c);

// The download for `ieee` did not end in an update: frees the engine and says why (the session fails with `reason`).
// Nothing when it is no longer that device's download (cancelled).
void device_ota_release(uint64_t ieee, const char* reason);

// The scheduler ends `ieee`'s update while it is downloading or waiting for the device (window_closed, not_asked);
// false when it is not, or already sending: a transfer that is sending runs to its end.
bool device_ota_end_waiting(uint64_t ieee, const char* reason);

// A copy of the engine's session, for the scheduler.
devota::Session device_ota_session();

// The image a vendor's list named, downloaded to PSRAM (heap_caps_malloc, MALLOC_CAP_SPIRAM): the same checks and the
// same session as an uploaded file (POST /api/device/ota), after device_ota_reserve(). Takes `img` whatever happens:
// the session keeps it, or it is freed. `expect` is what the list said the file is; its OTA header must say the same.
// nullptr: the reservation became the update and the device was told to ask. Else a code: not_an_ota_file, mismatch,
// radio_down, busy, unknown_device, cancelled (the user ended it while it downloaded); the reservation is the
// caller's to release. Blocks up to 3 s for the engine's lock; call it from a task, not the main loop.
const char* device_ota_start_image(uint64_t ieee, uint8_t* img, size_t len, const otafeed::Cand* expect);
