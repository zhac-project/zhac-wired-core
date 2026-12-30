// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// This hub as the client of one WireGuard server: it dials out over Ethernet, so the router needs no open port, and
// whoever is on that server's network opens the hub by its tunnel address. IPv4 inside the tunnel. Traffic is never
// forwarded between the tunnel and the LAN. The keys are in NVS and never come out again, nor go to a log.
#pragma once
#include <cstddef>
#include <cstdint>

struct WgStatus {
    const char* state;     // none (no file), no_address (the server's name gives none), connecting, up, failed (no memory)
    char        address[16];   // the hub's in the tunnel
    char        host[64];
    uint16_t    port;
};

bool wireguard_vpn_start();   // after eth_start; false: no memory. Until then the calls below do nothing (safe mode)
bool wireguard_vpn_running();

// The client file: nullptr, wg_conf_parse's word, or not_saved. It replaces the one before.
const char* wireguard_vpn_set(const char* text, size_t len);
bool        wireguard_vpn_remove();   // false: NVS refused
WgStatus    wireguard_vpn_status();
