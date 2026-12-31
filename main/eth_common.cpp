// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// eth_common.cpp -- target-neutral Ethernet plumbing: esp_netif, the DHCP
// client, link/IP event tracking and the status snapshot.
//
// Everything board-specific (MAC/PHY creation, data interface, pin assignment,
// PHY power sequencing) lives behind board_eth_new() -- see board_eth.h. This
// file must stay free of #if IDF_TARGET.
//
// Replaces mono-core's wifi.cpp and is deliberately much smaller: there are no
// credentials, no AP fallback, no scan and no provisioning. The link is either
// up or it is not, and recovery is the PHY's autonegotiation plus esp_eth's own
// link-check timer -- no retry loop needed here.
#include "eth.h"

#include "board_eth.h"
#include "esp_eth.h"
#include "esp_eth_driver.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_sntp.h"
#include "lwip/etharp.h"
#include "net_addr.h"
#include "ntp_cfg.h"
#include "sdkconfig.h"

#include <cstdio>
#include <cstring>

static const char* TAG = "eth";

static esp_netif_t*     s_netif   = nullptr;
static esp_eth_handle_t s_handle  = nullptr;
static bool             s_link_up = false;
static bool             s_has_ip  = false;

// IPv6 addresses, kept as strings because that is all any consumer wants and it
// avoids handing raw esp_ip6_addr_t across the status API. Written only from the
// event handlers (one task), read under no lock -- same contract as s_has_ip.
static bool s_has_ip6 = false;
static char s_ip6_ll[46] = {};   // link-local, fe80::/10
static char s_ip6_gl[46] = {};   // first global / unique-local, if any

static void on_eth_event(void*, esp_event_base_t, int32_t id, void*) {
    switch (id) {
        case ETHERNET_EVENT_CONNECTED: {
            s_link_up = true;
            ESP_LOGI(TAG, "link up");
            // Ask for an IPv6 link-local address. esp_netif does NOT do this on
            // its own for Ethernet -- without this call the interface stays
            // IPv4-only, which is invisible until something actually needs v6.
            //
            // Non-fatal by design, like everything else in this file: a failure
            // here costs IPv6 and nothing more. The address itself arrives
            // asynchronously as IP_EVENT_GOT_IP6 once duplicate-address
            // detection completes.
            const esp_err_t e6 = esp_netif_create_ip6_linklocal(s_netif);
            if (e6 != ESP_OK) {
                ESP_LOGW(TAG, "create_ip6_linklocal failed: %s -- IPv4 only",
                         esp_err_to_name(e6));
            }
            break;
        }
        case ETHERNET_EVENT_DISCONNECTED:
            s_link_up = false;
            s_has_ip  = false;
            s_has_ip6 = false;
            s_ip6_ll[0] = '\0';
            s_ip6_gl[0] = '\0';
            ESP_LOGW(TAG, "link down");
            break;
        case ETHERNET_EVENT_STOP:
            s_link_up = false;
            s_has_ip  = false;
            s_has_ip6 = false;
            s_ip6_ll[0] = '\0';
            s_ip6_gl[0] = '\0';
            break;
        default:
            break;
    }
}

static void on_got_ip(void*, esp_event_base_t, int32_t, void* data) {
    const auto* ev = static_cast<ip_event_got_ip_t*>(data);
    s_has_ip = true;
    ESP_LOGI(TAG, "got IP " IPSTR " gw " IPSTR,
             IP2STR(&ev->ip_info.ip), IP2STR(&ev->ip_info.gw));

    // No RTC on these boards, so the clock starts at 1970 until SNTP sets it.
    // Device "last seen", cron rules and the timezone setting all need it.
    // ntp_cfg owns the server (the public default, or a local one from
    // Settings for a network without internet access). On EVERY address, as
    // its contract says: each DHCP lease rewrites the server list and drops
    // the public fallback, and a once-only start lost it for good (review
    // F36). Renewals that keep the address raise no event: eth_ntp_reconcile().
    ntp_cfg_start();
}

void eth_ntp_reconcile() {
    // lwIP puts the router's time server at slot 0 and clears slot 1 -- the
    // public fallback -- on every DHCP ACK, renewals included. Put it back.
    char router[48];
    if (s_has_ip && ntp_cfg_dhcp_server(router, sizeof(router)) && !esp_sntp_getservername(1)) {
        ESP_LOGI(TAG, "DHCP renewal dropped the fallback time server -- restoring it");
        ntp_cfg_start();
    }
}

// One event per address, and a dual-stack interface legitimately has several:
// link-local first, then any SLAAC-derived global or unique-local addresses.
// They are kept separate because they are not interchangeable -- link-local
// reaches the same L2 segment only, which is fine for a commissioner on the LAN
// but useless to anything routed.
static void on_got_ip6(void*, esp_event_base_t, int32_t, void* data) {
    const auto* ev = static_cast<ip_event_got_ip6_t*>(data);

    char buf[46];
    snprintf(buf, sizeof(buf), IPV6STR, IPV62STR(ev->ip6_info.ip));

    // esp_ip6_addr_t is const-incorrect in this API; the call only reads it.
    auto* addr = const_cast<esp_ip6_addr_t*>(&ev->ip6_info.ip);
    const esp_ip6_addr_type_t type = esp_netif_ip6_get_addr_type(addr);

    const char* kind = "other";
    switch (type) {
        case ESP_IP6_ADDR_IS_LINK_LOCAL:
            kind = "link-local";
            snprintf(s_ip6_ll, sizeof(s_ip6_ll), "%s", buf);
            break;
        case ESP_IP6_ADDR_IS_GLOBAL:
            kind = "global";
            snprintf(s_ip6_gl, sizeof(s_ip6_gl), "%s", buf);
            break;
        case ESP_IP6_ADDR_IS_UNIQUE_LOCAL:
            kind = "unique-local";
            // Only take a ULA if no global address has been seen -- a global
            // one is strictly more useful and must not be overwritten.
            if (s_ip6_gl[0] == '\0') {
                snprintf(s_ip6_gl, sizeof(s_ip6_gl), "%s", buf);
            }
            break;
        default:
            break;   // site-local / v4-mapped / unknown: report, do not store
    }
    s_has_ip6 = (s_ip6_ll[0] != '\0') || (s_ip6_gl[0] != '\0');
    ESP_LOGI(TAG, "got IPv6 %s: %s", kind, buf);
}

void eth_start() {
    if (s_handle) return;   // idempotent

    ESP_ERROR_CHECK(esp_netif_init());
    // May already exist if another subsystem created it first; tolerate that.
    esp_err_t loop_err = esp_event_loop_create_default();
    if (loop_err != ESP_OK && loop_err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(loop_err);
    }

    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    s_netif = esp_netif_new(&netif_cfg);
    // Same name as mDNS, sent in the DHCP request, so the router's client
    // list shows "zhac" -- the fallback for phones that cannot resolve
    // zhac.local. Without it IDF sends its default, "espressif".
    esp_netif_set_hostname(s_netif, CONFIG_ZHAC_MDNS_HOSTNAME);

    esp_eth_mac_t* mac = nullptr;
    esp_eth_phy_t* phy = nullptr;
    esp_err_t err = board_eth_new(&mac, &phy);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "board_eth_new failed: %s -- continuing with link down",
                 esp_err_to_name(err));
        return;
    }

    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    err = esp_eth_driver_install(&eth_cfg, &s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_eth_driver_install failed: %s -- link stays down",
                 esp_err_to_name(err));
        s_handle = nullptr;
        return;
    }

    // PHY quirks that need a live handle, before the link is brought up.
    // Failure here is loud but not fatal: on the S31 it means the RGMII clock
    // delays are unset, so the link may come up yet corrupt data -- far better
    // to see this line in the log than to chase phantom packet loss.
    err = board_eth_post_install(s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "board_eth_post_install failed: %s -- PHY may be "
                      "misconfigured; expect an unreliable link",
                 esp_err_to_name(err));
    }

    ESP_ERROR_CHECK(esp_netif_attach(s_netif, esp_eth_new_netif_glue(s_handle)));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID,
                                               &on_eth_event, nullptr));
    // IP_EVENT_GOT_IP6 is transport-generic -- there is no IP_EVENT_ETH_GOT_IP6.
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_GOT_IP6,
                                               &on_got_ip6, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP,
                                               &on_got_ip, nullptr));
    net_addr_boot();
    ESP_ERROR_CHECK(esp_eth_start(s_handle));
    ESP_LOGI(TAG, "started -- waiting for the link");
}

bool eth_link_up() { return s_link_up; }

NetAddr eth_address() {
    NetAddr a;
    esp_netif_ip_info_t i{};
    if (!s_netif || esp_netif_get_ip_info(s_netif, &i) != ESP_OK || !i.ip.addr) return a;
    a.ip   = i.ip.addr;
    a.mask = i.netmask.addr;
    a.gw   = i.gw.addr;
    esp_netif_dns_info_t d{};
    if (esp_netif_get_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &d) == ESP_OK && d.ip.type == ESP_IPADDR_TYPE_V4)
        a.dns = d.ip.u_addr.ip4.addr;
    return a;
}

// The new address raises IP_EVENT_ETH_GOT_IP like a lease does (at once, or with the link), so time, mDNS and the rest
// follow by themselves.
void eth_use(const NetAddr& a) {
    if (!s_netif) return;
    if (!a.ip) {
        esp_netif_dhcp_status_t st;   // already asking: no new event would come for an address it has
        if (esp_netif_dhcpc_get_status(s_netif, &st) == ESP_OK && st == ESP_NETIF_DHCP_STARTED) return;
        s_has_ip = false;
        const esp_err_t e = esp_netif_dhcpc_start(s_netif);
        if (e != ESP_OK) ESP_LOGE(TAG, "DHCP not started: %s", esp_err_to_name(e));
        return;
    }
    s_has_ip = false;
    (void)esp_netif_dhcpc_stop(s_netif);   // "already stopped" is fine
    esp_netif_ip_info_t i{};
    i.ip.addr      = a.ip;
    i.netmask.addr = a.mask;
    i.gw.addr      = a.gw;
    const esp_err_t e = esp_netif_set_ip_info(s_netif, &i);
    if (e != ESP_OK) ESP_LOGE(TAG, "address not set: %s", esp_err_to_name(e));
    if (!a.dns) return;
    // shortcut: set once. With ZHAC_WIFI_HOSTED the Wi-Fi's DHCP client replaces it; set it again on its events when that
    // option leaves testing.
    esp_netif_dns_info_t d{};
    d.ip.type            = ESP_IPADDR_TYPE_V4;
    d.ip.u_addr.ip4.addr = a.dns;
    esp_netif_set_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &d);
}

bool eth_host_answers(uint32_t ip) {
    struct Ask { netif* n; ip4_addr_t ip; bool known; } ask{};
    if (!s_netif) return false;
    ask.n       = static_cast<netif*>(esp_netif_get_netif_impl(s_netif));
    ask.ip.addr = ip;
    // The ARP table belongs to the TCP/IP thread.
    esp_netif_tcpip_exec([](void* p) -> esp_err_t {
        auto* a = static_cast<Ask*>(p);
        eth_addr*         mac  = nullptr;
        const ip4_addr_t* addr = nullptr;
        a->known = etharp_find_addr(a->n, &a->ip, &mac, &addr) >= 0;
        if (!a->known) etharp_request(a->n, &a->ip);
        return ESP_OK;
    }, &ask);
    return ask.known;
}

void eth_get_status(NetStatus* out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    out->link_up = s_link_up;
    out->has_ip  = s_has_ip;

    uint8_t mac[6]{};
    if (s_handle &&
        esp_eth_ioctl(s_handle, ETH_CMD_G_MAC_ADDR, mac) == ESP_OK) {
        snprintf(out->mac, sizeof(out->mac), "%02x:%02x:%02x:%02x:%02x:%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }

    if (s_link_up && s_handle) {
        eth_speed_t  spd = ETH_SPEED_10M;
        eth_duplex_t dup = ETH_DUPLEX_HALF;
        if (esp_eth_ioctl(s_handle, ETH_CMD_G_SPEED, &spd) == ESP_OK) {
            // ETH_SPEED_1000M exists on targets with a gigabit MAC (S31);
            // report it rather than silently collapsing to 10.
            switch (spd) {
                case ETH_SPEED_100M: out->speed_mbps = 100;  break;
                case ETH_SPEED_10M:  out->speed_mbps = 10;   break;
                default:             out->speed_mbps = 1000; break;
            }
        }
        if (esp_eth_ioctl(s_handle, ETH_CMD_G_DUPLEX_MODE, &dup) == ESP_OK) {
            out->duplex_full = (dup == ETH_DUPLEX_FULL);
        }
    }

    if (s_has_ip && s_netif) {
        esp_netif_ip_info_t ip{};
        if (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
            snprintf(out->ip,      sizeof(out->ip),      IPSTR, IP2STR(&ip.ip));
            snprintf(out->netmask, sizeof(out->netmask), IPSTR, IP2STR(&ip.netmask));
            snprintf(out->gw,      sizeof(out->gw),      IPSTR, IP2STR(&ip.gw));
        }
    }

    // Straight copies of what the event handlers recorded. Not re-read from
    // esp_netif here: the handler already classified each address by type, and
    // esp_netif_get_ip6_linklocal() would only return the one kind.
    out->has_ip6 = s_has_ip6;
    snprintf(out->ip6_link_local, sizeof(out->ip6_link_local), "%s", s_ip6_ll);
    snprintf(out->ip6_global,     sizeof(out->ip6_global),     "%s", s_ip6_gl);
}
