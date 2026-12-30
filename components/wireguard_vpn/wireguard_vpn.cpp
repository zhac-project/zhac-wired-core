// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The glue around fugo101/wireguard_lwip. The library is a lwIP network interface: everything that touches it runs on the
// TCP/IP task (esp_netif_tcpip_exec), called from one task of ours that holds no lock then.
#include "wireguard_vpn.h"

#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/ip4_addr.h"
#include "lwip/netdb.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"
#include "lwip_default_hooks.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "wg_conf.h"
#include "zhac_task.h"

extern "C" {
#include "wireguard-platform.h"
#include "wireguardif.h"
}

// The handshake's X25519 runs on the TCP/IP task, on top of its receive path.
static_assert(CONFIG_LWIP_TCPIP_TASK_STACK_SIZE >= 8192, "build with sdkconfig.defaults.wireguard");
static_assert(WIREGUARD_MAX_SRC_IPS >= WgConf::kAllowedMax);

extern "C" netif* zhac_wg_route(const ip4_addr_t* src, const ip4_addr_t* dest);

namespace {

constexpr char TAG[] = "wireguard", kNs[] = "zhac_vpn", kKey[] = "conf";
constexpr uint32_t kTickMs = 10000;
constexpr int64_t  kRetryMs = 120000;   // the library gives up by itself after 90 s without an answer
constexpr uint16_t kKeepaliveS = 25;    // the router on the way forgets a silent UDP connection sooner than a server asks

SemaphoreHandle_t s_mu = nullptr;       // the three below
WgConf            s_conf{};             // port 0: none
bool              s_fresh = true;
const char*       s_state = "none";
TaskHandle_t      s_task = nullptr;

// Our task writes these while the interface is off, the TCP/IP task reads them while it is on: never at once.
WgConf    s_run{};
netif*    s_eth = nullptr;
ip_addr_t s_server{};
// The TCP/IP task's.
netif     s_nif{};
uint8_t   s_peer = 0;
bool      s_on = false;

struct Lock {
    Lock() { xSemaphoreTake(s_mu, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(s_mu); }
};

ip_addr_t ip4(uint32_t host_order) {
    ip_addr_t a{};
    ip_addr_set_ip4_u32_val(a, lwip_htonl(host_order));
    return a;
}

// ── on the TCP/IP task ──

esp_err_t tun_stop(void*) {
    if (!s_on) return ESP_OK;
    s_on = false;
    wireguardif_shutdown(&s_nif);   // its timer
    netif_set_down(&s_nif);
    netif_remove(&s_nif);           // drops the TCP connections of the tunnel's address
    wireguardif_free(&s_nif);       // wipes the keys
    return ESP_OK;
}

esp_err_t tun_start(void*) {
    if (netif_get_by_index(netif_get_index(s_eth)) != s_eth) return ESP_FAIL;   // Ethernet is not in lwIP yet
    s_nif = {};
    wireguardif_init_data init{};   // listen_port 0: any free one, nobody has to find it
    init.private_key = s_run.private_key;
    init.bind_netif  = s_eth;       // the encrypted packets never go into the tunnel themselves
    // No address yet: setting one tells esp_netif, which takes netif->state for its own object. With state cleared it looks
    // away, and the library finds its device without it.
    if (!netif_add(&s_nif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, &init, wireguardif_init, tcpip_input)) return ESP_FAIL;
    s_nif.state = nullptr;
    s_on = true;

    wireguardif_peer p;
    wireguardif_peer_init(&p);
    p.public_key    = s_run.public_key;
    p.preshared_key = s_run.has_psk ? s_run.psk : nullptr;
    p.keep_alive    = kKeepaliveS;
    p.allowed_ip    = ip4(s_run.allowed[0].ip);
    p.allowed_mask  = ip4(s_run.allowed[0].mask);
    bool ok = wireguardif_add_peer(&s_nif, &p, &s_peer) == ERR_OK;
    for (size_t i = 1; ok && i < s_run.allowed_count; i++) {
        const ip_addr_t ip = ip4(s_run.allowed[i].ip), mask = ip4(s_run.allowed[i].mask);
        ok = wireguardif_add_allowed_ip(&s_nif, s_peer, &ip, &mask) == ERR_OK;
    }
    if (!ok) {
        tun_stop(nullptr);
        return ESP_FAIL;
    }
    // /32: the tunnel's subnet is zhac_wg_route's business, so a LAN with the same numbers stays reachable.
    const ip_addr_t me = ip4(s_run.address.ip), mask = ip4(0xFFFFFFFF);
    netif_set_addr(&s_nif, ip_2_ip4(&me), ip_2_ip4(&mask), IP4_ADDR_ANY4);
    if (s_run.mtu && s_run.mtu < s_nif.mtu) s_nif.mtu = s_run.mtu;
    netif_set_up(&s_nif);
    return ESP_OK;
}

esp_err_t tun_connect(void*) {
    if (wireguardif_update_endpoint(&s_nif, s_peer, &s_server, s_run.port) != ERR_OK) return ESP_FAIL;
    return wireguardif_connect(&s_nif, s_peer) == ERR_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t tun_is_up(void* stack_left) {   // it has a session key: a server gone silent shows up to 3 minutes later
    *static_cast<unsigned*>(stack_left) = uxTaskGetStackHighWaterMark(nullptr);
    return wireguardif_peer_is_up(&s_nif, s_peer, nullptr, nullptr) == ERR_OK ? ESP_OK : ESP_FAIL;
}

// ── our task ──

bool resolve() {
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    if (getaddrinfo(s_run.host, nullptr, &hints, &res) || !res) return false;
    s_server = ip4(lwip_ntohl(reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr));
    freeaddrinfo(res);
    return true;
}

void task(void*) {
    int64_t tried = 0;   // 0: not since the last file, or the server's name gave no address
    const char* state = "none";
    for (;;) {
        bool fresh;
        {
            Lock l;
            fresh = s_fresh;
        }
        if (fresh) {
            esp_netif_tcpip_exec(tun_stop, nullptr);
            Lock l;
            s_run = s_conf;
            s_fresh = false;
            tried = 0;
        }
        const char* now_state = "none";
        if (s_run.port) {
            // The library keeps its clock's lower bound in flash. Asked here every 10 s, it writes on this task and only
            // rarely in a handshake on the TCP/IP task.
            uint8_t ts[WIREGUARDIF_TIMESTAMP_LEN];
            wireguard_tai64n_now(ts);
            unsigned stack_left = 0;
            if (!s_on) esp_netif_tcpip_exec(tun_start, nullptr);
            if (!s_on) {
                now_state = "failed";
            } else if (esp_netif_tcpip_exec(tun_is_up, &stack_left) == ESP_OK) {
                now_state = "up";
                if (strcmp(state, now_state)) ESP_LOGI(TAG, "TCP/IP task: %u B of stack never used", stack_left);
            } else {
                now_state = "connecting";
                const int64_t now = esp_timer_get_time() / 1000;
                if (!tried || now - tried >= kRetryMs) {   // the name again as well: a home server's address changes
                    tried = resolve() && esp_netif_tcpip_exec(tun_connect, nullptr) == ESP_OK ? now : 0;
                    if (!tried) now_state = "no_address";
                }
            }
        }
        if (strcmp(state, now_state)) ESP_LOGI(TAG, "%s", now_state);
        state = now_state;
        {
            Lock l;
            if (!s_fresh) s_state = state;   // another file came meanwhile: this is the old one's
        }
        ulTaskNotifyTake(pdTRUE, s_run.port ? pdMS_TO_TICKS(kTickMs) : portMAX_DELAY);
    }
}

bool store(const WgConf* c) {   // nullptr: none
    nvs_handle_t h;
    esp_err_t e = nvs_open(kNs, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = c ? nvs_set_blob(h, kKey, c, sizeof *c) : nvs_erase_key(h, kKey);
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e != ESP_OK) ESP_LOGE(TAG, "not saved: %s", esp_err_to_name(e));
    return e == ESP_OK;
}

void apply(const WgConf& c) {
    {
        Lock l;
        s_conf = c;
        s_fresh = true;
        s_state = c.port ? "connecting" : "none";
    }
    xTaskNotifyGive(s_task);
}

}  // namespace

// lwIP's route lookup, on the TCP/IP task. It asks twice: with a source before it looks at the interfaces, and with none
// after no interface's own subnet matched, so the LAN always comes first. The tunnel is returned even while it is down:
// its output then fails, where the default way would send the packet out in clear text. An address that both have is
// Ethernet's: IDF's hook would take the newest interface, the tunnel, and the page would no longer open from the LAN.
netif* zhac_wg_route(const ip4_addr_t* src, const ip4_addr_t* dest) {
    if (s_on) {
        if (!src) {
            if (wg_conf_routes(s_run, lwip_ntohl(dest->addr))) return &s_nif;
        } else if (src->addr == lwip_htonl(s_run.address.ip)) {
            return src->addr == netif_ip4_addr(s_eth)->addr ? s_eth : &s_nif;
        }
    }
    return ip4_route_src_hook(src, dest);
}

bool wireguard_vpn_start() {
    s_mu = xSemaphoreCreateMutex();
    esp_netif_t* eth = esp_netif_get_handle_from_ifkey("ETH_DEF");
    s_eth = eth ? static_cast<netif*>(esp_netif_get_netif_impl(eth)) : nullptr;
    if (!s_mu || !s_eth) return false;
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof s_conf;
        if (nvs_get_blob(h, kKey, &s_conf, &n) != ESP_OK || n != sizeof s_conf) s_conf = {};
        nvs_close(h);
    }
    if (s_conf.port) s_state = "connecting";
    if (zhac_task_create(task, "WireGuard", 6144, nullptr, 3, &s_task) != pdPASS) s_task = nullptr;
    return s_task;
}

bool wireguard_vpn_running() { return s_task; }

const char* wireguard_vpn_set(const char* text, size_t len) {
    WgConf c;
    const char* err = wg_conf_parse(text, len, &c);
    if (!err && !store(&c)) err = "not_saved";
    if (!err) apply(c);
    mbedtls_platform_zeroize(&c, sizeof c);
    return err;
}

bool wireguard_vpn_remove() {
    if (!store(nullptr)) return false;
    apply({});
    return true;
}

WgStatus wireguard_vpn_status() {
    Lock l;
    WgStatus s{};
    s.state = s_state;
    if (!s_conf.port) return s;
    const uint32_t ip = s_conf.address.ip;
    snprintf(s.address, sizeof s.address, "%u.%u.%u.%u", unsigned(ip >> 24), unsigned(ip >> 16 & 255), unsigned(ip >> 8 & 255), unsigned(ip & 255));
    snprintf(s.host, sizeof s.host, "%s", s_conf.host);
    s.port = s_conf.port;
    return s;
}
