// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Over-the-air update for this single-chip build: WS `ota.update {url}`
// downloads an app image (a release's `-ota.bin`) over HTTPS into the idle
// OTA slot and reboots into it. The web UI is embedded in the app, so it is
// replaced too. Progress goes out as `ota.start` / `ota.progress` /
// `ota.complete` with target "self".
// Starts the post-update health check when the running image is still on
// trial (see ota_update.cpp). Call once the web server and radio are up.
void ota_update_init();

// Early in app_main (NVS and the log ring up): counts boots that crashed within
// two minutes of starting. From three in a row it returns true: safe mode, no
// Lua, MQTT or cloud link this boot (review 2026-10-24 PB-04). From five, an
// image that has not yet run a day rolls back to the other one when it can
// (does not return; the old image shows why). See boot_guard_rule.h.
bool ota_update_boot_guard();
bool ota_update_safe_mode();

// No other image can come back by itself any more: this one has run a day (boot_guard_rule.h), or there is none to go
// back to. What an older firmware could not read may change its place from then on (the rules' move to zhac_data).
// Valid after ota_update_boot_guard().
bool ota_update_image_settled();

// "pending" while a fresh image is being checked, "verified" once it is kept
// (or was never on trial), "rolling_back" for the seconds before the reboot.
const char* ota_update_state();

// Why the previous update was undone, or nullptr. Cleared when an update starts.
const char* ota_update_rollback_reason();

// The device store's move to zhac_data could not be marked final yet (storage full?):
// retried from 5 s backing off to hourly; the old copy stays on nvs until then, and an
// older version is refused. A restart meanwhile loses nothing while nvs reads back whole
// (review 2026-10-28 R-03, fix review N4; 2026-10-29 N-05, fix review M-1, M-3, M-4).
bool ota_update_store_unconfirmed();

// The same flag read straight from NVS, for boot code that runs before ota_update_init() (cloud logs). Set
// when the health deadline undid an update; it stays set until the next update starts or an image is kept.
// Reads NVS: main task only.
bool ota_update_rolled_back();

// False (and `*err` set) when an update is already running or the URL is
// not https://. The download is refused (ota.complete with err) when it is not
// this firmware, or an older release and `allow_older` is false (ota_image.h).
bool ota_update_start(const char* url, bool allow_older, const char** err);

// The idle OTA slot for a full-backup restore (backup.cpp), which stages there: false while an update runs or the
// running image is on trial (a rollback would need the image the restore overwrites). Updates are refused until
// the release.
bool ota_update_slot_claim();
void ota_update_slot_release();
