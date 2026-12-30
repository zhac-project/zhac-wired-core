// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "lwip/arch.h"
#include "lwip/ip4_addr.h"
#ifdef ESP_IDF_LWIP_HOOK_FILENAME
#include ESP_IDF_LWIP_HOOK_FILENAME
#endif
#ifdef __cplusplus
extern "C" {
#endif
struct netif* ip4_route_src_hook(const ip4_addr_t* src, const ip4_addr_t* dest);
#ifdef __cplusplus
}
#endif
