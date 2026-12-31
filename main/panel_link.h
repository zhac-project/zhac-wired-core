// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// HomeTiles wall panels straight on the hub (spec 2026-12-31): up to four, each with its own token and its own devices.
// The protocol is panel_core.h; this is its server (a port of its own, so that panels never take the web page's
// connections), its settings (NVS `zhac_panels`) and the routes of the settings page. Off until the owner switches it on:
// then no port is open and no memory is taken.
#pragma once

#include <cstdint>

#include "esp_http_server.h"

void panel_link_init();    // the settings: after nvs_flash_init, before the routes
void panel_link_start();   // the server, if it is on: after the network and the devices. Not in safe mode
void panel_link_register(httpd_handle_t hd);   // GET/POST /api/panels (signed in)

// The device has another name, other values to show, or is gone.
void panel_link_device_changed(uint64_t ieee);
