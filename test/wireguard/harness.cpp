// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// The hub's side: the REAL wireguard_vpn.cpp, wg_conf.cpp, library and IDF's lwIP. Every IP packet that leaves "Ethernet" goes to
// peer.py in one UDP datagram, and every datagram from it comes in on Ethernet. Commands on stdin, one answer line each.
#include <arpa/inet.h>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>
#undef htons
#undef ntohs
#undef htonl
#undef ntohl
#undef INADDR_ANY
#undef INADDR_NONE
#undef INADDR_BROADCAST
#undef INADDR_LOOPBACK
#include "lwip/api.h"
#include "lwip/ip.h"
#include "lwip/tcpip.h"
#include "lwip_default_hooks.h"
#include "wireguard_vpn.h"
#include "chip.h"

static std::thread::id g_tcpip;
extern "C" int sys_thread_tcpip(int) { return g_tcpip == std::thread::id() || g_tcpip == std::this_thread::get_id(); }
static int g_fd;
static netif g_eth;
static int g_bad_state;

// ── the chip ──
static std::mutex g_m;
static std::condition_variable g_cv;
static unsigned g_notes;
extern "C" unsigned ulTaskNotifyTake(int, TickType_t t) {
    std::unique_lock l(g_m);
    auto ready = [] { return g_notes > 0; };
    if (t == portMAX_DELAY) g_cv.wait(l, ready); else g_cv.wait_for(l, std::chrono::milliseconds(t), ready);
    unsigned n = g_notes; g_notes = 0; return n;
}
extern "C" void xTaskNotifyGive(TaskHandle_t) { std::lock_guard l(g_m); g_notes++; g_cv.notify_one(); }
int zhac_task_create(void (*fn)(void*), const char*, unsigned, void* arg, int, TaskHandle_t* out) {
    std::thread(fn, arg).detach(); *out = reinterpret_cast<void*>(1); return pdPASS;
}
struct Exec { esp_err_t (*fn)(void*); void* ctx; esp_err_t r; bool done; std::mutex m; std::condition_variable cv; };
extern "C" esp_err_t esp_netif_tcpip_exec(esp_err_t (*fn)(void*), void* ctx) {
    Exec e{fn, ctx, 0, false, {}, {}};
    tcpip_callback([](void* p) { auto* e = static_cast<Exec*>(p); esp_err_t r = e->fn(e->ctx); std::lock_guard l(e->m); e->r = r; e->done = true; e->cv.notify_one(); }, &e);
    std::unique_lock l(e.m); e.cv.wait(l, [&] { return e.done; }); return e.r;
}
extern "C" esp_netif_t* esp_netif_get_handle_from_ifkey(const char* k) { return strcmp(k, "ETH_DEF") ? nullptr : &g_eth; }
extern "C" netif* ip4_route_src_hook(const ip4_addr_t* src, const ip4_addr_t*) {   // as IDF's lwip_default_hooks.c
    if (src && !ip4_addr_isany(src))
        for (netif* n = netif_list; n; n = n->next)
            if (netif_is_up(n) && netif_is_link_up(n) && !ip4_addr_isany_val(*netif_ip4_addr(n)) && ip4_addr_cmp(src, netif_ip4_addr(n))) return n;
    return nullptr;
}
static std::map<std::string, std::string> g_nvs;
static std::string g_ns[2];
extern "C" {
esp_err_t nvs_open(const char* ns, int, nvs_handle_t* h) { static std::mutex m; std::lock_guard l(m); *h = !strcmp(ns, "zhac_vpn"); g_ns[*h] = ns; return ESP_OK; }
esp_err_t nvs_get_blob(nvs_handle_t h, const char* k, void* p, size_t* n) { std::lock_guard l(g_m); auto i = g_nvs.find(g_ns[h] + k); if (i == g_nvs.end() || i->second.size() > *n) return ESP_ERR_NVS_NOT_FOUND; memcpy(p, i->second.data(), *n = i->second.size()); return ESP_OK; }
esp_err_t nvs_set_blob(nvs_handle_t h, const char* k, const void* p, size_t n) { std::lock_guard l(g_m); g_nvs[g_ns[h] + k].assign(static_cast<const char*>(p), n); return ESP_OK; }
esp_err_t nvs_get_u64(nvs_handle_t h, const char* k, uint64_t* v) { size_t n = 8; return nvs_get_blob(h, k, v, &n); }
esp_err_t nvs_set_u64(nvs_handle_t h, const char* k, uint64_t v) { return nvs_set_blob(h, k, &v, 8); }
esp_err_t nvs_erase_key(nvs_handle_t h, const char* k) { std::lock_guard l(g_m); return g_nvs.erase(g_ns[h] + k) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND; }
esp_err_t nvs_commit(nvs_handle_t) { return ESP_OK; }
void nvs_close(nvs_handle_t) {}
}

// ── Ethernet ──
static err_t eth_out(netif*, pbuf* p, const ip4_addr_t*) {
    char b[2048]; u16_t n = pbuf_copy_partial(p, b, sizeof b, 0);
    send(g_fd, b, n, 0); return ERR_OK;
}
static err_t eth_init(netif* n) { n->name[0] = 'e'; n->name[1] = 'n'; n->mtu = 1500; n->output = eth_out; n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_LINK_UP; return ERR_OK; }
static void eth_rx() {
    char b[2048]; ssize_t n;
    while ((n = recv(g_fd, b, sizeof b, 0)) >= 0) {
        pbuf* p = pbuf_alloc(PBUF_RAW, u16_t(n), PBUF_RAM);
        pbuf_take(p, b, u16_t(n));
        if (g_eth.input(p, &g_eth) != ERR_OK) pbuf_free(p);
    }
}
// esp_netif takes netif->state of whatever interface changes for its own object: it must see none but Ethernet's.
static void watch(netif* n, netif_nsc_reason_t why, const netif_ext_callback_args_t*) {
    if (n != &g_eth && n->state && why != LWIP_NSC_NETIF_ADDED && why != LWIP_NSC_NETIF_REMOVED) { g_bad_state++; fprintf(stderr, "state seen, reason %x\n", unsigned(why)); }
}

static void web() {   // the hub's web server: one line back to whoever connects
    netconn* l = netconn_new(NETCONN_TCP); netconn_bind(l, nullptr, 80); netconn_listen(l);
    for (netconn* c; netconn_accept(l, &c) == ERR_OK; netconn_delete(c)) { netconn_write(c, "hello from the hub", 18, NETCONN_COPY); netconn_close(c); }
}
static std::string dial(const std::string& ip, int port) {
    ip_addr_t a; ipaddr_aton(ip.c_str(), &a);
    netconn* c = netconn_new(NETCONN_TCP); netconn_set_nonblocking(c, 1);
    err_t e = netconn_connect(c, &a, u16_t(port));
    usleep(600000); netconn_delete(c);
    return std::to_string(e);
}

int main(int, char** v) {
    g_fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in me{}, to{}; me.sin_family = to.sin_family = AF_INET; me.sin_addr.s_addr = to.sin_addr.s_addr = inet_addr("127.0.0.1"); to.sin_port = PP_HTONS(atoi(v[1]));
    bind(g_fd, reinterpret_cast<sockaddr*>(&me), sizeof me); connect(g_fd, reinterpret_cast<sockaddr*>(&to), sizeof to); send(g_fd, "", 0, 0);
    tcpip_init([](void*) { g_tcpip = std::this_thread::get_id(); }, nullptr);
    static netif_ext_callback_t cb;
    esp_netif_tcpip_exec([](void*) {
        ip4_addr_t ip, mask, gw; IP4_ADDR(&ip, 192, 168, 7, 10); IP4_ADDR(&mask, 255, 255, 255, 0); IP4_ADDR(&gw, 192, 168, 7, 1);
        netif_add_ext_callback(&cb, watch);
        netif_add(&g_eth, &ip, &mask, &gw, nullptr, eth_init, tcpip_input); netif_set_default(&g_eth); netif_set_up(&g_eth); return ESP_OK; }, nullptr);
    std::thread(eth_rx).detach(); std::thread(web).detach();
    std::cout << (wireguard_vpn_start() ? "started" : "not started") << std::endl;
    for (std::string line; std::getline(std::cin, line);) {
        std::string cmd = line.substr(0, line.find(' ')), arg = line.size() > cmd.size() ? line.substr(cmd.size() + 1) : "";
        if (cmd == "set") {
            for (char& c : arg) if (c == '|') c = '\n';
            const char* e = wireguard_vpn_set(arg.data(), arg.size()); std::cout << (e ? e : "ok") << std::endl;
        } else if (cmd == "status") {
            WgStatus s = wireguard_vpn_status(); std::cout << s.state << ' ' << s.address << ' ' << s.host << ' ' << s.port << std::endl;
        } else if (cmd == "remove") { std::cout << wireguard_vpn_remove() << std::endl;
        } else if (cmd == "dial") { std::cout << dial(arg.substr(0, arg.find(' ')), atoi(arg.c_str() + arg.find(' '))) << std::endl;
        } else if (cmd == "cable") {
            static bool up; up = arg == "in";
            esp_netif_tcpip_exec([](void*) { up ? netif_set_link_up(&g_eth) : netif_set_link_down(&g_eth); return ESP_OK; }, nullptr); std::cout << "ok" << std::endl;
        } else if (cmd == "bad") { std::cout << g_bad_state << std::endl;
        } else if (cmd == "saved") { std::lock_guard l(g_m); std::cout << g_nvs.count("zhac_vpnconf") << ' ' << g_nvs.count("ml_wgts_floor") << std::endl; }
    }
    fflush(nullptr); _exit(0);
}
