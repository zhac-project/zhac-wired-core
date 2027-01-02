// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "esp_http_server.h"
// GET/PUT/DELETE /api/vpn: 3 URI handlers. Without CONFIG_ZHAC_WIREGUARD it registers nothing (false).
bool api_vpn_register(httpd_handle_t hd);
