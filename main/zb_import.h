// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Network import and export (R2) on the web server: zb_import.cpp. The pure parts are in zb_import_core.h, the boot
// side in components/esp_zigbee_backend (network_import_if_marked).
#pragma once

#include <cstdint>

#include "esp_err.h"
#include "esp_http_server.h"

// The safety gate: a full backup (POST /api/backup/full) was sent whole within the last 1800 s of `now_s`
// (esp_timer seconds). The web server's task only, as the backup.
bool zb_import_full_backup_recent(uint32_t now_s);

// backup.cpp, once a full backup went out whole.
void zb_import_note_full_backup(void);

// POST /api/network/import/preview, POST /api/network/import/apply, GET /api/network/backup?confirm=1.
esp_err_t zb_import_register(httpd_handle_t hd);
