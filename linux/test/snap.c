// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Preloaded into the hub by powercut.mjs: every time the hub makes its data safe, a copy of what it has written so far.
// While there is a file "fail" beside the copies, the second page of a save does not get into storage.bin, once.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static int count;
static void copy(const char* from, int n) {
    static char buf[1 << 16], zeros[1 << 16];
    char to[512];
    snprintf(to, sizeof to, "%s/%05d.%s", getenv("SNAP_DIR"), n, from);
    const int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) return;
    const int out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    off_t size = 0;
    for (ssize_t k; (k = read(in, buf, sizeof buf)) > 0; size += k) {   // zeros take no room
        if (memcmp(buf, zeros, k) ? write(out, buf, k) != k : lseek(out, k, SEEK_CUR) < 0) abort();
    }
    if (ftruncate(out, size)) abort();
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
ssize_t pwrite(int fd, const void* data, size_t n, off_t at) {
    static ssize_t (*real)(int, const void*, size_t, off_t);
    static int pages;
    if (!real) real = (ssize_t (*)(int, const void*, size_t, off_t))dlsym(RTLD_NEXT, "pwrite");
    struct stat a, b;
    char flag[512];
    snprintf(flag, sizeof flag, "%s/fail", getenv("SNAP_DIR"));
    if (n == 4096 && !access(flag, F_OK) && !fstat(fd, &a) && !stat("storage.bin", &b) && a.st_ino == b.st_ino && ++pages == 2) {
        pages = 0;
        unlink(flag);
        errno = EIO;
        return -1;
    }
    return real(fd, data, n, at);
}
