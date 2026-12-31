// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The real main/panel_link.cpp and panel_core.cpp on ESP-IDF's own web server, over sockets on 127.0.0.1: see run.sh.
// Here are the panels (a small WebSocket client each), the settings page's requests, and the hub's neighbours as fakes.
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ArduinoJson.h"
#include "auth.h"
#include "device_cmd_json.h"
#include "device_shadow.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "event_bus.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "history.h"
#include "nvs.h"
#include "panel_core.h"
#include "panel_link.h"
#include "psa/crypto.h"
#include "zhc_adapter.h"
#include "zigbee_pool.h"

static int s_fail = 0;
static const auto s_t0 = std::chrono::steady_clock::now();
static double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - s_t0).count(); }
#define CHECK(c, m) do { if (c) printf("  ok:   %s  [%.1f s]\n", m, seconds()); else { s_fail++; printf("  FAIL: %s (line %d)  [%.1f s]\n", m, __LINE__, seconds()); } fflush(stdout); } while (0)

// ── FreeRTOS and esp_timer ──

static std::atomic<int64_t> s_shift{0};   // the tests move the clock on
extern "C" int64_t esp_timer_get_time() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() + s_shift;
}
struct fake_timer { void (*cb)(void*); void* arg; };
extern "C" esp_err_t esp_timer_create(const esp_timer_create_args_t* a, esp_timer_handle_t* out) { *out = new fake_timer{a->callback, a->arg}; return ESP_OK; }
static std::vector<std::unique_ptr<fake_timer>> s_timers;
static std::atomic<bool> s_quit{false};
static std::vector<std::thread> s_timer_tasks;
extern "C" esp_err_t esp_timer_start_periodic(esp_timer_handle_t t, uint64_t us) {
    s_timers.emplace_back(t);
    s_timer_tasks.emplace_back([t, us] { while (!s_quit) { std::this_thread::sleep_for(std::chrono::microseconds(us)); t->cb(t->arg); } });
    return ESP_OK;
}

struct Start { void (*fn)(void*); void* arg; };
extern "C" BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*fn)(void*), const char*, uint32_t, void* arg, UBaseType_t, TaskHandle_t* out, BaseType_t, UBaseType_t) {
    pthread_t t;
    auto* s = new Start{fn, arg};
    if (pthread_create(&t, nullptr, [](void* p) -> void* { Start s = *static_cast<Start*>(p); delete static_cast<Start*>(p); s.fn(s.arg); return nullptr; }, s)) return 0;
    pthread_detach(t);
    *out = reinterpret_cast<TaskHandle_t>(t);
    return pdPASS;
}
extern "C" void vTaskDeleteWithCaps(TaskHandle_t) {}   // httpd's last call: the thread returns
extern "C" void vTaskDelay(TickType_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
extern "C" TaskHandle_t xTaskGetCurrentTaskHandle() { return reinterpret_cast<TaskHandle_t>(pthread_self()); }
struct Sem {   // panel_link's mutex; in v6.1's server also a counting one, the free places for its control messages
    std::mutex m;
    std::condition_variable cv;
    unsigned n, max;
    bool mutex;
};
static thread_local bool t_locked = false;
extern "C" SemaphoreHandle_t xSemaphoreCreateMutex() { static Sem s{{}, {}, 1, 1, true}; return &s; }   // panel_link_init runs twice here
extern "C" SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t n) { return new Sem{{}, {}, n, max, false}; }
extern "C" void vSemaphoreDelete(SemaphoreHandle_t m) { delete static_cast<Sem*>(m); }
extern "C" BaseType_t xSemaphoreTake(SemaphoreHandle_t h, TickType_t ms) {
    Sem& s = *static_cast<Sem*>(h);
    std::unique_lock l(s.m);
    if (ms == portMAX_DELAY) s.cv.wait(l, [&] { return s.n > 0; });
    else if (!s.cv.wait_for(l, std::chrono::milliseconds(ms), [&] { return s.n > 0; })) return pdFALSE;
    s.n--;
    if (s.mutex) t_locked = true;
    return pdTRUE;
}
extern "C" BaseType_t xSemaphoreGive(SemaphoreHandle_t h) {
    Sem& s = *static_cast<Sem*>(h);
    std::lock_guard l(s.m);
    if (s.mutex) t_locked = false;
    if (s.n == s.max) return pdFALSE;
    s.n++;
    s.cv.notify_one();
    return pdTRUE;
}
static void unlocked(const char* what) { if (t_locked) { printf("  FAIL: %s under panel_link's lock\n", what); abort(); } }

// 13 bytes a start: v6.0's httpd_unregister_all_uri_handlers does not free the subprotocol's copy.
extern "C" const char* __lsan_default_suppressions() { return "leak:httpd_register_uri_handler\n"; }

// ── the hub's devices ──

struct Plug { std::string name; int state = 0; int power = 0; bool online = true; };   // power x100
static std::mutex s_dev_mutex;
static std::map<uint64_t, Plug> s_dev;
static std::vector<std::pair<uint64_t, std::string>> s_sets;
static uint64_t ieee(int i) { return 0xA4C1380000000000ULL + static_cast<uint64_t>(i); }
static std::string obj(int i, const char* key) { char b[64]; snprintf(b, sizeof b, "a4c13800000000%02x_%s", i, key); return b; }

bool zigbee_pool_snapshot(uint64_t a, ZapDevice* out) {
    unlocked("the pool");
    std::lock_guard l(s_dev_mutex);
    auto it = s_dev.find(a);
    if (it == s_dev.end()) return false;
    *out = ZapDevice{};
    out->ieee_addr = a;
    snprintf(out->friendly_name, sizeof out->friendly_name, "%s", it->second.name.c_str());
    return true;
}
bool zhac_adapter_resolve_labels(const char*, const char*, char* v, size_t vn, char* m, size_t mn, uint64_t) { snprintf(v, vn, "Acme"); snprintf(m, mn, "Plug"); return true; }
char* zhac_adapter_exposes_json(uint64_t, const char*, const char*, size_t*) {
    unlocked("the definitions");
    return strdup(R"([{"name":"state","type":"binary","access":7},{"name":"power","type":"numeric","access":1,"unit":"W"}])");
}
bool zhac_adapter_device_offline(uint64_t a) { std::lock_guard l(s_dev_mutex); auto it = s_dev.find(a); return it != s_dev.end() && !it->second.online; }
ShadowAttr* device_shadow_copy_attrs(uint64_t a, uint16_t* n) {
    unlocked("the shadow");
    std::lock_guard l(s_dev_mutex);
    auto it = s_dev.find(a);
    *n = 0;
    if (it == s_dev.end()) return nullptr;
    auto* out = static_cast<ShadowAttr*>(calloc(2, sizeof(ShadowAttr)));
    snprintf(out[0].key, sizeof out[0].key, "state");
    out[0].val_type = VAL_BOOL;
    out[0].int_val = it->second.state;
    snprintf(out[1].key, sizeof out[1].key, "power");
    out[1].val_type = VAL_FLOAT;
    out[1].int_val = it->second.power;
    *n = 2;
    return out;
}
bool device_shadow_text(uint64_t, const char*, const char*, ShadowText*) { return false; }
const char* device_cmd_result_str(DevCmdResult) { return "refused"; }
bool history_day(uint64_t, const char*, float out[144]) { for (int i = 0; i < 144; i++) out[i] = static_cast<float>(i); return true; }

static std::vector<std::pair<EventType, EventFilter>> s_filters;
static std::vector<std::pair<EventType, EventHandler>> s_handlers;
EventSubHandle event_bus_subscribe(EventType t, EventHandler h, EventFilter f, uint8_t) {
    if (f) s_filters.emplace_back(t, f); else s_handlers.emplace_back(t, h);
    return static_cast<EventSubHandle>(s_filters.size() + s_handlers.size());
}
static void event(EventType t, uint64_t a) {
    Event e{};
    e.type = t;
    memcpy(e.data, &a, sizeof a);
    for (auto& [k, f] : s_filters) if (k == t) f(e);
    for (auto& [k, h] : s_handlers) if (k == t) h(e);
}
static void report(int i, int state, int power) {
    { std::lock_guard l(s_dev_mutex); s_dev[ieee(i)].state = state; s_dev[ieee(i)].power = power; }
    event(EventType::ZCL_ATTR, ieee(i));
}
DevCmdResult device_cmd_set_json(uint64_t a, JsonVariantConst v, int32_t, char*, size_t) {
    unlocked("a command");
    std::string s;
    serializeJson(v, s);
    { std::lock_guard l(s_dev_mutex); s_sets.emplace_back(a, s); }
    return DEVCMD_OK;
}
static std::string last_set() { std::lock_guard l(s_dev_mutex); return s_sets.empty() ? "" : s_sets.back().second; }

void auth_new_token(char out[33]) { static std::atomic<unsigned> n{0}; snprintf(out, 33, "%08x%08x%08x%08x", rand(), rand(), rand(), ++n); }
esp_err_t auth_register_uri(httpd_handle_t hd, const httpd_uri_t* u) { return httpd_register_uri_handler(hd, u); }

// ── sockets ──

static constexpr int kPanelPort = 8090, kPagePort = 18090;
static int dial(int port, int rcvbuf = 0) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (rcvbuf) setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<uint16_t>(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a)) { close(fd); return -1; }
    const int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    return fd;
}
// The hub's end of `fd`, which is in this process too, gets a send buffer as small as a board's.
static void small_send_buffer(int fd) {
    sockaddr_in me{}, peer{};
    socklen_t n = sizeof me;
    getsockname(fd, reinterpret_cast<sockaddr*>(&me), &n);
    for (int i = 3; i < 1024; i++) {
        n = sizeof peer;
        if (getpeername(i, reinterpret_cast<sockaddr*>(&peer), &n) || peer.sin_port != me.sin_port) continue;
        const int size = 1;   // the least there is
        setsockopt(i, SOL_SOCKET, SO_SNDBUF, &size, sizeof size);
    }
}
static bool write_all(int fd, const std::string& s) {
    for (size_t at = 0; at < s.size();) {
        const ssize_t r = send(fd, s.data() + at, s.size() - at, MSG_NOSIGNAL);
        if (r <= 0) return false;
        at += static_cast<size_t>(r);
    }
    return true;
}
// More bytes into `buf`: 1, or 0 when the time is up, -1 when the other end closed.
static int more(int fd, std::string& buf, int ms) {
    pollfd p{fd, POLLIN, 0};
    if (poll(&p, 1, ms) <= 0) return 0;
    char b[8192];
    const ssize_t r = recv(fd, b, sizeof b, 0);
    if (r <= 0) return -1;
    buf.append(b, static_cast<size_t>(r));
    return 1;
}

static int s_status;   // of the last page request
static JsonDocument page(const char* method, const std::string& body = "") {
    const int fd = dial(kPagePort);
    write_all(fd, std::string(method) + " /api/panels HTTP/1.1\r\nHost: hub\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
    std::string in;
    size_t head = std::string::npos, want = 0;
    while (true) {
        if (head == std::string::npos && (head = in.find("\r\n\r\n")) != std::string::npos) {
            const size_t c = in.find("Content-Length: ");
            want = head + 4 + (c < head ? strtoul(in.c_str() + c + 16, nullptr, 10) : 0);
        }
        if (head != std::string::npos && in.size() >= want) break;
        if (more(fd, in, 5000) <= 0) break;
    }
    close(fd);
    s_status = in.size() > 12 ? atoi(in.c_str() + 9) : 0;
    JsonDocument d;
    if (head != std::string::npos) deserializeJson(d, in.substr(head + 4));
    return d;
}
static JsonDocument op(const std::string& body) { return page("POST", body); }
static std::string list(std::initializer_list<int> dev) {
    std::string s = "[";
    for (int i : dev) { char b[24]; snprintf(b, sizeof b, "%s\"0x%016llX\"", s.size() > 1 ? "," : "", static_cast<unsigned long long>(ieee(i))); s += b; }
    return s + "]";
}
static std::string add(const char* name, std::initializer_list<int> dev) {
    return op("{\"op\":\"add\",\"name\":\"" + std::string(name) + "\",\"devices\":" + list(dev) + "}")["token"] | "";
}

struct Panel {
    int fd = -1, close_code = 0, rcvbuf = 0;
    bool closed = false;
    std::string in;
    std::map<std::string, std::string> got;   // topic → the last payload
    int pongs = 0;
    ~Panel() { hang_up(); }
    void hang_up() { if (fd >= 0) close(fd); fd = -1; }

    int dial_in(const std::string& token) {   // the HTTP status
        hang_up();
        close_code = 0;
        closed = false;
        in.clear();
        got.clear();
        if ((fd = dial(kPanelPort, rcvbuf)) < 0) return 0;
        write_all(fd, "GET / HTTP/1.1\r\nHost: 192.168.0.20:8090\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                      "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Protocol: hometiles.v1\r\nAuthorization: Bearer " + token +
                      "\r\nX-HomeTiles-Features: tunnel\r\nX-HomeTiles-Firmware: v0.9.7\r\n\r\n");
        while (in.find("\r\n\r\n") == std::string::npos) if (more(fd, in, 5000) <= 0) return in.size() > 12 ? atoi(in.c_str() + 9) : -1;
        const std::string head = in.substr(0, in.find("\r\n\r\n"));
        in.erase(0, head.size() + 4);
        if (atoi(head.c_str() + 9) == 101 && (head.find("s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == std::string::npos || head.find("hometiles.v1") == std::string::npos)) return -2;
        return atoi(head.c_str() + 9);
    }
    bool ws(uint8_t opcode, const std::string& data) {
        std::string f(1, static_cast<char>(0x80 | opcode));
        if (data.size() < 126) f += static_cast<char>(0x80 | data.size());
        else { f += static_cast<char>(0x80 | 126); f += static_cast<char>(data.size() >> 8); f += static_cast<char>(data.size()); }
        const char mask[4] = {1, 2, 3, 4};
        f.append(mask, 4);
        for (size_t i = 0; i < data.size(); i++) f += static_cast<char>(data[i] ^ mask[i % 4]);
        return write_all(fd, f);
    }
    bool msg(uint8_t o, const std::string& topic, const std::string& text = "", bool retain = false) {
        std::string f(panel::kHeader, '\0');
        panel::header(reinterpret_cast<uint8_t*>(f.data()), o, retain, topic.size());
        return ws(2, f + topic + text);
    }
    void sub(const std::string& t) { msg(panel::kSub, t); }
    void frames() {
        while (in.size() >= 2) {
            size_t n = in[1] & 0x7f, h = 2;
            if (n == 126) { if (in.size() < 4) return; n = static_cast<uint8_t>(in[2]) << 8 | static_cast<uint8_t>(in[3]); h = 4; }
            else if (n == 127) { if (in.size() < 10) return; n = 0; for (int i = 2; i < 10; i++) n = n << 8 | static_cast<uint8_t>(in[i]); h = 10; }
            if (in.size() < h + n) return;
            const std::string data = in.substr(h, n);
            const int o = in[0] & 15;
            in.erase(0, h + n);
            panel::Frame f;
            if (o == 2 && panel::decode(reinterpret_cast<const uint8_t*>(data.data()), data.size(), &f)) got[std::string(f.topic)] = std::string(f.payload);
            else if (o == 8 && n >= 2) close_code = static_cast<uint8_t>(data[0]) << 8 | static_cast<uint8_t>(data[1]);
            else if (o == 10) pongs++;
            else if (o == 2) s_fail++, printf("  FAIL: a frame nobody can read\n");
        }
    }
    bool until(const std::function<bool()>& done, int ms = 6000) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (true) {
            frames();
            if (done()) return true;
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
            if (left <= 0 || closed || fd < 0) return false;
            if (more(fd, in, static_cast<int>(left)) < 0) { frames(); closed = true; if (done()) return true; }
        }
    }
    bool comes(const std::string& token, std::initializer_list<int> dev) {   // it tries again, as the real one does
        for (int i = 0; i < 10; i++) { if (start(token, dev)) return true; std::this_thread::sleep_for(std::chrono::milliseconds(200)); }
        return false;
    }
    bool gets(const std::string& topic, const std::string& part, int ms = 6000) {
        return until([&] { auto it = got.find(topic); return it != got.end() && it->second.find(part) != std::string::npos; }, ms);
    }
    bool ends(int ms = 6000) { return until([&] { return closed; }, ms); }
    bool alive(int ms = 6000) { return ws(9, "hi") && until([&, n = pongs] { return pongs > n; }, ms); }
    void press(int dev) { msg(panel::kPub, "hometiles/cmnd/switch", "{\"entity_id\":\"switch." + obj(dev, "state") + "\",\"state\":\"on\"}"); }

    static std::string state(int dev, const char* domain, const char* key) { return std::string("ha/statestream/") + domain + "/" + obj(dev, key) + "/state"; }
    static constexpr const char* kApply = "tab5_lvgl/config/AABBCC/bridge/apply";
    void announce() {
        msg(panel::kPub, "tab5_lvgl/config/AABBCC/bridge",
            R"({"device_id":"AABBCC","base_topic":"hometiles","ha_prefix":"ha/statestream","device_name":"Hall","model":"Sunton","sensors":[]})", true);
    }
    // As the panel does it: its will, its subscriptions, its announcement.
    bool start(const std::string& token, std::initializer_list<int> dev) {
        if (dial_in(token) != 101) return false;
        msg(panel::kWill, "hometiles/stat/connected", "0", true);
        msg(panel::kPub, "hometiles/stat/connected", "1", true);
        sub(kApply);
        for (int i : dev) { sub(state(i, "switch", "state")); sub(state(i, "sensor", "power")); }
        announce();
        for (int i : dev) if (!gets(kApply, obj(i, "state"))) return false;
        return true;
    }
};

static bool until(const std::function<bool()>& done, int ms = 6000) {
    for (int t = 0; t < ms; t += 20) { if (done()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
    return done();
}

int main() {
    signal(SIGPIPE, SIG_IGN);   // lwIP has none
    psa_crypto_init();
    for (int i = 1; i <= 6; i++) s_dev[ieee(i)] = {"Plug " + std::to_string(i)};
    panel_link_init();
    httpd_handle_t web = nullptr;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = kPagePort;
    if (httpd_start(&web, &cfg) != ESP_OK) { printf("no web server on port %d: %s\n", kPagePort, strerror(errno)); return 1; }
    panel_link_register(web);

    printf("off, as a hub comes\n");
    page("GET");
    CHECK(s_status == 503, "safe mode: not available");
    panel_link_start();
    JsonDocument d = page("GET");
    CHECK(s_status == 200 && d["enabled"] == false && d["running"] == false && d["panels"].size() == 0 && d["ip"] == "192.168.0.20", "off, and no panels");
    CHECK(dial(kPanelPort) < 0, "the port is closed");

    printf("four panels\n");
    d = op(R"({"op":"enable","on":true})");
    if (d["running"] != true) { printf("no panels' server on port %d: %s\n", kPanelPort, strerror(errno)); return 1; }
    std::string tok[4];
    tok[0] = add("Hall", {1, 2});
    tok[1] = add("Кухня", {2, 3});
    tok[2] = add("Bedroom", {4});
    tok[3] = add("Garage", {1, 5, 6});
    CHECK(tok[0].size() == 32 && tok[3].size() == 32 && tok[0] != tok[1], "each has a token of its own");
    d = op(R"({"op":"add","name":"Fifth","devices":[]})");
    CHECK(s_status == 400 && d["error"] == "full", "no fifth");
    Panel p[4];
    CHECK(p[0].dial_in("00000000000000000000000000000000") == 401, "a wrong token: 401");
    CHECK(p[0].dial_in("") == 401 && p[0].dial_in(tok[0] + "x") == 401 && p[0].dial_in(tok[0] + "xy") == 401, "no token, or a longer one: 401");
    bool all = p[0].start(tok[0], {1, 2}) && p[1].start(tok[1], {2, 3}) && p[2].start(tok[2], {4}) && p[3].start(tok[3], {1, 5, 6});
    CHECK(all, "all four are connected and have the list of their devices");
    CHECK(p[2].got[Panel::kApply].find(obj(1, "state")) == std::string::npos, "and not of others");
    CHECK(until([&] {   // the hub counts a panel's entities right after it has sent them
        d = page("GET");
        int on = 0;
        for (JsonObjectConst o : d["panels"].as<JsonArrayConst>()) on += o["connected"] == true && o["firmware"] == "v0.9.7" && o["model"] == "Sunton" && o["left_out"] == 0;
        return on == 4 && d["panels"][1]["name"] == "Кухня" && d["panels"][3]["entities"] == 6 && d["panels"][3]["devices"].size() == 3;
    }), "the page sees them");

    printf("values and commands\n");
    const auto t0 = std::chrono::steady_clock::now();
    report(2, 1, 1250);
    CHECK(p[0].gets(Panel::state(2, "sensor", "power"), "12.5") && p[1].gets(Panel::state(2, "sensor", "power"), "12.5"), "a new value comes to both panels that show it");
    printf("        after %lld ms\n", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()));
    CHECK(!p[2].gets(Panel::state(2, "sensor", "power"), "12.5", 400), "and not to a third");
    p[0].press(1);
    CHECK(until([] { return !last_set().empty(); }), "a press switches the device");
    { std::lock_guard l(s_dev_mutex); s_sets.clear(); }
    p[2].press(1);
    CHECK(p[2].alive() && last_set().empty(), "a panel cannot switch what it was not given; a ping is answered");

    printf("strangers and bad clients\n");
    {
        const int fd = dial(kPanelPort);
        std::string in;
        write_all(fd, "GET / HTTP/1.1\r\nHost: hub\r\n\r\n");
        int r;
        while ((r = more(fd, in, 5000)) > 0) {}
        CHECK(in.find(" 404 ") != std::string::npos && r < 0, "a browser gets 404, and the hub hangs up");
        close(fd);
    }
    {
        const int fd = dial(kPanelPort);
        std::string in;
        write_all(fd, "GET / HT");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        s_shift += 9 * 1000 * 1000;
        CHECK(more(fd, in, 6000) != 0, "half a request: the hub hangs up");
        close(fd);
        CHECK(p[0].alive(), "and still serves the others");
    }
    {
        int idle[8];
        for (int& fd : idle) fd = dial(kPanelPort);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(p[0].alive() && p[1].alive() && p[2].alive() && p[3].alive(), "eight silent connections push no panel out");
        p[3].hang_up();
        CHECK(p[3].comes(tok[3], {1, 5, 6}), "and one gets in beside them");
        for (int fd : idle) if (fd >= 0) close(fd);
    }

    printf("a panel comes back, gets another token, other devices\n");
    {
        Panel again;
        CHECK(again.start(tok[0], {1, 2}) && p[0].ends(), "its new connection ends the old one");
        CHECK(!page("GET")["panels"][0]["connected"].isNull() && page("GET")["panels"][0]["connected"] == true, "and it is shown as connected");
        { std::lock_guard l(s_dev_mutex); s_sets.clear(); }
        const std::string fresh = op(R"({"op":"token","id":1})")["token"] | "";
        again.press(1);   // before the hub gets round to closing the connection
        CHECK(fresh.size() == 32 && again.ends() && again.close_code == 1008, "a new token: the old connection is told that its token is not valid");
        CHECK(last_set().empty(), "and switches nothing any more");
        CHECK(again.dial_in(tok[0]) == 401, "the old token does not work any more");
        tok[0] = fresh;
        CHECK(p[0].start(tok[0], {1, 2}), "the new one does");
        d = op("{\"op\":\"update\",\"id\":1,\"name\":\"Hall 2\",\"devices\":" + list({3}) + "}");
        p[0].press(1);
        CHECK(d["panels"][0]["name"] == "Hall 2" && p[0].gets(Panel::kApply, obj(3, "state")) && p[0].got[Panel::kApply].find(obj(1, "state")) == std::string::npos, "other devices come at once");
        CHECK(p[0].alive() && last_set().empty(), "one that was taken away is not switched any more");
        CHECK(p[0].got[Panel::state(1, "switch", "state")] == "unavailable" && p[0].got[Panel::state(1, "sensor", "power")] == "unavailable", "and its tiles say that it is not there");
        { std::lock_guard l(s_dev_mutex); s_dev[ieee(3)].name = "Boiler"; }
        panel_link_device_changed(ieee(3));
        CHECK(p[0].gets(Panel::kApply, "Boiler"), "a new name too");
        const std::string three = Panel::state(3, "switch", "state");
        p[0].sub(three);
        CHECK(p[0].gets(three, "off"), "(it shows its only device)");
        decltype(s_dev)::node_type gone;
        { std::lock_guard l(s_dev_mutex); gone = s_dev.extract(ieee(3)); }
        event(EventType::DEVICE_LEAVE, ieee(3));
        CHECK(p[0].gets(three, "unavailable"), "the panel's last device leaves the hub: its tile says so");
        { std::lock_guard l(s_dev_mutex); s_dev.insert(std::move(gone)); }
        event(EventType::DEVICE_JOIN, ieee(3));
        CHECK(p[0].gets(three, "off"), "and shows it again when it is back");
        op(R"({"op":"remove","id":1})");
        CHECK(p[0].ends() && p[0].close_code == 1008 && p[0].dial_in(tok[0]) == 401, "a removed panel is cut off");
    }

    printf("a panel that takes its data slowly\n");
    {
        std::string all64 = "[";
        for (int i = 101; i <= 164; i++) {
            char b[24];
            snprintf(b, sizeof b, "%s\"0x%016llX\"", i > 101 ? "," : "", static_cast<unsigned long long>(ieee(i)));
            all64 += b;
            std::lock_guard l(s_dev_mutex);
            s_dev[ieee(i)] = {"A plug with a long name " + std::to_string(i)};
        }
        Panel slow;
        slow.rcvbuf = 1;
        CHECK(slow.dial_in(op("{\"op\":\"add\",\"name\":\"Slow\",\"devices\":" + all64 + "]}")["token"] | "") == 101, "it connects");
        small_send_buffer(slow.fd);
        slow.announce();
        std::atomic<bool> stop{false};
        std::thread reads([&] { char b[256]; while (!stop) { (void)!recv(slow.fd, b, sizeof b, MSG_DONTWAIT); std::this_thread::sleep_for(std::chrono::milliseconds(200)); } });
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        s_shift += 20 * 1000 * 1000;
        CHECK(p[1].alive(8000), "the others do not wait for it to the end");
        stop = true;
        reads.join();
        op(R"({"op":"remove","id":1})");
    }

    printf("what is wrong is refused, and nothing changes\n");
    auto word = [&](const std::string& body) { return std::string(op(body)["error"] | "none"); };
    CHECK(word("{") == "bad_request" && word(R"({"op":"what"})") == "bad_request" && word(R"({"op":"add","name":"A"})") == "bad_request", "no JSON, no such operation, no devices");
    CHECK(word(R"({"op":"add","name":"","devices":[]})") == "bad_name" && word(R"({"op":"add","name":"a\nb","devices":[]})") == "bad_name", "names");
    CHECK(word(R"({"op":"remove","id":1})") == "not_found" && word(R"({"op":"token","id":0})") == "not_found" && word(R"({"op":"update","id":99,"name":"x","devices":[]})") == "not_found" &&
          word(R"({"op":"remove"})") == "not_found", "panels that are not there");
    std::string many = "[";
    for (int i = 1; i <= 65; i++) many += (i > 1 ? ",\"0x" : "\"0x") + std::to_string(i) + "\"";
    CHECK(word("{\"op\":\"add\",\"name\":\"x\",\"devices\":" + many + "]}") == "too_many_devices", "more than 64 devices");
    fake_nvs_cut(0);
    CHECK(word(R"({"op":"token","id":2})") == "not_saved" && word(R"({"op":"enable","on":false})") == "not_saved", "the flash refuses: so does the hub");
    fake_nvs_cut(-1);
    CHECK(p[1].alive(), "and the panel stays");

    printf("off and on, a restart\n");
    all = true;
    for (int i = 0; i < 5; i++) {
        d = op(R"({"op":"enable","on":false})");
        all = all && d["running"] == false && p[1].ends() && dial(kPanelPort) < 0;
        d = op(R"({"op":"enable","on":true})");
        all = all && d["running"] == true && p[1].start(tok[1], {2, 3});
    }
    CHECK(all, "five times off and on: the port closes, the panel is back with its token");
    p[2].hang_up();
    CHECK(until([] { return page("GET")["panels"][1]["connected"] == false; }), "a panel that hangs up is not shown as connected");
    op(R"({"op":"enable","on":false})");
    panel_link_init();   // what a restart reads
    d = page("GET");
    CHECK(d["enabled"] == false && d["panels"].size() == 3 && d["panels"][0]["id"] == 2 && d["panels"][0]["name"] == "Кухня" && d["panels"][0]["devices"].size() == 2, "the panels are kept");
    op(R"({"op":"enable","on":true})");
    CHECK(p[1].start(tok[1], {2, 3}), "and their tokens");

    printf("a storm of reports, panels and settings\n");
    {
        std::atomic<bool> stop{false};
        std::vector<std::thread> t;
        for (int k = 0; k < 2; k++) t.emplace_back([&, k] { for (int i = 0; !stop; i++) { report(1 + (i + k) % 6, i & 1, i % 5000); event(EventType::DEVICE_OFFLINE, ieee(1 + i % 6)); std::this_thread::sleep_for(std::chrono::microseconds(300)); } });
        t.emplace_back([&] { while (!stop) { panel_link_device_changed(ieee(2)); std::this_thread::sleep_for(std::chrono::milliseconds(30)); } });
        t.emplace_back([&] { Panel q; while (!stop) { q.start(tok[3], {1, 5}); q.hang_up(); } });
        for (int i = 0; i < 40; i++) op("{\"op\":\"update\",\"id\":3,\"name\":\"B\",\"devices\":" + (i & 1 ? list({4, 5}) : list({4})) + "}");
        for (int i = 0; i < 4; i++) { op(R"({"op":"enable","on":false})"); op(R"({"op":"enable","on":true})"); }
        stop = true;
        for (auto& x : t) x.join();
        CHECK(p[1].comes(tok[1], {2, 3}), "the hub is there afterwards");
        report(2, 1, 7700);
        CHECK(p[1].gets(Panel::state(2, "sensor", "power"), "77"), "and the last value is right");
    }
    op(R"({"op":"enable","on":false})");
    s_quit = true;
    for (auto& t : s_timer_tasks) t.join();
    httpd_stop(web);
    printf(s_fail ? "%d FAILED\n" : "all right\n", s_fail);
    return s_fail ? 1 : 0;
}
