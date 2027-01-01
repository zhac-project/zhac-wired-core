// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Only in a program built with SANITIZE=thread: GCC 13's checker does not know pthread_mutex_clocklock, which
// std::timed_mutex waits with, and takes the lock for free. It knows pthread_mutex_timedlock.
#include <pthread.h>
#include <time.h>

int __wrap_pthread_mutex_clocklock(pthread_mutex_t* m, clockid_t clock, const struct timespec* until) {
    struct timespec now, real;
    clock_gettime(clock, &now);
    clock_gettime(CLOCK_REALTIME, &real);
    long long ns = (until->tv_sec - now.tv_sec) * 1000000000LL + until->tv_nsec - now.tv_nsec + real.tv_nsec;
    if (ns < 0) ns = 0;
    real.tv_sec += ns / 1000000000;
    real.tv_nsec = ns % 1000000000;
    return pthread_mutex_timedlock(m, &real);
}
