// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Preloaded into the hub by readonly.mjs: the page of storage.bin at $TORN_AT cannot be read until it is written again, as
// on a card whose power went while it wrote there.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
static int healed;
static int torn(int fd, size_t n, off_t at) {
    struct stat a, b;
    const off_t page = atoll(getenv("TORN_AT"));
    return at <= page && page < at + (off_t)n && !fstat(fd, &a) && !stat("storage.bin", &b) && a.st_ino == b.st_ino;
}
ssize_t pread(int fd, void* data, size_t n, off_t at) {
    static ssize_t (*real)(int, void*, size_t, off_t);
    if (!real) real = (ssize_t (*)(int, void*, size_t, off_t))dlsym(RTLD_NEXT, "pread");
    if (!healed && torn(fd, n, at)) { errno = EIO; return -1; }
    return real(fd, data, n, at);
}
ssize_t pwrite(int fd, const void* data, size_t n, off_t at) {
    static ssize_t (*real)(int, const void*, size_t, off_t);
    if (!real) real = (ssize_t (*)(int, const void*, size_t, off_t))dlsym(RTLD_NEXT, "pwrite");
    if (torn(fd, n, at)) healed = 1;
    return real(fd, data, n, at);
}
