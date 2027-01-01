// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A board knows after a restart why it started, and has the memory marked __NOINIT_ATTR as it was: the restarts in a row
// for a part that hangs, whether scripts were just starting, the last lines of the log. Here both go through the file
// "kept" in systemd's $RUNTIME_DIRECTORY (memory: there on a read-only card too), else in the data folder. The hub writes it when it ends by itself, and takes it away when it starts. None there, or
// one of another program or from before the computer's start: a power-on.
#include "kept.h"
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

extern char kept_start[] asm("__start_zhac_kept");
extern char kept_end[] asm("__stop_zhac_kept");
std::string boot_id();   // clock_linux.cpp

static struct Head { char boot[40]; int64_t size, changed_ns; esp_reset_reason_t why; } s_head;   // of which start and which program
static esp_reset_reason_t s_why = ESP_RST_POWERON;
static char s_path[PATH_MAX] = "kept";
extern "C" esp_reset_reason_t __wrap_esp_reset_reason(void) { return s_why; }

void kept_write(esp_reset_reason_t why) {   // in a signal handler too: nothing that may not be called there
    s_head.why = why;
    const int fd = open(s_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    const iovec all[] = {{&s_head, sizeof s_head}, {kept_start, size_t(kept_end - kept_start)}};
    if (fd < 0 || writev(fd, all, 2) < 0) return;   // without it the next start is a power-on
    close(fd);
}

void kept_read() {
    if (const char* dir = getenv("RUNTIME_DIRECTORY")) snprintf(s_path, sizeof s_path, "%s/kept", dir);
    struct stat exe{};
    stat("/proc/self/exe", &exe);
    snprintf(s_head.boot, sizeof s_head.boot, "%s", boot_id().c_str());
    s_head.size = exe.st_size;
    s_head.changed_ns = int64_t(exe.st_mtim.tv_sec) * 1000000000 + exe.st_mtim.tv_nsec;
    if (const int fd = open(s_path, O_RDONLY | O_CLOEXEC); fd >= 0) {
        Head h{};
        std::string mem(kept_end - kept_start, 0);
        const iovec all[] = {{&h, sizeof h}, {mem.data(), mem.size()}};
        if (unlink(s_path) == 0 /* else every start would find it */ && readv(fd, all, 2) == ssize_t(sizeof h + mem.size()) && !memcmp(h.boot, s_head.boot, sizeof h.boot) && h.size == s_head.size && h.changed_ns == s_head.changed_ns) {
            memcpy(kept_start, mem.data(), mem.size());
            s_why = h.why;
        }
        close(fd);
    }
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)   // those tell about a crash themselves
    struct sigaction crash{};
    crash.sa_handler = [](int sig) { kept_write(ESP_RST_PANIC); raise(sig); };   // once: then it ends as without us, core dump and all
    crash.sa_flags = SA_RESETHAND;
    for (const int sig : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT}) sigaction(sig, &crash, nullptr);
#endif
}
