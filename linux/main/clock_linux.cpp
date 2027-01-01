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
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/timex.h>
#include <unistd.h>

static int64_t now_us(clockid_t id) {
    timespec t{};
    clock_gettime(id, &t);
    return int64_t(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
}

static std::atomic<bool>    s_right{false};
static std::atomic<int64_t> s_lent_us{0};   // a browser's time (time.set), less the computer's uptime then

// What is known stays known when the hub alone starts again, as a board keeps its time over a restart: the file "clock" in
// the data folder has the number of this start of the computer, then what was lent, or 0 when the system's time is right.
std::string boot_id() {
    char id[64] = "";
    if (FILE* const f = fopen("/proc/sys/kernel/random/boot_id", "re")) {
        if (fscanf(f, "%63s", id) != 1) id[0] = 0;
        fclose(f);
    }
    return id;
}
static void remember(int64_t lent_us) {
    FILE* const f = fopen("clock", "we");
    if (!f) return;
    fprintf(f, "%s %" PRId64 "\n", boot_id().c_str(), lent_us);
    fclose(f);
}

// A clock with a battery: the system took its time at the start, so they agree but for what either has drifted since. One
// without a battery began at 1970. A computer can have both.
static bool battery_clock() {
    for (char n = '0'; n < '4'; n++) {
        const std::string path = std::string("/sys/class/rtc/rtc") + n + "/since_epoch";
        int64_t rtc = 0;
        FILE* const f = fopen(path.c_str(), "re");
        if (!f) continue;
        if (fscanf(f, "%" SCNd64, &rtc) != 1) rtc = 0;
        fclose(f);
        if (zap_clock_is_set(rtc) && std::abs(now_us(CLOCK_REALTIME) / 1000000 - rtc) < 3600) return true;
    }
    return false;
}

void clock_start() {
    if (FILE* const f = fopen("clock", "re")) {
        char id[64];
        int64_t lent = 0;
        if (fscanf(f, "%63s %" SCNd64, id, &lent) == 2 && id == boot_id()) {
            s_lent_us = lent;
            s_right = lent == 0;
        }
        fclose(f);
    }
}

// Once right, always right: the kernel trusts a clock no longer after some hours without a network. Its flag alone does not
// say that nobody keeps the clock: systemd-timesyncd leaves it set where the battery clock runs in local time.
static bool system_time_right() {
    if (s_right) return true;
    timex t{};
    // glibc asks by clock_adjtime, which an older Docker forbids; and when the other is forbidden too, believe the system.
    if ((adjtimex(&t) >= 0 || syscall(SYS_adjtimex, &t) >= 0) && (t.status & STA_UNSYNC) && t.maxerror >= 16000000) {
        static std::atomic<int64_t> look{0};   // a battery clock can come later: its driver is loaded after the hub's start
        const int64_t now = now_us(CLOCK_BOOTTIME);
        if (now < look) return false;
        look = now + 10 * 1000000;
        if (!battery_clock()) return false;
    }
    if (!s_right.exchange(true)) remember(0);
    return true;
}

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
    remember(s_lent_us);
    return 0;
}
