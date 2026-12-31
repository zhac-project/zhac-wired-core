// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// The part of espressif/mdns that hub_link.cpp uses.
// shortcut: no mDNS on Linux yet, neighbour hubs need this one's address typed in; add it with zhac-os (step 4).
#pragma once
#include "esp_err.h"
#include "esp_netif_ip_addr.h"
#include <stddef.h>
#include <stdint.h>
#define MDNS_TYPE_PTR 0x000C
typedef struct { const char *key, *value; } mdns_txt_item_t;
typedef struct mdns_ip_addr_s { esp_ip_addr_t addr; struct mdns_ip_addr_s* next; } mdns_ip_addr_t;
typedef struct mdns_result_s {
    struct mdns_result_s* next;
    mdns_txt_item_t* txt;
    size_t txt_count;
    mdns_ip_addr_t* addr;
} mdns_result_t;
typedef struct mdns_search_once_s mdns_search_once_t;
static inline esp_err_t mdns_service_add(const char*, const char*, const char*, uint16_t, mdns_txt_item_t*, size_t) { return ESP_ERR_NOT_SUPPORTED; }
static inline esp_err_t mdns_service_remove(const char*, const char*) { return ESP_OK; }
static inline mdns_search_once_t* mdns_query_async_new(const char*, const char*, const char*, uint16_t, uint32_t, size_t, void*) { return nullptr; }
static inline bool mdns_query_async_get_results(mdns_search_once_t*, uint32_t, mdns_result_t** r, uint8_t* n) { *r = nullptr; *n = 0; return true; }
static inline esp_err_t mdns_query_async_delete(mdns_search_once_t*) { return ESP_OK; }
static inline void mdns_query_results_free(mdns_result_t*) {}
