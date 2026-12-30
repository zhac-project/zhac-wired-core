// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Included by lwIP itself (ESP_IDF_LWIP_HOOK_FILENAME, see ../CMakeLists.txt): its IPv4 route lookup asks zhac_wg_route,
// which passes on to IDF's own hook.
#pragma once

struct netif;

#ifdef __cplusplus
extern "C" {
#endif
struct netif* zhac_wg_route(const ip4_addr_t* src, const ip4_addr_t* dest);
#ifdef __cplusplus
}
#endif

#undef LWIP_HOOK_IP4_ROUTE_SRC
#define LWIP_HOOK_IP4_ROUTE_SRC zhac_wg_route
