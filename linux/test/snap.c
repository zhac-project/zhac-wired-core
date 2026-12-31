// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Preloaded into the hub by powercut.mjs: every time the hub makes its data safe, a copy of what it has written so far.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static int count;
static void copy(const char* from, int n) {
    static char buf[1 << 20];
    char to[512];
    snprintf(to, sizeof to, "%s/%05d.%s", getenv("SNAP_DIR"), n, from);
    const int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) return;
    const int out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    for (ssize_t k; (k = read(in, buf, sizeof buf)) > 0;) if (write(out, buf, k) != k) abort();
    close(in);
    close(out);
}
int fdatasync(int fd) {
    static int (*real)(int);
    pthread_mutex_lock(&m);
    if (!real) real = (int (*)(int))dlsym(RTLD_NEXT, "fdatasync");
    const int r = real(fd);
    copy("journal", count);
    copy("storage.bin", count++);   // last: powercut.mjs counts these
    pthread_mutex_unlock(&m);
    return r;
}
