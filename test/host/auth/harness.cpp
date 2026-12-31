// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Turning sign-in on must sign out every WebSocket that was let in while it was off (review F02):
// those sockets never showed a token, and the dispatcher trusts the per-socket flag.
// Wrong WebSocket tokens lock out the peer that sent them, not every new login (review F31).
// Review 2026-10-24: sign-in bodies must be sent as JSON (HS-05); a locked-out peer cannot be freed by
// cycling source addresses, IPv6 peers count per /64, wrong passwords share one hub-wide budget, and a
// lockout answers 429 (HS-06); the serial console shows the full token only while no password is set
// or after a password lockout asked for it, and the first claim gets a fresh token (HS-07).
// R7 link-button pairing: a client asks (POST /api/auth/pair), the owner holds the hub's button 3 to 10 s, and
// the client that asked collects the API token once (GET /api/auth/pair/<id>); the routes are public, so they
// answer only the hub's own page, share the lockout, and never put the token or the id in a log.
#include "auth.h"

#include <arpa/inet.h>
#include <cstdarg>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

// ── fakes ───────────────────────────────────────────────────────────────────
static std::map<std::string, std::string> g_nvs;   // "key" -> bytes (one namespace is enough here)
static std::string g_ws_token;                     // what ws_server would compare against
static bool        g_ws_socket_authed = false;     // one open browser socket
static int64_t     g_now_us = 1000000;
static uint32_t    g_setup_left = 0;               // the first-claim window
static std::string g_serial;                       // what auth.cpp printed on the console
static std::string g_log;                          // every ESP_LOG line, "<level> <tag>: <text>"
static int         g_signed_in = 0;   // net_addr_signed_in calls
void net_addr_signed_in(int) { g_signed_in++; }
static bool        g_button = true;                // pair_button_present(): the board has a button
static int         g_watch_on = 0, g_watch_off = 0, g_watch_failed = 0;   // pair_button_watch calls
static bool        g_watch_fail = false;           // the pin or its timer will not start
static size_t      g_last_fill_len = 0;

int64_t esp_timer_get_time() { return g_now_us; }
void host_log(const char* level, const char* tag, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_log += std::string(level) + " " + tag + ": " + buf + "\n";
}
bool pair_button_present() { return g_button; }
bool pair_button_watch(bool on) {
    if (on && g_watch_fail) { g_watch_failed++; return false; }
    (on ? g_watch_on : g_watch_off)++;
    return true;
}
void esp_fill_random(void* buf, size_t len) {
    static uint64_t x = 88172645463325252ull;   // xorshift64: a counter byte would repeat every 16 draws
    g_last_fill_len = len;
    for (size_t i = 0; i < len; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        static_cast<uint8_t*>(buf)[i] = static_cast<uint8_t>(x >> 32);
    }
}
// Mutexes that are told apart (auth_init makes the lockout's first, the pairing slot's second), and a hook that
// runs when one is given back: a test uses it to put another task's step in at exactly that point.
static std::vector<SemaphoreHandle_t> g_mutexes;
static std::function<void(SemaphoreHandle_t)> g_on_give;
SemaphoreHandle_t xSemaphoreCreateMutex() {
    static int m[8];
    g_mutexes.push_back(&m[g_mutexes.size() % 8]);
    return g_mutexes.back();
}
int xSemaphoreTake(SemaphoreHandle_t, int) { return pdTRUE; }
int xSemaphoreGive(SemaphoreHandle_t h) {
    if (g_on_give) { auto f = g_on_give; f(h); }
    return pdTRUE;
}

esp_err_t nvs_open(const char*, nvs_open_mode_t, nvs_handle_t* out) { *out = 1; return ESP_OK; }
esp_err_t nvs_get_u8(nvs_handle_t, const char* k, uint8_t* out) {
    auto it = g_nvs.find(k); if (it == g_nvs.end()) return ESP_FAIL;
    *out = static_cast<uint8_t>(it->second[0]); return ESP_OK;
}
static bool g_nvs_fail = false;   // NVS full or worn: every write fails (review 2026-12-16 R06)
esp_err_t nvs_set_u8(nvs_handle_t, const char* k, uint8_t v) {
    if (g_nvs_fail) return ESP_FAIL;
    g_nvs[k] = std::string(1, char(v)); return ESP_OK;
}
esp_err_t nvs_get_str(nvs_handle_t, const char* k, char* out, size_t* len) {
    auto it = g_nvs.find(k); if (it == g_nvs.end() || it->second.size() + 1 > *len) return ESP_FAIL;
    memcpy(out, it->second.c_str(), it->second.size() + 1); return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t, const char* k, const char* v) { g_nvs[k] = v; return ESP_OK; }
esp_err_t nvs_get_blob(nvs_handle_t, const char* k, void* out, size_t* len) {
    auto it = g_nvs.find(k); if (it == g_nvs.end() || it->second.size() > *len) return ESP_FAIL;
    memcpy(out, it->second.data(), it->second.size()); *len = it->second.size(); return ESP_OK;
}
static int g_steps_left = -1;     // >= 0: after so many blob writes and erases the store takes no more (or the power went)
static bool step() { return g_steps_left < 0 || (g_steps_left > 0 && g_steps_left--); }
esp_err_t nvs_set_blob(nvs_handle_t, const char* k, const void* v, size_t len) {
    if (!step()) return ESP_FAIL;
    g_nvs[k] = std::string(static_cast<const char*>(v), len); return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t, const char* k) {
    if (!step()) return ESP_FAIL;
    return g_nvs.erase(k) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_commit(nvs_handle_t) { return ESP_OK; }
void nvs_close(nvs_handle_t) {}

psa_status_t psa_crypto_init() { return PSA_SUCCESS; }
// FNV-1a spread over 32 bytes: a stand-in that tells passwords apart, not SHA-256.
psa_status_t psa_hash_compute(int, const uint8_t* in, size_t n, uint8_t* out, size_t cap, size_t* olen) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= in[i]; h *= 1099511628211ull; }
    for (size_t i = 0; i < 32 && i < cap; i++) { h ^= i; h *= 1099511628211ull; out[i] = uint8_t(h >> 56); }
    *olen = 32;
    return PSA_SUCCESS;
}

// One request at a time: its headers and body, and what the handler answered.
static std::map<std::string, std::string> g_hdr;
static std::map<std::string, std::string> g_resp_hdr;   // what the handler set, by name
static int g_resp_hdr_dups = 0;                         // a header set twice on one response
static std::string g_body, g_status, g_resp, g_retry_after;
static std::map<std::string, httpd_uri_t> g_routes;

int httpd_req_to_sockfd(httpd_req_t* r) { return r->fd; }
// Socket fd -> peer, as getpeername() would report it (linked with --wrap=getpeername):
//   fd < 1000          IPv4 10.0.0.<fd>
//   1000 <= fd < 2000  IPv6 2001:db8:0:<(fd-1000)/10>::<fd%10 + 1>, so ten fds share each /64
//   2000 <= fd         IPv4-mapped ::ffff:10.0.0.<fd-2000> on a dual-stack socket
extern "C" int __wrap_getpeername(int fd, struct sockaddr* sa, socklen_t* len) {
    struct sockaddr_in6 s6{};
    struct sockaddr_in  s4{};
    const void* src = &s4;
    size_t n = sizeof(s4);
    if (fd < 1000) {
        s4.sin_family = AF_INET;
        s4.sin_addr.s_addr = htonl(0x0A000000u + static_cast<uint32_t>(fd));
    } else {
        s6.sin6_family = AF_INET6;
        uint8_t* a = s6.sin6_addr.s6_addr;
        if (fd < 2000) {
            a[0] = 0x20; a[1] = 0x01; a[2] = 0x0d; a[3] = 0xb8;
            a[7] = static_cast<uint8_t>((fd - 1000) / 10);
            a[15] = static_cast<uint8_t>(fd % 10 + 1);
        } else {
            a[10] = a[11] = 0xff;
            a[12] = 10; a[15] = static_cast<uint8_t>(fd - 2000);
        }
        src = &s6;
        n = sizeof(s6);
    }
    std::memcpy(sa, src, n < *len ? n : *len);   // a short buffer truncates, as the real call does
    *len = static_cast<socklen_t>(n);
    return 0;
}
size_t httpd_req_get_hdr_value_len(httpd_req_t*, const char* f) {
    auto it = g_hdr.find(f); return it == g_hdr.end() ? 0 : it->second.size();
}
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t*, const char* f, char* val, size_t len) {
    auto it = g_hdr.find(f); if (it == g_hdr.end() || !len) return ESP_FAIL;
    std::snprintf(val, len, "%s", it->second.c_str()); return ESP_OK;
}
esp_err_t httpd_resp_set_status(httpd_req_t*, const char* s) { g_status = s; return ESP_OK; }
esp_err_t httpd_resp_set_type(httpd_req_t*, const char*) { return ESP_OK; }
esp_err_t httpd_resp_set_hdr(httpd_req_t*, const char* f, const char* v) {
    if (!std::strcmp(f, "Retry-After")) g_retry_after = v;
    if (g_resp_hdr.count(f)) g_resp_hdr_dups++;
    g_resp_hdr[f] = v;
    return ESP_OK;
}
esp_err_t httpd_resp_sendstr(httpd_req_t*, const char* s) { g_resp = s; return ESP_OK; }
int httpd_req_recv(httpd_req_t*, char* buf, size_t len) {
    const size_t n = g_body.size() < len ? g_body.size() : len;
    std::memcpy(buf, g_body.data(), n);
    g_body.erase(0, n);
    return static_cast<int>(n);
}
esp_err_t httpd_register_uri_handler(httpd_handle_t, const httpd_uri_t* u) { g_routes[u->uri] = *u; return ESP_OK; }

void ws_server_set_api_token(const char* t) { g_ws_token = t ? t : ""; }
void ws_server_fd_deauth_all() { g_ws_socket_authed = false; }
void ws_server_close_unauthed() {}
const char* net_discovery_hostname() { return "zhac"; }
uint32_t zap_setup_secs_left() { return g_setup_left; }

extern "C" int __wrap_printf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_serial += buf;
    return n;
}

// POST `body` to `uri` from peer `fd`, the way the hub's own page would; returns the HTTP status.
static std::string post(const char* uri, int fd, const std::string& body,
                        const char* type = "application/json", const std::string& key = "",
                        const char* origin = "http://192.168.1.5", const char* host = "192.168.1.5") {
    g_hdr = {{"Host", host}, {"Origin", origin}};
    if (type) g_hdr["Content-Type"] = type;
    if (!key.empty()) g_hdr["X-Api-Key"] = key;
    g_body = body;
    g_status = "200 OK";
    g_resp.clear();
    g_retry_after.clear();
    g_resp_hdr.clear();
    g_resp_hdr_dups = 0;
    const httpd_uri_t& u = g_routes.at(uri);
    httpd_req_t r{body.size(), u.user_ctx, fd};
    u.handler(&r);
    return g_status;
}
// GET `path` (the route's pattern is path minus the id) from peer `fd`, as the hub's own page would.
static std::string get(const std::string& path, int fd, const char* origin = "http://192.168.1.5",
                       const char* host = "192.168.1.5") {
    g_hdr = {{"Host", host}, {"Origin", origin}};
    g_body.clear();
    g_status = "200 OK";
    g_resp.clear();
    g_retry_after.clear();
    g_resp_hdr.clear();
    g_resp_hdr_dups = 0;
    const httpd_uri_t& u = g_routes.at("/api/auth/pair/*");
    httpd_req_t r{0, u.user_ctx, fd};
    std::snprintf(r.uri, sizeof(r.uri), "%s", path.c_str());
    u.handler(&r);
    return g_status;
}
static std::string login(int fd, const char* pw) {
    return post("/api/auth/login", fd, std::string("{\"password\":\"") + pw + "\"}");
}
static std::string resp_token() {   // the token in the last {"ok":true,"token":"..."} answer
    const size_t at = g_resp.find("\"token\":\"");
    return at == std::string::npos ? "" : g_resp.substr(at + 9, 32);
}
static std::string boot() {          // a reboot: auth_init again, returning what it printed
    g_serial.clear();
    auth_init();
    return g_serial;
}
static std::string current_token() { return g_nvs["token"]; }

// ── checks ──────────────────────────────────────────────────────────────────
static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::fprintf(stdout, "%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

int main() {
    const char* kWrong = "00000000000000000000000000000000";
    auth_init();                                  // nothing stored, default off
    auth_register(nullptr);
    expect("the first token is this version's", !auth_token_old());
    expect("sign-in starts off", !auth_enabled());
    expect("no token installed while off", g_ws_token.empty());

    g_ws_socket_authed = true;                    // a browser that connected while sign-in was off
    auth_set_enabled(true);
    expect("turning sign-in on installs the token", g_ws_token.size() == 32);
    expect("turning sign-in on signs that socket out", !g_ws_socket_authed);
    expect("a wrong token is still refused", !auth_check_token(kWrong, 5));

    g_ws_socket_authed = true;                    // it signed in with the token
    auth_set_enabled(true);                       // saving "on" again is no transition
    expect("saving on again keeps signed-in sockets", g_ws_socket_authed);

    // One peer guessing must not lock out another peer's valid login.
    std::string good = g_ws_token;
    for (int i = 0; i < 6; i++) auth_check_token(kWrong, 7);
    expect("the guessing peer is locked out", !auth_check_token(good.c_str(), 7));
    expect("another peer still signs in", auth_check_token(good.c_str(), 8));

    auth_set_enabled(false);
    expect("turning sign-in off removes the token", g_ws_token.empty());

    // ── first claim (HS-05, HS-07) ──
    auth_set_enabled(true);
    std::string out = boot();
    expect("no password yet: the console shows the token", out.find(current_token()) != std::string::npos);
    g_setup_left = 600;
    const std::string boot_token = current_token();
    expect("set-up refuses a body that is not JSON",
           post("/api/auth/setup", 9, "{\"password\":\"hunter2hunter2\"}", "text/plain") ==
               "415 Unsupported Media Type");
    expect("  and sets no password", !auth_password_is_set());
    expect("set-up as JSON sets the password",
           post("/api/auth/setup", 9, "{\"password\":\"hunter2hunter2\"}") == "200 OK" && auth_password_is_set());
    expect("  and answers with a fresh token, not the one the console showed",
           resp_token().size() == 32 && resp_token() != boot_token && resp_token() == current_token());
    expect("  which the WebSocket server now expects", g_ws_token == current_token());
    expect("the console's token no longer signs in", !auth_check_token(boot_token.c_str(), 9));
    g_setup_left = 0;

    // A token from a version whose random numbers could be guessed has no mark; the page asks for a new one.
    g_nvs.erase("token_new");
    boot();
    expect("a token stored by an older version is reported", auth_token_old());
    {
        char made[33];
        auth_rotate_token(made, sizeof(made));
    }
    expect("  and a new one is not", !auth_token_old());
    boot();
    expect("  nor after a restart", !auth_token_old());
    g_random_ok = false;
    {
        char made[33];
        auth_rotate_token(made, sizeof(made));
    }
    expect("one made without good random numbers is reported", auth_token_old());
    g_random_ok = true;
    boot();
    expect("  also after a restart", auth_token_old());
    {
        char made[33];
        auth_rotate_token(made, sizeof(made));
    }

    out = boot();
    good = current_token();
    expect("password set: the console hides the token",
           out.find(good) == std::string::npos && out.find("(hidden)") != std::string::npos);
    expect("the password signs in", login(10, "hunter2hunter2") == "200 OK" && resp_token() == good);
    expect("login refuses a body that is not JSON",
           post("/api/auth/login", 10, "{\"password\":\"hunter2hunter2\"}", "text/plain") ==
               "415 Unsupported Media Type");

    // ── who gets the full /api/status (HS-08) ──
    auto status_req = [](int fd, const std::string& key) {
        g_hdr = {{"Host", "192.168.1.5"}};
        if (!key.empty()) g_hdr["X-Api-Key"] = key;
        httpd_req_t r{0, nullptr, fd};
        return auth_request_signed_in(&r);
    };
    bool none_ok = true;
    for (int i = 0; i < 10; i++) none_ok = none_ok && !status_req(13, "");
    expect("sign-in on: a status request without a key is not signed in", none_ok);
    expect("  and asking without a key is no guess: the peer is not locked out", status_req(13, good));
    expect("  a wrong key is not signed in", !status_req(14, kWrong));
    expect("  the token is", status_req(14, good));

    // ── every answer: no MIME sniffing, no Referer (HS-14) ──
    auto sec = [] {
        return g_resp_hdr["X-Content-Type-Options"] == "nosniff" && g_resp_hdr["Referrer-Policy"] == "no-referrer" &&
               g_resp_hdr_dups == 0;
    };
    login(10, "hunter2hunter2");
    expect("a login answer says nosniff and no-referrer, once", sec());
    post("/api/auth/setup", 11, "{\"password\":\"another-one-1\"}");
    expect("  a refused set-up too", g_status != "200 OK" && sec());
    g_signed_in = 0;
    expect("  a gated route's 401 too", post("/api/auth/password", 12, "{}") == "401 Unauthorized" && sec());
    expect("  and nobody signed in there", g_signed_in == 0);
    post("/api/auth/password", 13, "{}", "application/json", g_ws_token);
    expect("  the right key counts as opened on the hub's address", g_signed_in == 1);
    expect("  and its answer once signed in",
           post("/api/auth/password", 12, "{\"x\":1}", "application/json", good) == "400 Bad Request" && sec());

    // ── lockout answers (HS-06) and the token on the console (HS-07) ──
    for (int i = 0; i < 5; i++) login(30, "wrong-password");
    expect("a locked-out peer gets 429, not 401", login(30, "hunter2hunter2") == "429 Too Many Requests");
    expect("  with Retry-After", g_retry_after == "60");
    expect("  a route that needs the token answers it 429 too, even to the right token",
           post("/api/auth/password", 30, "{\"x\":1}", "application/json", good) == "429 Too Many Requests");
    expect("    with Retry-After and login's body",
           g_retry_after == "60" && g_resp == "{\"error\":\"too_many_attempts\"}");
    out = boot();
    expect("after a password lockout the next boot shows the token", out.find(good) != std::string::npos);
    out = boot();
    expect("  that boot only", out.find(good) == std::string::npos);

    // ── addresses (HS-06) ──
    g_now_us += 61 * 1000000LL;                   // every earlier failure leaves the window
    for (int i = 0; i < 5; i++) auth_check_token(kWrong, 40);
    for (int fd = 41; fd <= 48; fd++) {           // more peers than buckets, each one newer
        g_now_us += 1000;
        auth_check_token(kWrong, fd);
    }
    expect("other peers' failures do not free a locked-out peer", !auth_check_token(good.c_str(), 40));
    expect("a full table does not refuse a new peer's valid token", auth_check_token(good.c_str(), 49));
    expect("  nor a new peer's right password", login(50, "hunter2hunter2") == "200 OK");

    g_now_us += 61 * 1000000LL;
    for (int fd = 1000; fd < 1005; fd++) auth_check_token(kWrong, fd);   // one /64, five addresses
    expect("an IPv6 /64 is one peer", !auth_check_token(good.c_str(), 1005));
    expect("  another /64 is not locked", auth_check_token(good.c_str(), 1010));
    for (int i = 0; i < 5; i++) auth_check_token(kWrong, 2051);   // ::ffff:10.0.0.51
    expect("an IPv4-mapped peer counts as its IPv4 address", !auth_check_token(good.c_str(), 51));

    g_now_us += 61 * 1000000LL;
    for (int fd = 60; fd < 65; fd++)
        for (int i = 0; i < 4; i++) login(fd, "wrong-password");   // 20 wrong, no peer locked
    expect("twenty wrong passwords a minute lock the password hub-wide",
           login(65, "hunter2hunter2") == "429 Too Many Requests");
    expect("  but not the token", auth_check_token(good.c_str(), 65));
    g_now_us += 61 * 1000000LL;
    expect("  for a minute", login(65, "hunter2hunter2") == "200 OK");

    // ── the sign-in switch when NVS cannot save it (review 2026-12-16 R06) ──
    expect("saving sign-in off reports success", auth_set_enabled(false));
    g_nvs_fail = true;
    expect("turning sign-in on while NVS fails reports the failure", !auth_set_enabled(true));
    expect("  and applies at once all the same", auth_enabled());
    g_nvs_fail = false;
    boot();
    expect("  a reboot brings the saved off back: the owner was told it would", !auth_enabled());


    // ── a password change the store takes only a part of (it is full, or the power goes): after the restart the hub
    //    takes a password, the new one if the page was told so, else the old one. Never none ──
    auth_set_enabled(true);
    auto change = [&](const std::string& from, const std::string& to) {
        g_now_us += 61 * 1000000LL;   // the wrong passwords of the turn before are forgiven
        return post("/api/auth/password", 66, "{\"current\":\"" + from + "\",\"new\":\"" + to + "\"}", "application/json", current_token());
    };
    // A hub from before the one record: its password is in two, and the first change is where it moves over.
    std::map<std::string, std::string> before = g_nvs;
    if (before.count("pw")) {
        before["pw_salt"] = before["pw"].substr(0, 16);
        before["pw_hash"] = before["pw"].substr(16);
        before.erase("pw");
    }
    for (const bool moved : {false, true}) {
        for (int steps = 0; steps <= 5; steps++) {
            g_nvs = before;
            boot();
            std::string from = "hunter2hunter2";
            expect("the password stored in two records still signs in", login(66, from.c_str()) == "200 OK");
            if (moved) {
                expect("  a change", change(from, "second-password") == "200 OK");
                from = "second-password";
            }
            g_steps_left = steps;
            const bool said_ok = change(from, "third-password") == "200 OK";
            expect("  before the restart the hub takes the one it says it has",
                   login(67, said_ok ? "third-password" : from.c_str()) == "200 OK");
            g_steps_left = -1;
            const std::map<std::string, std::string> stored = g_nvs;
            boot();
            g_now_us += 61 * 1000000LL;
            const bool now_new = login(68, "third-password") == "200 OK", now_old = login(68, from.c_str()) == "200 OK";
            expect("  and after it too", said_ok ? now_new && !now_old : !now_new && now_old);
            if (steps == 5) expect("  a store with room takes the change", said_ok);
            // What the change left out for firmware from before the one record, a restart writes, however often it is cut
            // off too: a hub that goes back must not stand there with no password.
            const std::string is = now_new ? "third-password" : from;
            for (int cut = 0; cut <= 3; cut++) {
                g_nvs = stored;
                g_steps_left = cut;
                boot();
                g_steps_left = -1;
                g_now_us += 61 * 1000000LL;
                expect("  a restart cut off too: the same password", login(68, is.c_str()) == "200 OK");
                boot();
                g_nvs.erase("pw");
                boot();
                expect("  firmware from before the one record finds the same password", login(68, is.c_str()) == "200 OK");
            }
        }
    }
    // Older firmware changes the password in the two records only. Back on this one, that is the password.
    boot();
    const std::string salt3 = g_nvs["pw_salt"], hash3 = g_nvs["pw_hash"];
    expect("one more change", change("third-password", "fourth-password") == "200 OK");
    g_nvs["pw_salt"] = salt3;
    g_nvs["pw_hash"] = hash3;
    boot();
    expect("  a password changed by older firmware since is the one that counts",
           login(69, "third-password") == "200 OK" && login(69, "fourth-password") != "200 OK");
    g_nvs = before;
    boot();

    // ── link-button pairing (R7) ──
    // A request lasts a minute and the failures of the tests above have long left their window.
    g_now_us += 61 * 1000000LL;
    auth_set_enabled(true);
    g_log.clear();
    g_serial.clear();
    const std::string tok = current_token();
    std::vector<std::string> seen_ids;                 // every request id handed out: none may reach a log
    std::vector<std::string> tokens = {tok};           // every token the hub had: none may reach a log
    auto rid = [] {
        const size_t at = g_resp.find("\"request_id\":\"");
        return at == std::string::npos ? std::string() : g_resp.substr(at + 14, 32);
    };
    auto hex32 = [](const std::string& s) {
        if (s.size() != 32) return false;
        for (char c : s) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        return true;
    };
    auto sample = [](bool pressed) { g_now_us += 50 * 1000; return auth_pair_tick(pressed); };   // the 50 ms timer
    auto hold = [&](int ms) {                          // press for `ms`, release; the release's answer
        for (int t = 0; t < ms; t += 50) sample(true);
        return sample(false);
    };
    auto open_request = [&](int fd, bool button_up = true) {   // a client asks; the timer's first sample follows
        post("/api/auth/pair", fd, "{}");
        const std::string id = rid();
        seen_ids.push_back(id);
        if (button_up && !id.empty()) sample(false);
        return id;
    };
    const std::string kPoll = "/api/auth/pair/";

    // pair_post_needs_json_and_hub_page_origin: a web page of another site, a rebinding name, or a non-JSON post
    expect("pair: a foreign Origin gets 403 cross_site and starts nothing",
           post("/api/auth/pair", 70, "{}", "application/json", "", "http://evil.example") == "403 Forbidden" &&
           g_resp == "{\"error\":\"cross_site\"}" && g_watch_on == 0);
    expect("  a Host that is not the hub's too, sign-in on",
           post("/api/auth/pair", 70, "{}", "application/json", "", "http://rebind.example", "rebind.example") ==
               "403 Forbidden" && g_watch_on == 0);
    expect("  text/plain is refused 415",
           post("/api/auth/pair", 70, "{}", "text/plain") == "415 Unsupported Media Type" && g_watch_on == 0);
    expect("  a JSON post with no body is refused 400", post("/api/auth/pair", 70, "") == "400 Bad Request");
    expect("  the poll of a foreign page gets 403 too",
           get(kPoll + "0123456789abcdef0123456789abcdef", 70, "http://evil.example") == "403 Forbidden" &&
           g_resp == "{\"error\":\"cross_site\"}");
    expect("  and that answer has the security headers", sec());

    // pair_with_sign_in_off_answers_auth_false
    auth_set_enabled(false);
    expect("pair: with sign-in off the answer is auth:false and nothing starts",
           post("/api/auth/pair", 70, "{}") == "200 OK" && g_resp == "{\"ok\":true,\"auth\":false}" && g_watch_on == 0);
    auth_set_enabled(true);

    // pair_without_button_answers_501
    g_button = false;
    bool all501 = true;
    for (int i = 0; i < 7; i++)
        all501 = all501 && post("/api/auth/pair", 70, "{}") == "501 Not Implemented" && g_resp == "{\"error\":\"no_button\"}";
    expect("pair: a hub without a button answers 501 no_button, and starts nothing", all501 && g_watch_on == 0);
    expect("  asking it is no failure: the peer is never locked out", post("/api/auth/pair", 70, "{}") == "501 Not Implemented");
    g_button = true;

    // the whole way: ask, wait, hold, collect
    const std::string id1 = open_request(71);
    expect("pair: a request answers 200 with a 32-hex id and 60 s", hex32(id1) &&
           g_status == "200 OK" && g_resp == "{\"request_id\":\"" + id1 + "\",\"expires_in\":60}");
    expect("  the id is 16 bytes from the random generator", g_last_fill_len == 16);
    expect("  and the button is watched", g_watch_on == 1);
    expect("  the log names the peer and what to do",
           g_log.find("pairing requested from 10.0.0.71: hold the hub button 3-10 s within 60 s") != std::string::npos);
    expect("  the poll says pending, with a query string too",
           get(kPoll + id1, 71) == "200 OK" && g_resp == "{\"status\":\"pending\"}" && sec() &&
           get(kPoll + id1 + "?t=1", 71) == "200 OK" && g_resp == "{\"status\":\"pending\"}");

    // pair_poll_other_peer_404, pair_poll_wrong_id_404_and_lockout
    expect("pair_poll_other_peer_404: another peer with the right id gets 404",
           get(kPoll + id1, 72) == "404 Not Found" && g_resp == "{\"error\":\"unknown_request\"}");
    expect("  and a single wrong id too", get(kPoll + "00000000000000000000000000000000", 71) == "404 Not Found");
    expect("  the right id with something after it is no id either",
           get(kPoll + id1 + "0", 71) == "404 Not Found" && get(kPoll + id1 + "/", 71) == "404 Not Found");
    expect("  the asker still sees its request, and nothing was taken",
           get(kPoll + id1, 71) == "200 OK" && g_resp == "{\"status\":\"pending\"}");

    // a press that is too short or too long, then the right one
    hold(2000);
    expect("  a 2 s press does not approve", get(kPoll + id1, 71) == "200 OK" && g_resp == "{\"status\":\"pending\"}");
    for (int i = 0; i < 12 * 20; i++) sample(true);    // 12 s down
    sample(false);
    expect("  a 12 s press does not either", get(kPoll + id1, 71) == "200 OK" && g_resp == "{\"status\":\"pending\"}");
    expect("  the timer keeps sampling while the request waits", hold(100) == true);
    const int on_before = g_watch_on;
    expect("  the hold itself says the request is done", hold(4000) == false);
    expect("  the log says the button approved", g_log.find("pairing approved by the button") != std::string::npos);

    // pair_poll_pending_then_approved_gives_token_once
    expect("pair_poll_pending_then_approved_gives_token_once: another peer still gets nothing",
           get(kPoll + id1, 72) == "404 Not Found" && g_resp.find("token") == std::string::npos);
    expect("  the asker gets the API token", get(kPoll + id1, 71) == "200 OK" && resp_token() == tok &&
           g_resp == "{\"status\":\"approved\",\"token\":\"" + tok + "\"}");
    expect("  the log says it was handed over, to the peer",
           g_log.find("pairing approved: token handed to 10.0.0.71") != std::string::npos);
    expect("  the second poll gets 404", get(kPoll + id1, 71) == "404 Not Found" &&
           g_resp == "{\"error\":\"unknown_request\"}" && g_resp.find(tok) == std::string::npos);
    expect("  (the watch was started once and not again)", on_before == 1 && g_watch_on == 1);

    // a press with no request waiting changes nothing, and does not approve the next one
    expect("pair: a press with no request is ignored, the answer is 'not pending'", hold(5000) == false);
    expect("  sign-in is still on with the same token", auth_enabled() && current_token() == tok && g_ws_token == tok);
    const std::string id2 = open_request(73);
    expect("  a press that ended before the next request approves nothing",
           hex32(id2) && id2 != id1 && get(kPoll + id2, 73) == "200 OK" && g_resp == "{\"status\":\"pending\"}");
    expect("  the first id is dead for good", get(kPoll + id1, 73) == "404 Not Found");

    // pair_second_post_while_pending_409_then_429
    bool busy = true;
    for (int i = 0; i < 5; i++)
        busy = busy && post("/api/auth/pair", 77, "{}") == "409 Conflict" && g_resp == "{\"error\":\"pair_busy\"}";
    expect("pair_second_post_while_pending_409_then_429: a second ask while one waits is 409 pair_busy", busy);
    expect("  the sixth is locked out: 429 with Retry-After",
           post("/api/auth/pair", 77, "{}") == "429 Too Many Requests" && g_retry_after == "60");
    expect("  and so is its poll", get(kPoll + id2, 77) == "429 Too Many Requests");
    expect("  the waiting request is untouched, and no watch was started for the refused asks",
           get(kPoll + id2, 73) == "200 OK" && g_resp == "{\"status\":\"pending\"}" && g_watch_on == 2);
    expect("  even the asker itself is told 409 while it waits",
           post("/api/auth/pair", 73, "{}") == "409 Conflict" && g_resp == "{\"error\":\"pair_busy\"}");

    expect("pair: the second request's own hold approves it", hold(4000) == false && get(kPoll + id2, 73) == "200 OK" &&
           resp_token() == tok);
    expect("  and a second poll gets nothing", get(kPoll + id2, 73) == "404 Not Found");

    // pair_expired_after_60s: with the timer running, and with nobody sampling
    const std::string id3 = open_request(74);
    for (int i = 0; i < 59 * 20; i++) sample(false);
    expect("pair_expired_after_60s: still pending a second before the end",
           get(kPoll + id3, 74) == "200 OK" && g_resp == "{\"status\":\"pending\"}");
    bool pending = true;
    for (int i = 0; i < 2 * 20 && pending; i++) pending = sample(false);
    expect("  the timer is told it is done at the end", !pending);
    expect("  the log says it expired", g_log.find("pairing request expired") != std::string::npos);
    expect("  the poll says expired, with no token", get(kPoll + id3, 74) == "200 OK" &&
           g_resp == "{\"status\":\"expired\"}");
    expect("  a press after the end does not revive it", hold(4000) == false && get(kPoll + id3, 74) == "200 OK" &&
           g_resp == "{\"status\":\"expired\"}");
    const std::string id4 = open_request(74);
    g_now_us += 61 * 1000000LL;                         // nobody sampled: the timer was off
    expect("  a request nobody sampled expires on the poll", hex32(id4) && get(kPoll + id4, 74) == "200 OK" &&
           g_resp == "{\"status\":\"expired\"}");
    const std::string id5 = open_request(74, false);   // the button is down at the request
    expect("  and an expired one gives way to a new ask", hex32(id5) && id5 != id4 && g_status == "200 OK");

    // a button already down when the request arrives never approves (stuck low, or a finger on it)
    for (int i = 0; i < 8 * 20; i++) sample(true);
    sample(false);
    expect("pair_button_down_at_request: held through the request and released, still pending",
           get(kPoll + id5, 74) == "200 OK" && g_resp == "{\"status\":\"pending\"}");

    // pair_poll_wrong_id_404_and_lockout: malformed and wrong ids count as failures
    g_now_us += 61 * 1000000LL;                         // id5 lapses; the lockouts above clear
    const char* bad[] = {"0123456789abcdef0123456789abcde", "0123456789ABCDEF0123456789ABCDEF",
                         "0123456789abcdef0123456789abcdeg", "0123456789abcdef0123456789abcdef0", ""};
    bool all404 = true;
    for (int i = 0; i < 5; i++) all404 = all404 && get(kPoll + bad[i], 78) == "404 Not Found" &&
                                         g_resp == "{\"error\":\"unknown_request\"}";
    expect("pair_poll_wrong_id_404_and_lockout: a short, upper-case, non-hex, long or empty id is 404", all404);
    expect("  five of them lock the peer out", get(kPoll + "0123456789abcdef0123456789abcdef", 78) == "429 Too Many Requests");
    {   // the same peer as the asker: five wrong guesses lock it out, even when it holds a pending request
        g_now_us += 61 * 1000000LL;
        const std::string id6 = open_request(80);
        for (int i = 0; i < 5; i++) get(kPoll + "ffffffffffffffffffffffffffffffff", 80);
        expect("  a peer guessing ids is locked out of its own request", get(kPoll + id6, 80) == "429 Too Many Requests");
    }

    // the token changes or sign-in goes off between the approval and the pickup: nothing is handed out
    g_now_us += 61 * 1000000LL;
    {
        const std::string id7 = open_request(81);
        hold(4000);
        char fresh[33];
        auth_rotate_token(fresh, sizeof(fresh));
        tokens.push_back(fresh);
        expect("pair: a rotated token drops an approval that was not collected",
               get(kPoll + id7, 81) == "404 Not Found" && g_resp.find("token") == std::string::npos);
        const std::string id8 = open_request(81);
        hold(4000);
        auth_set_enabled(false);
        auth_set_enabled(true);
        expect("  and so does turning sign-in off", get(kPoll + id8, 81) == "404 Not Found");
        g_now_us += 61 * 1000000LL;
    }

    // Fix round 1. M5: the answers are not cached (the poll carries the token, the ask the id).
    g_now_us += 61 * 1000000LL;
    {
        auto no_store = [] { return g_resp_hdr["Cache-Control"] == "no-store" && g_resp_hdr_dups == 0; };
        const std::string idc = open_request(82);
        expect("pair: the ask is answered with Cache-Control: no-store, once", g_status == "200 OK" && no_store() && sec());
        get(kPoll + idc, 82);
        expect("  so is a pending poll", g_resp == "{\"status\":\"pending\"}" && no_store() && sec());
        hold(4000);
        get(kPoll + idc, 82);
        expect("  the approved one with the token", resp_token() == current_token() && no_store() && sec());
        get(kPoll + idc, 82);
        expect("  and a refusal", g_status == "404 Not Found" && no_store() && sec());
        post("/api/auth/pair", 82, "{}", "text/plain");
        expect("  and a refused ask", g_status == "415 Unsupported Media Type" && no_store());
    }

    // M2: a rotation that lands right after the pickup's read of the token (the other task takes the lock the
    // moment the poll gives it back) cannot change what that pickup was answered with: the approval and the token
    // it was made under stay together, and nothing after it gets the new one.
    g_now_us += 61 * 1000000LL;
    {
        const std::string idr = open_request(83);
        hold(4000);
        const std::string under = current_token();
        char rotated[33] = {};
        g_on_give = [&](SemaphoreHandle_t h) {
            if (h != g_mutexes[1]) return;               // the pairing slot's lock, not the lockout's
            g_on_give = nullptr;
            auth_rotate_token(rotated, sizeof(rotated)); // the relay's system.token.rotate, in between
        };
        get(kPoll + idr, 83);
        g_on_give = nullptr;
        tokens.push_back(rotated);
        expect("pair_pickup_vs_rotation: the rotation did run right after the pickup", rotated[0] && current_token() == rotated);
        expect("  the pickup holds the token it was approved under, whole", g_status == "200 OK" && resp_token() == under);
        expect("  the old token no longer signs in and the new one never went out",
               !auth_check_token(under.c_str(), 83) && g_resp.find(rotated) == std::string::npos);
        expect("  nobody can collect it twice", get(kPoll + idr, 83) == "404 Not Found");
    }

    // M8: a button that cannot be read leaves no request behind and says so.
    g_now_us += 61 * 1000000LL;
    {
        g_watch_fail = true;
        const int failed = g_watch_failed;
        const std::string idf = [&] { post("/api/auth/pair", 84, "{}"); return rid(); }();
        expect("pair: a button that will not start answers 500 button_failed, with no request id",
               g_status == "500 Internal Server Error" && g_resp == "{\"error\":\"button_failed\"}" && idf.empty() &&
               g_watch_failed == failed + 1);
        g_watch_fail = false;
        const std::string idg = open_request(84);
        expect("  and the slot was released: the next ask works at once", hex32(idg) && g_status == "200 OK");
        expect("  a poll of the lost ask finds nothing", get(kPoll + "0123456789abcdef0123456789abcdef", 84) == "404 Not Found");
    }

    // pair_logs_never_hold_the_token_or_id
    {
        bool clean = true;
        const std::string all = g_log + g_serial;
        for (const std::string& id : seen_ids) clean = clean && all.find(id) == std::string::npos;
        for (const std::string& t : tokens) clean = clean && all.find(t) == std::string::npos;
        clean = clean && all.find(current_token()) == std::string::npos;
        expect("pair_logs_never_hold_the_token_or_id: no id, no token in the log or on the console", clean);
        expect("  but the requests and approvals are there", g_log.find("pairing requested from") != std::string::npos &&
               g_log.find("pairing approved by the button") != std::string::npos);
        bool distinct = true;                            // a request id is never a token, nor another request's id
        for (size_t i = 0; i < seen_ids.size(); i++) {
            for (const std::string& t : tokens) distinct = distinct && seen_ids[i] != t;
            for (size_t j = i + 1; j < seen_ids.size(); j++) distinct = distinct && seen_ids[i] != seen_ids[j];
        }
        expect("  and no request id repeats or is the token", distinct && seen_ids.size() >= 8);
    }

    std::fprintf(stdout, g_fail ? "\n%d FAILURE(S)\n" : "\nauth OK\n", g_fail);
    return g_fail;
}
