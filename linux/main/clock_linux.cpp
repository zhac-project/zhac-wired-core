// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// A board counts from 1970 until somebody gives it the time, and its schedules wait for that (zap_clock.h). Most small
// computers have no battery for their clock either, but their system starts with the time it saved last: after a power cut
// that is hours ago, and looks right. So the hub takes the system's time once it is known to be right, and has a board's
// clock until then. Every time(), gettimeofday() and settimeofday() of the program comes here (--wrap).
#include "zap_clock.h"
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <sys/time.h>
#include <sys/timex.h>

static int64_t now_us(clockid_t id) {
    timespec t{};
    clock_gettime(id, &t);
    return int64_t(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
}

// A clock with a battery: the system took its time at the start, so they agree. One without began at 1970.
static bool battery_clock() {
    long long rtc = 0;
    FILE* const f = fopen("/sys/class/rtc/rtc0/since_epoch", "re");
    if (!f) return false;
    const bool read = fscanf(f, "%lld", &rtc) == 1;
    fclose(f);
    const int64_t off = now_us(CLOCK_REALTIME) / 1000000 - rtc;
    return read && zap_clock_is_set(rtc) && off > -300 && off < 300;
}

// Once right, always right: the kernel calls a clock unsynchronised again after some hours without a network.
static bool system_time_right() {
    static std::atomic<bool> right{battery_clock()};
    if (right) return true;
    timex t{};
    if (adjtimex(&t) >= 0 && (t.status & STA_UNSYNC)) return false;   // < 0: not allowed to ask, so believe it
    return right = true;
}

static std::atomic<int64_t> s_lent_us{0};   // a browser's time (time.set), less the computer's uptime then

extern "C" int __wrap_gettimeofday(timeval* tv, void*) {
    const int64_t us = system_time_right() ? now_us(CLOCK_REALTIME) : now_us(CLOCK_BOOTTIME) + s_lent_us;
    *tv = {time_t(us / 1000000), suseconds_t(us % 1000000)};
    return 0;
}
extern "C" time_t __wrap_time(time_t* out) {
    timeval tv;
    __wrap_gettimeofday(&tv, nullptr);
    if (out) *out = tv.tv_sec;
    return tv.tv_sec;
}
extern "C" int __wrap_settimeofday(const timeval* tv, const void*) {   // for the hub alone: the system's clock is not ours
    if (system_time_right()) { errno = EPERM; return -1; }
    s_lent_us = int64_t(tv->tv_sec) * 1000000 + tv->tv_usec - now_us(CLOCK_BOOTTIME);
    return 0;
}
