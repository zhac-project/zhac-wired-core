// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ntp_cfg.h"
void ntp_cfg_init(void) {}
void ntp_cfg_start(void) {}
bool ntp_cfg_dhcp_server(char*, size_t) { return false; }
bool ntp_cfg_server_ok(const char* host) { return !host || !host[0]; }
bool ntp_cfg_set_server(const char* host) { return ntp_cfg_server_ok(host); }
const char* ntp_cfg_server(void) { return ""; }   // empty: the system's own
