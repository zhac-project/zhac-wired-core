// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Events between ZHAC hubs in one network: a rule's `hub.event house_b door_open` here fires `ON Event#house_a/door_open`
// there, without a server between them (spec 2026-12-30). The protocol is hub_link_core.h; this is its NVS (`zhac_hubs`),
// mDNS (`_zhac-hub._tcp`), task, rule hooks and routes.
#pragma once

#include "esp_http_server.h"

// The stored group and the hooks of `hub.event`: after nvs_flash_init and before simple_rules_init.
void hub_link_init();
// The task: after the network. Not in safe mode; then no event goes out or comes in.
void hub_link_start();
// GET/POST /api/hubs (signed in) and POST /api/hub-link (other hubs; the message's signature is its key).
void hub_link_register(httpd_handle_t hd);
