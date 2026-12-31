// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "znp.h"

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace znp {

static const char* TAG = "znp";
static int s_fd = -1;
static void (*s_event)(const Frame&) = nullptr;
static void (*s_lost)() = nullptr;

static std::mutex              s_one;   // one request at a time: the protocol has no numbers to tell answers apart
static std::mutex              s_m;     // the fields below
static std::condition_variable s_cv;
static uint8_t s_want0 = 0, s_want1 = 0;   // the answer waited for; 0 = none
static bool    s_have = false, s_refused = false, s_dead = false;
static Frame   s_answer;

// ZHAC_RADIO_TRACE=1: every frame in the log. Not the data of stored items: the network key is one of them.
static void trace(const char* way, uint8_t cmd0, uint8_t cmd1, const uint8_t* d, size_t n) {
    static const bool on = std::getenv("ZHAC_RADIO_TRACE") != nullptr;
    if (!on) return;
    const bool nv = (cmd0 & 0x1F) == SYS && (cmd1 == 0x07 || cmd1 == 0x08 || cmd1 == 0x09 || cmd1 == 0x1C || cmd1 == 0x1D);
    const size_t show = nv && n > 2 ? 2 : n;
    char hex[2 * kMaxData + 1] = "";
    for (size_t i = 0; i < show; i++) std::snprintf(hex + 2 * i, 3, "%02x", d[i]);
    ESP_LOGI(TAG, "%s %02x %02x %s%s", way, cmd0, cmd1, hex, show < n ? "..." : "");
}

static bool write_all(const uint8_t* p, size_t n) {
    while (n) {
        const ssize_t k = ::write(s_fd, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0 && errno == EAGAIN) {   // a stick that hangs takes nothing more: do not wait for it for ever
            pollfd out{s_fd, POLLOUT, 0};
            if (::poll(&out, 1, 2000) > 0) continue;
        }
        if (k <= 0) return false;
        p += k;
        n -= static_cast<size_t>(k);
    }
    return true;
}

static bool write_frame(uint8_t cmd0, uint8_t cmd1, const Out& d) {
    if (d.bad) return false;
    uint8_t f[kMaxData + 5] = {0xFE, d.n, cmd0, cmd1};
    std::memcpy(f + 4, d.b, d.n);
    uint8_t sum = 0;
    for (size_t i = 1; i < d.n + 4u; i++) sum ^= f[i];
    f[d.n + 4] = sum;
    trace(">", cmd0, cmd1, d.b, d.n);
    return write_all(f, d.n + 5u);
}

static void take(const Frame& f) {
    trace("<", f.cmd0, f.cmd1, f.data, f.len);
    if ((f.cmd0 & 0xE0) == kEvent) { s_event(f); return; }
    if ((f.cmd0 & 0xE0) != 0x60) return;
    const std::lock_guard l(s_m);
    if (!s_want0) return;   // came after its request had given up
    if (f.cmd0 == s_want0 && f.cmd1 == s_want1) s_answer = f;
    // 60 00: the firmware does not know the command. Its data: error, then the request's two command bytes.
    else if (f.cmd0 == 0x60 && f.cmd1 == 0 && f.len >= 3 && f.data[1] == (s_want0 ^ 0x40) && f.data[2] == s_want1) s_refused = true;
    else return;
    s_have = true;
    s_want0 = 0;
    s_cv.notify_all();
}

static void task_read(void*) {
    static Parser parser;
    static Frame  frame;
    for (;;) {
        // The bytes of a frame come without a pause. What is left after one is noise, and would swallow the next answer.
        pollfd in{s_fd, POLLIN, 0};
        if (::poll(&in, 1, parser.empty() ? -1 : 200) == 0) { parser.clear(); continue; }
        uint8_t b[256];
        const ssize_t n = ::read(s_fd, b, sizeof b);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; i++) {
            parser.feed(b[i]);
            while (parser.next(frame)) take(frame);
        }
    }
    ESP_LOGE(TAG, "the stick is gone");
    {
        const std::lock_guard l(s_m);
        s_dead = true;
        s_cv.notify_all();
    }
    {
        const std::lock_guard one(s_one);   // whoever waited in call() is out now
        ::close(s_fd);                      // else the stick comes back under another name: ttyUSB1
        s_fd = -1;
    }
    s_lost();
    vTaskDelete(nullptr);
}

Open open(const char* path, void (*event)(const Frame&), void (*lost)()) {
    s_fd = ::open(path, O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
    if (s_fd < 0) {
        ESP_LOGE(TAG, "%s: %s", path, std::strerror(errno));
        return errno == EBUSY ? Open::BUSY : errno == EACCES || errno == EPERM ? Open::DENIED : Open::NOT_FOUND;
    }
    termios t{};
    if (::flock(s_fd, LOCK_EX | LOCK_NB) != 0 || ::ioctl(s_fd, TIOCEXCL) != 0 || ::tcgetattr(s_fd, &t) != 0) {
        const bool busy = errno == EWOULDBLOCK;   // else no serial port at all
        ESP_LOGE(TAG, "%s: %s", path, busy ? "in use by another program" : std::strerror(errno));
        ::close(s_fd);
        s_fd = -1;
        return busy ? Open::BUSY : Open::NOT_FOUND;
    }
    ::cfmakeraw(&t);
    ::cfsetspeed(&t, B115200);
    t.c_cflag |= CLOCAL | CREAD;
    t.c_cflag &= ~static_cast<tcflag_t>(CRTSCTS | CSTOPB);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    ::tcsetattr(s_fd, TCSANOW, &t);
    ::tcflush(s_fd, TCIOFLUSH);
    s_event = event;
    s_lost = lost;
    // shortcut: the port stays open until the program ends, also after a stick was refused; close it when sticks can be changed on a running hub.
    return xTaskCreate(task_read, "TaskStick", 8192, nullptr, 6, nullptr) == pdPASS ? Open::OK : Open::NOT_FOUND;
}

bool call(uint8_t subsystem, uint8_t cmd, const Out& data, Frame& answer, int timeout_ms) {
    const std::lock_guard one(s_one);
    std::unique_lock l(s_m);
    if (s_dead) return false;
    s_want0 = static_cast<uint8_t>(0x60 | subsystem);
    s_want1 = cmd;
    s_have = s_refused = false;
    l.unlock();
    const bool sent = write_frame(static_cast<uint8_t>(0x20 | subsystem), cmd, data);
    l.lock();
    const bool in_time = sent && s_cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [] { return s_have || s_dead; }) && s_have;
    s_want0 = 0;
    if (!in_time || s_refused) {
        ESP_LOGW(TAG, "command %02x %02x: %s", subsystem, cmd,
                 data.bad ? "too long" : s_dead || !sent ? "the stick is gone" : in_time ? "not known to the stick's firmware" : "no answer");
        return false;
    }
    answer = s_answer;
    return true;
}

void send_event(uint8_t subsystem, uint8_t cmd, const Out& data) {
    const std::lock_guard one(s_one);
    write_frame(static_cast<uint8_t>(kEvent | subsystem), cmd, data);
}

void wake_bootloader() {
    const std::lock_guard one(s_one);
    const uint8_t start = 0xEF;
    write_all(&start, 1);
}

void pull_reset() {
    const auto line = [](int bits, bool on) { ::ioctl(s_fd, on ? TIOCMBIS : TIOCMBIC, &bits); };
    line(TIOCM_DTR | TIOCM_RTS, false);
    vTaskDelay(pdMS_TO_TICKS(150));
    line(TIOCM_RTS, true);
    vTaskDelay(pdMS_TO_TICKS(150));
    line(TIOCM_RTS, false);
    vTaskDelay(pdMS_TO_TICKS(150));
}

}  // namespace znp
