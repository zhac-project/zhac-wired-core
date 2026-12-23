// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The version of the hub's API (REST routes, WS commands and pushes), "MAJOR.MINOR". A new route, command, push or
// optional field raises MINOR; a removal or a change of meaning raises MAJOR. The hub names it in the signed-in
// status (`api_version`, api_status_fill) and in the WS `auth` reply (ws_bridge.cpp, reply_auth_ok). A client that
// is told no version talks to a hub from before this header and can assume 1.0.
// tools/api_contract.py reads the two numbers: keep each a "#define NAME <digits>" line.
#pragma once

#define ZHAC_API_VERSION_MAJOR 1
#define ZHAC_API_VERSION_MINOR 1

#define ZHAC_API_VERSION_STR_(x) #x
#define ZHAC_API_VERSION_STR(x) ZHAC_API_VERSION_STR_(x)
// "1.0": adjacent string literals join, so this is one literal and can sit inside a larger one
#define ZHAC_API_VERSION ZHAC_API_VERSION_STR(ZHAC_API_VERSION_MAJOR) "." ZHAC_API_VERSION_STR(ZHAC_API_VERSION_MINOR)
