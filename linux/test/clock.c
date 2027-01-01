// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Preloaded into the hub by clock.mjs: a made-up computer, as the files in $CLOCK_DIR say.
//   behind: its time is nine hours behind     synced: a time client keeps it, and the kernel says so
//   local: kept too, but the kernel calls it unsynchronised, as systemd-timesyncd has it when the battery clock runs in local time
//   refused: the program may not ask the kernel the new way (an older Docker)
//   rtc0, rtc1: what its battery clocks say   boot_id: this start of the computer
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/timex.h>
#include <time.h>
#include <unistd.h>
static const char* path(const char* name) {
    static _Thread_local char p[512];
    snprintf(p, sizeof p, "%s/%s", getenv("CLOCK_DIR"), name);
    return p;
}
static int is(const char* name) { return access(path(name), F_OK) == 0; }
int clock_gettime(clockid_t id, struct timespec* t) {
    static int (*real)(clockid_t, struct timespec*);
    if (!real) real = (int (*)(clockid_t, struct timespec*))dlsym(RTLD_NEXT, "clock_gettime");
    const int r = real(id, t);
    if (id == CLOCK_REALTIME && is("behind")) t->tv_sec -= 9 * 3600;
    return r;
}
time_t time(time_t* out) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    if (out) *out = t.tv_sec;
    return t.tv_sec;
}
static int ask(struct timex* t) {
    t->status = is("synced") ? 0 : STA_UNSYNC;
    t->maxerror = is("synced") || is("local") ? 1000 : 16000000;
    return t->status ? TIME_ERROR : TIME_OK;
}
int adjtimex(struct timex* t) {
    if (!is("refused")) return ask(t);
    errno = EPERM;
    return -1;
}
long syscall(long n, ...) {
    static long (*real)(long, ...);
    if (!real) real = (long (*)(long, ...))dlsym(RTLD_NEXT, "syscall");
    va_list v;
    va_start(v, n);
    long a[6];
    for (int i = 0; i < 6; i++) a[i] = va_arg(v, long);
    va_end(v);
    return n == SYS_adjtimex ? ask((struct timex*)a[0]) : real(n, a[0], a[1], a[2], a[3], a[4], a[5]);
}
FILE* fopen(const char* file, const char* mode) {
    static FILE* (*real)(const char*, const char*);
    if (!real) real = (FILE* (*)(const char*, const char*))dlsym(RTLD_NEXT, "fopen");
    char name[16];
    if (sscanf(file, "/sys/class/rtc/%15[^/]/since_epoch", name) == 1) file = path(name);
    if (strcmp(file, "/proc/sys/kernel/random/boot_id") == 0) file = path("boot_id");
    return real(file, mode);
}
