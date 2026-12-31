// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: see ../run.sh.
#pragma once
#include <arpa/inet.h>
#include <stdio.h>
#include "esp_err.h"
typedef struct { uint32_t addr; } esp_ip4_addr_t;
typedef struct { esp_ip4_addr_t ip; } esp_netif_ip_info_t;
typedef struct { int x; } esp_netif_t;
inline esp_netif_t* esp_netif_get_default_netif() { static esp_netif_t n; return &n; }
inline esp_err_t esp_netif_get_ip_info(esp_netif_t*, esp_netif_ip_info_t* i) { i->ip.addr = htonl(0xC0A80014); return ESP_OK; }
inline char* esp_ip4addr_ntoa(const esp_ip4_addr_t* a, char* out, int n) {
    const uint32_t v = ntohl(a->addr);
    snprintf(out, static_cast<size_t>(n), "%u.%u.%u.%u", v >> 24, v >> 16 & 255, v >> 8 & 255, v & 255);
    return out;
}
