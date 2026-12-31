// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "hub_link_post.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

int64_t now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<int64_t>(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

// Waits until `s` can be written or read, `end` at the latest.
bool ready(int s, bool to_write, int64_t end) {
    const int64_t left = end - now_ms();
    if (left <= 0) return false;
    fd_set f;
    FD_ZERO(&f);
    FD_SET(s, &f);
    timeval tv{};
    tv.tv_sec = static_cast<time_t>(left / 1000);
    tv.tv_usec = static_cast<suseconds_t>(left % 1000 * 1000);
    return select(s + 1, to_write ? nullptr : &f, to_write ? &f : nullptr, nullptr, &tv) == 1;
}

int talk(int s, uint32_t ip, uint16_t port, const char* body, char* answer, size_t cap, size_t* n) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = ip;
    int err = 0;
    socklen_t err_len = sizeof err;
    if (fcntl(s, F_SETFL, O_NONBLOCK) < 0) return 0;
    if (connect(s, reinterpret_cast<sockaddr*>(&to), sizeof to) && errno != EINPROGRESS) return 0;
    if (!ready(s, true, now_ms() + kHubConnectMs) || getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &err_len) || err) return 0;

    char buf[1024];   // a message or an answer (512 at most) with its head
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&ip);
    const int len = snprintf(buf, sizeof buf, "POST /api/hub-link HTTP/1.1\r\nHost: %u.%u.%u.%u\r\nContent-Type: application/json\r\n"
                             "Content-Length: %u\r\nConnection: close\r\n\r\n%s", b[0], b[1], b[2], b[3],
                             static_cast<unsigned>(strlen(body)), body);
    if (len >= static_cast<int>(sizeof buf) || send(s, buf, static_cast<size_t>(len), MSG_NOSIGNAL) != len) return 0;

    const int64_t end = now_ms() + kHubAnswerMs;
    size_t got = 0;
    for (bool closed = false;;) {
        buf[got] = 0;
        const char* head_end = strstr(buf, "\r\n\r\n");
        const bool full = got == sizeof buf - 1;
        if (head_end) {
            const char* text = head_end + 4;
            const size_t have = got - static_cast<size_t>(text - buf);
            const char* l = strcasestr(buf, "\r\nContent-Length:");
            const unsigned long want = l && l < head_end ? strtoul(l + 17, nullptr, 10) : ~0UL;
            if (have >= want || closed || full) {
                int status = 0;
                if (sscanf(buf, "HTTP/1.%*c %d", &status) != 1) return 0;
                if (!full && have < cap) {
                    memcpy(answer, text, have + 1);
                    *n = have;
                }
                return status;
            }
        }
        if (closed || full || !ready(s, false, end)) return 0;
        const ssize_t r = recv(s, buf + got, sizeof buf - 1 - got, 0);
        if (r <= 0) closed = true;
        else got += static_cast<size_t>(r);
    }
}

}  // namespace

int hub_link_post(uint32_t ip, uint16_t port, const char* body, char* answer, size_t cap, size_t* n) {
    *n = 0;
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
    const int status = talk(s, ip, port, body, answer, cap, n);
    close(s);
    return status;
}
