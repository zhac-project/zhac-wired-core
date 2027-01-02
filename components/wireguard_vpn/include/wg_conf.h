// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The WireGuard client configuration file, as a WireGuard server hands it out ([Interface] and one [Peer]).
#pragma once
#include <cstddef>
#include <cstdint>

struct WgNet { uint32_t ip, mask; };   // host byte order; ip has no bits outside mask, but for WgConf::address

struct WgConf {
    static constexpr size_t kTextMax = 1024;   // of the file
    static constexpr size_t kAllowedMax = 2;   // WIREGUARD_MAX_SRC_IPS of the library
    char     private_key[45];                  // base64: what the library takes
    char     public_key[45];                   // the server's
    uint8_t  psk[32];
    bool     has_psk;
    WgNet    address;                          // this hub in the tunnel
    WgNet    allowed[kAllowedMax];
    uint8_t  allowed_count;
    char     host[64];                         // a name or an IPv4 address
    uint16_t port;
    uint16_t mtu;                              // 0: not given
};

// nullptr, or one word the page translates: private_key, address, peer (none), peers (several), public_key, psk,
// endpoint, allowed, mtu. The names and values this hub does not use (DNS, ListenPort, Table, IPv6 addresses,
// PersistentKeepalive: always 25 s) are passed over. On an error `out` holds no key.
const char* wg_conf_parse(const char* text, size_t len, WgConf* out);

// The hub's own connections to `ip` (host byte order) go into the tunnel: its subnet and the AllowedIPs, but for a range wider
// than a /8 (0.0.0.0/0, or its two halves), which only lets anybody in: the hub's way to the internet stays Ethernet.
bool wg_conf_routes(const WgConf& c, uint32_t ip);
