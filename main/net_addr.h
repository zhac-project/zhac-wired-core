// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The hub's IPv4 address on Ethernet, from the router or fixed: net_addr_core.h decides, this stores and applies it.
#pragma once

#include "ArduinoJson.h"
#include "net_addr_core.h"

// From eth_start, before the link comes up: the stored address, if there is one.
void net_addr_boot();
// Would this change anything? The page's request is answered before net_addr_set applies it.
bool net_addr_differs(const NetAddr& next);
void net_addr_set(const NetAddr& next);
// A signed-in request on this socket: on the address that is on trial it ends the trial.
void net_addr_signed_in(int fd);
void net_addr_state(JsonObject out);
