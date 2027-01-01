// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Preloaded into the hub by clock.mjs: a system that started nine hours behind and that nobody has corrected, until there
// is a file "synced" in CLOCK_DIR; with a file "battery" it is not behind, only not corrected.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/timex.h>
#include <time.h>
#include <unistd.h>
static int is(const char* name) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", getenv("CLOCK_DIR"), name);
    return access(path, F_OK) == 0;
}
int clock_gettime(clockid_t id, struct timespec* t) {
    static int (*real)(clockid_t, struct timespec*);
    if (!real) real = (int (*)(clockid_t, struct timespec*))dlsym(RTLD_NEXT, "clock_gettime");
    const int r = real(id, t);
    if (id == CLOCK_REALTIME && !is("synced") && !is("battery")) t->tv_sec -= 9 * 3600;
    return r;
}
time_t time(time_t* out) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    if (out) *out = t.tv_sec;
    return t.tv_sec;
}
int adjtimex(struct timex* t) {
    t->status = is("synced") ? 0 : STA_UNSYNC;
    return is("synced") ? TIME_OK : TIME_ERROR;
}
