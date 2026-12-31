// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "esp_netif.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

ESP_EVENT_DEFINE_BASE(IP_EVENT);

// The interface of the default route (/proc/net/route).
static bool default_if(char out[IFNAMSIZ], uint32_t* gw) {
    FILE* f = fopen("/proc/net/route", "re");
    if (!f) return false;
    char line[256], name[IFNAMSIZ];
    unsigned long dst, via;
    bool found = false;
    while (!found && fgets(line, sizeof line, f))
        if (sscanf(line, "%15s %lx %lx", name, &dst, &via) == 3 && dst == 0) {
            snprintf(out, IFNAMSIZ, "%s", name);
            *gw = (uint32_t)via;
            found = true;
        }
    fclose(f);
    return found;
}

static bool real(const char* name) {
    char path[64];
    snprintf(path, sizeof path, "/sys/class/net/%s/device", name);
    return access(path, F_OK) == 0;
}

extern "C" {

esp_err_t esp_netif_init(void) { return ESP_OK; }
esp_netif_t* esp_netif_get_default_netif(void) { static int one; return reinterpret_cast<esp_netif_t*>(&one); }
esp_netif_t* esp_netif_get_handle_from_ifkey(const char* key) { return strcmp(key, "ETH_DEF") ? nullptr : esp_netif_get_default_netif(); }

// The hub's interface: that of the default route, else the first real one (not Docker's or a VPN's) that is up with an address.
static esp_err_t find(char name[IFNAMSIZ], esp_netif_ip_info_t* out) {
    *out = {};
    name[0] = '\0';
    default_if(name, &out->gw.addr);
    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) return ESP_FAIL;
    for (ifaddrs* i = all; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP)) continue;
        if (name[0] ? strcmp(name, i->ifa_name) != 0 : !(i->ifa_flags & IFF_RUNNING) || !real(i->ifa_name)) continue;
        snprintf(name, IFNAMSIZ, "%s", i->ifa_name);
        out->ip.addr = reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr;
        out->netmask.addr = reinterpret_cast<sockaddr_in*>(i->ifa_netmask)->sin_addr.s_addr;
        break;
    }
    freeifaddrs(all);
    return ESP_OK;
}
esp_err_t esp_netif_get_ip_info(esp_netif_t*, esp_netif_ip_info_t* out) {
    char name[IFNAMSIZ];
    return find(name, out);
}
esp_err_t esp_netif_get_netif_impl_name(esp_netif_t*, char* name) {
    esp_netif_ip_info_t i;
    return find(name, &i);
}
int esp_netif_get_netif_impl_index(esp_netif_t* n) {
    char name[IFNAMSIZ];
    return esp_netif_get_netif_impl_name(n, name) == ESP_OK ? if_nametoindex(name) : -1;
}
const char* esp_netif_get_desc(esp_netif_t*) { return "network"; }
// The hub's name leads to its IPv4 address only (mDNS asks these two).
esp_err_t esp_netif_get_ip6_linklocal(esp_netif_t*, esp_ip6_addr_t*) { return ESP_FAIL; }
int esp_netif_get_all_ip6(esp_netif_t*, esp_ip6_addr_t[]) { return 0; }
bool esp_netif_is_netif_up(esp_netif_t* n) {
    esp_netif_ip_info_t i;
    return esp_netif_get_ip_info(n, &i) == ESP_OK && i.ip.addr;
}
char* esp_ip4addr_ntoa(const esp_ip4_addr_t* a, char* buf, int len) { return const_cast<char*>(inet_ntop(AF_INET, a, buf, len)); }

}  // extern "C"
