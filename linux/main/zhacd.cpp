// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The hub as a Linux program: zhacd [data folder]. Everything it keeps is in that folder: storage.bin (settings,
// devices, rules; storage.cpp) and scripts/. Default: $STATE_DIRECTORY (systemd's StateDirectory=), else ./data.
// $ZHAC_HTTP_PORT: the web page's port, default 80.
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kept.h"
#include "sdkconfig.h"
#include "storage.h"
#include "ws_server.h"
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" void app_main(void);
[[noreturn]] void hub_shutdown(int code);   // board_linux.cpp: the pending writes, then the end
void end_in_a_minute();                     // board_linux.cpp: whatever still hangs
const char* silent_task();                  // board_linux.cpp: one that hangs, or null; every ten seconds
void clock_start();                         // clock_linux.cpp
[[noreturn]] static void fail(const char* what) {
    fprintf(stderr, "zhacd: %s: %s\n", what, strerror(errno));
    exit(1);
}

// ESP-IDF's web server wakes itself through a UDP port on 127.0.0.1 and runs the function the message names. On a PC any
// program could send it one, and a second hub would find the port taken: here it is a pair of sockets nobody else has.
static std::mutex s_ctrl_lock;
static std::map<int, int> s_ctrl_send, s_ctrl_port;   // port -> the end to send from; the server's end -> port
extern "C" {
int __wrap_cs_create_ctrl_sock(int port) {
    int end[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, end)) return -1;
    std::lock_guard lock(s_ctrl_lock);
    s_ctrl_send[port] = end[1];
    s_ctrl_port[end[0]] = port;
    return end[0];
}
void __wrap_cs_free_ctrl_sock(int fd) {
    std::lock_guard lock(s_ctrl_lock);
    if (const auto p = s_ctrl_port.find(fd); p != s_ctrl_port.end()) {
        close(s_ctrl_send[p->second]);
        s_ctrl_send.erase(p->second);
        s_ctrl_port.erase(p);
    }
    close(fd);
}
int __wrap_cs_send_to_ctrl_sock(int, int port, void* data, unsigned len) {
    std::lock_guard lock(s_ctrl_lock);
    const auto end = s_ctrl_send.find(port);
    return end == s_ctrl_send.end() ? -1 : send(end->second, data, len, MSG_DONTWAIT | MSG_NOSIGNAL);   // full: an error, the server itself may be the sender
}
}

int main(int argc, char** argv) {
    const char* dir = argc > 1 ? argv[1] : getenv("STATE_DIRECTORY");
    if (!dir) dir = "data";
    umask(077);   // keys, tokens and the network key live there
    if ((mkdir(dir, 0700) && errno != EEXIST) || chdir(dir)) fail(dir);
    int lock = open("lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock < 0) {   // a card that became read-only: storage_open goes on without saving
        const int e = errno;
        lock = open("lock", O_RDONLY | O_CLOEXEC);
        if (lock < 0 && access("storage.bin", R_OK)) { errno = e; fail("the data folder cannot be written"); }
    }
    if (lock >= 0 && flock(lock, LOCK_EX | LOCK_NB)) fail(errno == EWOULDBLOCK ? "another zhacd uses this folder" : "lock");
    kept_read();
    storage_open();
    clock_start();

    if (const char* port = getenv("ZHAC_HTTP_PORT")) {
        const int n = atoi(port);
        if (n < 1 || n > 65535) { fprintf(stderr, "zhacd: ZHAC_HTTP_PORT must be 1..65535\n"); return 1; }
        ws_server_set_port(n);
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);   // the log line by line, also into a pipe
    signal(SIGPIPE, SIG_IGN);              // a closed connection is an error of its write, not the end of the hub
    sigset_t stop;
    sigemptyset(&stop);
    sigaddset(&stop, SIGTERM);
    sigaddset(&stop, SIGINT);
    pthread_sigmask(SIG_BLOCK, &stop, nullptr);   // before the first thread: only sigwait below sees them
    xTaskCreate([](void*) { app_main(); vTaskDelete(nullptr); }, "main", CONFIG_ESP_MAIN_TASK_STACK_SIZE, nullptr, 1, nullptr);
    const timespec look{10, 0};
    while (sigtimedwait(&stop, nullptr, &look) < 0) {
        if (const char* task = silent_task()) {
            kept_write(ESP_RST_TASK_WDT);
            end_in_a_minute();   // the message itself can hang, when nobody reads the log
            fprintf(stderr, "zhacd: %s has not answered for three minutes: ending, to be started again\n", task);
            hub_shutdown(75);
        }
    }
    hub_shutdown(0);
}
