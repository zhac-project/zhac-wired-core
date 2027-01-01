// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// eth.h and net_addr.h on Linux: the system owns the interface, its address and its clock. The hub reads the address and
// tells the rest of the app when it comes, changes or goes.
#include "ArduinoJson.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "eth.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net_addr.h"
#include "net_discovery.h"
#include "mdns.h"
#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
#include <ifaddrs.h>
#include <net/if.h>
#include <netpacket/packet.h>
#include <unistd.h>

ESP_EVENT_DEFINE_BASE(ETH_EVENT);

static void text(uint32_t ip, char out[16]) {
    if (ip) inet_ntop(AF_INET, &ip, out, 16);
    else out[0] = '\0';
}

// mDNS (net_discovery.cpp) speaks on one interface and has to be told when the address there changes.
static void announce(uint32_t ip) {
    static uint32_t have;
    if (ip == have || !net_discovery_hostname()[0]) return;   // no name yet: mDNS does not run
    esp_netif_t* n = esp_netif_get_default_netif();
    mdns_register_netif(n);   // refused the second time
    if (have) mdns_netif_action(n, MDNS_EVENT_DISABLE_IP4);
    if (ip) mdns_netif_action(n, MDNS_EVENT_ENABLE_IP4);
    have = ip;
}

static void watch(void*) {
    uint32_t last = 0;
    for (;; vTaskDelay(pdMS_TO_TICKS(3000))) {
        esp_netif_ip_info_t i;
        if (esp_netif_get_ip_info(nullptr, &i) != ESP_OK) continue;
        announce(i.ip.addr);
        if (i.ip.addr == last) continue;
        last = i.ip.addr;
        if (last) {
            ip_event_got_ip_t ev{};
            ev.ip_info = i;
            esp_event_post(IP_EVENT, IP_EVENT_ETH_GOT_IP, &ev, sizeof ev, portMAX_DELAY);
        } else {
            esp_event_post(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED, nullptr, 0, portMAX_DELAY);
        }
    }
}

void eth_start() {
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    xTaskCreate(watch, "net_watch", 4096, nullptr, 2, nullptr);
}

void eth_get_status(NetStatus* out) {
    *out = {};
    esp_netif_ip_info_t i;
    if (esp_netif_get_ip_info(nullptr, &i) != ESP_OK || !i.ip.addr) return;
    out->link_up = out->has_ip = true;
    text(i.ip.addr, out->ip);
    text(i.netmask.addr, out->netmask);
    text(i.gw.addr, out->gw);
    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) return;
    const char* name = nullptr;
    for (ifaddrs* a = all; a && !name; a = a->ifa_next)
        if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && reinterpret_cast<sockaddr_in*>(a->ifa_addr)->sin_addr.s_addr == i.ip.addr) name = a->ifa_name;
    for (ifaddrs* a = all; a && name; a = a->ifa_next) {
        if (!a->ifa_addr || strcmp(name, a->ifa_name)) continue;
        if (a->ifa_addr->sa_family == AF_PACKET) {
            const uint8_t* m = reinterpret_cast<sockaddr_ll*>(a->ifa_addr)->sll_addr;
            snprintf(out->mac, sizeof out->mac, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
        } else if (a->ifa_addr->sa_family == AF_INET6) {
            const in6_addr& v6 = reinterpret_cast<sockaddr_in6*>(a->ifa_addr)->sin6_addr;
            char* to = IN6_IS_ADDR_LINKLOCAL(&v6) ? out->ip6_link_local : out->ip6_global;
            if (!to[0]) inet_ntop(AF_INET6, &v6, to, sizeof out->ip6_global);
            out->has_ip6 = true;
        }
    }
    char path[64];
    snprintf(path, sizeof path, "/sys/class/net/%s/speed", name ? name : "");
    freeifaddrs(all);   // `name` is in there
    if (FILE* f = fopen(path, "re")) {   // no speed for Wi-Fi: stays 0
        int mbps = 0;
        if (fscanf(f, "%d", &mbps) == 1 && mbps > 0) out->speed_mbps = mbps, out->duplex_full = true;
        fclose(f);
    }
}

bool eth_link_up() { return esp_netif_is_netif_up(nullptr); }
void eth_ntp_reconcile() {}

NetAddr eth_address() {
    esp_netif_ip_info_t i;
    NetAddr a;
    if (esp_netif_get_ip_info(nullptr, &i) == ESP_OK) a.ip = i.ip.addr, a.mask = i.netmask.addr, a.gw = i.gw.addr;
    return a;
}

// The address is set in the system, not on the hub's page.
void net_addr_boot() {}
bool net_addr_differs(const NetAddr&) { return false; }
void net_addr_set(const NetAddr&) {}
void net_addr_signed_in(int) {}
void net_addr_state(JsonObject out) {
    out["mode"] = "system";
    out["note"] = "";
    const NetAddr a = eth_address();
    JsonObject n = out["now"].to<JsonObject>();
    n["mode"] = "system";
    char t[16];
    text(a.ip, t); n["ip"] = std::string(t);
    text(a.mask, t); n["netmask"] = std::string(t);
    text(a.gw, t); n["gateway"] = std::string(t);
}
