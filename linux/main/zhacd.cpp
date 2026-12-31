// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The hub as a Linux program: zhacd [data folder]. Everything it keeps is in that folder: storage.bin (settings,
// devices, rules) and scripts/. Default: $STATE_DIRECTORY (systemd's StateDirectory=), else ./data.
// $ZHAC_HTTP_PORT: the web page's port, default 80.
#include "esp_partition.h"
#include "esp_private/partition_linux.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "ws_server.h"
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <string>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" void app_main(void);
[[noreturn]] void hub_shutdown(int code);   // board_linux.cpp: the pending writes, then the end
extern const uint8_t table_start[] asm("_binary_partition_table_bin_start");
extern const uint8_t table_end[] asm("_binary_partition_table_bin_end");

static constexpr size_t kStorageSize = 0xD000 + 0x10000 + 0x20000 + 0x100000 + 0x3000;   // partitions.csv, up to the last whole 64 KB

[[noreturn]] static void fail(const char* what) {
    fprintf(stderr, "zhacd: %s: %s\n", what, strerror(errno));
    exit(1);
}

// A new storage file looks like erased flash with the partition table in it. Written beside and renamed: a power cut
// leaves either no file or a whole one.
static void make_storage(const char* path) {
    if (access(path, F_OK) == 0) return;
    std::string img(kStorageSize, '\xff');
    img.replace(CONFIG_PARTITION_TABLE_OFFSET, table_end - table_start, reinterpret_cast<const char*>(table_start), table_end - table_start);
    const std::string tmp = std::string(path) + ".new";
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0 || write(fd, img.data(), img.size()) != (ssize_t)img.size() || fsync(fd) || close(fd) || rename(tmp.c_str(), path)) fail(path);
}

// The storage file is mapped memory: the kernel writes it back when it likes, in any order. NVS copies a page's live
// entries to a new page and erases the old one, so the copy must be on the card before the erase; and what a caller
// committed must survive a power cut. (An NVS page is one 4 KB page: within it the order does not matter.)
static int s_storage = -1;
extern "C" {
esp_err_t __real_nvs_commit(nvs_handle_t h);
esp_err_t __wrap_nvs_commit(nvs_handle_t h) {
    const esp_err_t e = __real_nvs_commit(h);
    return e != ESP_OK || fdatasync(s_storage) == 0 ? e : ESP_FAIL;
}
esp_err_t __real_esp_partition_erase_range(const esp_partition_t* p, size_t at, size_t n);
esp_err_t __wrap_esp_partition_erase_range(const esp_partition_t* p, size_t at, size_t n) {
    if (fdatasync(s_storage) != 0) return ESP_FAIL;
    return __real_esp_partition_erase_range(p, at, n);
}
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
    const int lock = open("lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) fail("another zhacd uses this folder");
    make_storage("storage.bin");
    if ((s_storage = open("storage.bin", O_RDWR | O_CLOEXEC)) < 0) fail("storage.bin");
    snprintf(esp_partition_get_file_mmap_ctrl_input()->flash_file_name, PATH_MAX, "storage.bin");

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
    int sig;
    sigwait(&stop, &sig);
    hub_shutdown(0);
}
