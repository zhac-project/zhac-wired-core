// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Preloaded into the hub by hang.mjs: once the file $HANG_FILE is there, the thread named $HANG stops for ever where it
// next waits for something. HANG=end: the way out of the hub hangs. $LOOK: seconds between two looks of the main thread, not ten.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>
static int hangs(void) {
    char name[16] = "";
    prctl(PR_GET_NAME, name);
    return strcmp(name, getenv("HANG")) == 0 && access(getenv("HANG_FILE"), F_OK) == 0;
}
#define REAL(f) static __typeof__(&f) real; if (!real) real = (__typeof__(&f))dlsym(RTLD_NEXT, #f)
int pthread_cond_wait(pthread_cond_t* c, pthread_mutex_t* m) {
    REAL(pthread_cond_wait);
    if (hangs()) for (pthread_mutex_unlock(m);;) pause();
    return real(c, m);
}
int pthread_cond_clockwait(pthread_cond_t* c, pthread_mutex_t* m, clockid_t k, const struct timespec* t) {
    REAL(pthread_cond_clockwait);
    if (hangs()) for (pthread_mutex_unlock(m);;) pause();
    return real(c, m, k, t);
}
int clock_nanosleep(clockid_t k, int flags, const struct timespec* t, struct timespec* left) {
    REAL(clock_nanosleep);
    while (hangs()) pause();
    return real(k, flags, t, left);
}
int select(int n, fd_set* r, fd_set* w, fd_set* e, struct timeval* t) {
    REAL(select);
    while (hangs()) pause();
    return real(n, r, w, e, t);
}
int sigtimedwait(const sigset_t* set, siginfo_t* info, const struct timespec* t) {
    REAL(sigtimedwait);
    const struct timespec look = {getenv("LOOK") ? atoi(getenv("LOOK")) : t->tv_sec, 0};
    return real(set, info, &look);
}
int syncfs(int fd) {
    REAL(syncfs);
    while (strcmp(getenv("HANG"), "end") == 0) pause();
    return real(fd);
}
