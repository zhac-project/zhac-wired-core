// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// main/hub_link_post.cpp against small servers on 127.0.0.1: what a hub, another device or nothing answers. See run.sh.
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#include "hub_link_post.h"

static int s_fail = 0;
#define CHECK(c, m) do { if (!(c)) { s_fail++; printf("  FAIL: %s (line %d)\n", m, __LINE__); } else printf("  ok:   %s\n", m); } while (0)

static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
static void say(int s, const std::string& t) { (void)!send(s, t.data(), t.size(), MSG_NOSIGNAL); }

struct Result { int status; std::string body, request; int ms; };

// Runs one request against a server that does `serve` with the accepted socket. listening = false: nobody is there.
static Result ask(std::function<void(int)> serve, bool listening = true, const char* body = "{\"op\":\"hello\"}") {
    const int l = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (bind(l, reinterpret_cast<sockaddr*>(&a), al) || getsockname(l, reinterpret_cast<sockaddr*>(&a), &al)) { s_fail++; return {}; }
    Result r{};
    std::thread t;
    if (listening) {
        listen(l, 1);
        t = std::thread([&] {
            const int c = accept(l, nullptr, nullptr);
            char b[1500];
            const ssize_t n = recv(c, b, sizeof b, 0);
            r.request.assign(b, n > 0 ? static_cast<size_t>(n) : 0);
            serve(c);
            close(c);
        });
    }
    char answer[512];
    size_t n = 99;
    const auto t0 = std::chrono::steady_clock::now();
    r.status = hub_link_post(a.sin_addr.s_addr, ntohs(a.sin_port), body, answer, sizeof answer, &n);
    r.ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    r.body.assign(answer, n);
    if (t.joinable()) t.join();
    close(l);
    return r;
}

int main() {
    const std::string head = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\ncontent-length: 11\r\n\r\n";
    printf("one POST\n");
    Result r = ask([&](int s) { say(s, head + "{\"ok\":true}"); sleep_ms(400); });
    CHECK(r.status == 200 && r.body == "{\"ok\":true}" && r.ms < 300, "a hub's answer, without waiting for it to close");
    CHECK(r.request.rfind("POST /api/hub-link HTTP/1.1\r\nHost: 127.0.0.1\r\n", 0) == 0 && r.request.find("Content-Type: application/json\r\n") != std::string::npos &&
          r.request.find("Content-Length: 14\r\n") != std::string::npos && r.request.substr(r.request.size() - 18) == "\r\n\r\n{\"op\":\"hello\"}", "  the request");
    r = ask([&](int s) { for (char c : head + "{\"ok\":true}") { say(s, std::string(1, c)); sleep_ms(2); } });
    CHECK(r.status == 200 && r.body == "{\"ok\":true}", "in pieces");
    r = ask([&](int s) { say(s, "HTTP/1.1 409 Conflict\r\nContent-Length: 17\r\n\r\n{\"error\":\"hello\"}"); });
    CHECK(r.status == 409 && r.body == "{\"error\":\"hello\"}", "a refusal");
    r = ask([&](int s) { say(s, "HTTP/1.0 200 OK\r\n\r\nhi"); });
    CHECK(r.status == 200 && r.body == "hi", "no length: until it closes");
    r = ask([&](int s) { say(s, "HTTP/1.1 200 OK\r\nContent-Length: 5000\r\n\r\n" + std::string(5000, 'x')); });
    CHECK(r.status == 200 && r.body.empty(), "a page of another device: too long, dropped");
    r = ask([&](int s) { say(s, "HTTP/1.1 200 OK\r\nX: " + std::string(3000, 'x')); });
    CHECK(r.status == 0 && r.ms < 300, "a head without an end");
    r = ask([&](int s) { say(s, "SSH-2.0-OpenSSH_9.6\r\n\r\n"); });
    CHECK(r.status == 0, "not HTTP");
    r = ask([&](int s) { say(s, "HTTP/1.1 200 OK\r\nContent-Length: 18446744073709551615\r\n\r\nx"); });
    CHECK(r.status == 200 && r.body == "x", "a length that cannot be");
    r = ask([&](int) {});
    CHECK(r.status == 0 && r.ms < 300, "closed without an answer");
    r = ask([&](int) {}, false);
    CHECK(r.status == 0 && r.ms < 300, "nobody listens");
    r = ask([&](int) { sleep_ms(1700); });
    CHECK(r.status == 0 && r.ms >= 1400 && r.ms < 1700, "taken and never answered: 1.5 s");
    r = ask([&](int s) { for (int i = 0; i < 20; i++) { say(s, head.substr(static_cast<size_t>(i), 1)); sleep_ms(100); } });
    CHECK(r.status == 0 && r.ms >= 1400 && r.ms < 1700, "a byte at a time: 1.5 s in all");
    r = ask([&](int) {}, true, std::string(2000, 'x').c_str());
    CHECK(r.status == 0, "a message that does not fit is not sent");
    printf("%d mismatches\n", s_fail);
    return s_fail;
}
