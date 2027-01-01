// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// znp -- a Zigbee stick with TI's coordinator firmware (Z-Stack 3.x.0: CC2652, CC1352; 3.0.x: CC2538) on a serial port.
// A frame is FE, length, two command bytes, data, checksum. A request (0x2s) gets one answer (0x6s) at once; what
// happens on the air comes later by itself as an event (0x4s).
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace znp {

enum : uint8_t { SYS = 0x01, AF = 0x04, ZDO = 0x05, UTIL = 0x07, APP_CNF = 0x0F };   // subsystem, the low bits of cmd0
inline constexpr uint8_t kEvent = 0x40;
inline constexpr size_t  kMaxData = 250;

struct Frame {
    uint8_t cmd0 = 0, cmd1 = 0, len = 0;
    uint8_t data[kMaxData];
};

// Data on its way out. Too much for one frame sets `bad`; call() refuses it.
struct Out {
    uint8_t b[kMaxData];
    uint8_t n = 0;
    bool    bad = false;
    Out& bytes(const void* p, size_t len) {
        if (len > kMaxData - n) { bad = true; return *this; }
        if (len) std::memcpy(b + n, p, len);
        n = static_cast<uint8_t>(n + len);
        return *this;
    }
    Out& u8(uint8_t v) { return bytes(&v, 1); }
    Out& u16(uint16_t v) { return u8(static_cast<uint8_t>(v)).u8(static_cast<uint8_t>(v >> 8)); }
    Out& u32(uint32_t v) { return u16(static_cast<uint16_t>(v)).u16(static_cast<uint16_t>(v >> 16)); }
    Out& u64(uint64_t v) { return u32(static_cast<uint32_t>(v)).u32(static_cast<uint32_t>(v >> 32)); }
};

// Data that came in. Reading past its end gives zeros and sets `bad`.
struct In {
    const uint8_t* p;
    size_t         n;
    bool           bad = false;
    In(const uint8_t* data, size_t len) : p(data), n(len) {}
    explicit In(const Frame& f) : p(f.data), n(f.len) {}
    const uint8_t* bytes(size_t len) {
        if (len > n) { bad = true; n = 0; return nullptr; }
        const uint8_t* at = p;
        p += len;
        n -= len;
        return at;
    }
    uint8_t  u8() { const uint8_t* at = bytes(1); return at ? *at : 0; }
    uint16_t u16() { const uint16_t lo = u8(); return static_cast<uint16_t>(lo | u8() << 8); }
    uint32_t u32() { const uint32_t lo = u16(); return lo | static_cast<uint32_t>(u16()) << 16; }
    uint64_t u64() { const uint64_t lo = u32(); return lo | static_cast<uint64_t>(u32()) << 32; }
};

// Finds frames in the byte stream. After noise or a damaged frame it looks again from the next byte, so a stray FE
// does not swallow the good frame behind it.
class Parser {
public:
    // false: full, take frames out with next() first. Never when next() is called until it says false.
    bool feed(uint8_t byte) {
        if (n_ == sizeof buf_) return false;
        buf_[n_++] = byte;
        return true;
    }
    bool next(Frame& out) {
        for (;;) {
            size_t at = 0;
            while (at < n_ && buf_[at] != 0xFE) at++;
            drop(at);
            if (n_ < 2) return false;
            if (buf_[1] > kMaxData) { drop(1); continue; }
            const size_t need = buf_[1] + 5u;
            if (n_ < need) return false;
            uint8_t sum = 0;
            for (size_t i = 1; i < need; i++) sum ^= buf_[i];   // the checksum byte itself makes it 0
            if (sum) { drop(1); continue; }
            out.len = buf_[1];
            out.cmd0 = buf_[2];
            out.cmd1 = buf_[3];
            std::memcpy(out.data, buf_ + 4, out.len);
            drop(need);
            return true;
        }
    }
    bool empty() const { return n_ == 0; }
    void clear() { n_ = 0; }
private:
    void drop(size_t k) { if (k) std::memmove(buf_, buf_ + k, n_ -= k); }
    uint8_t buf_[kMaxData + 5];
    size_t  n_ = 0;
};

// The network a stick keeps, from its own record of it (NV item NIB), read without starting its radio. The record is
// a C struct of the firmware, 110 bytes packed or 116 with padding; any other size is not known here.
struct Network {
    uint16_t pan = 0xFFFF;
    uint8_t  ext[8] = {};
    uint8_t  channel = 0;
    bool     there() const { return pan < 0xFFFE && (pan || (channel >= 11 && channel <= 26)); }   // all zeros: an empty record
};
inline bool read_nib(const uint8_t* d, size_t len, Network& out) {
    if (len != 110 && len != 116) return false;
    const bool pad = len == 116;
    out.channel = d[pad ? 24 : 22];
    const size_t pan = pad ? 36 : 33;
    out.pan = static_cast<uint16_t>(d[pan] | d[pan + 1] << 8);
    std::memcpy(out.ext, d + (pad ? 57 : 53), 8);
    return true;
}

// Which part of what was asked a device's answer is about: the endpoint of a Simple_Desc_rsp, the first row of a
// Mgmt_Lqi_rsp or Mgmt_Rtg_rsp. An answer that comes late must not pass for the next one's. -1: it does not say.
inline int answer_part(const Frame& f) {
    if (f.cmd1 != 0x84 && f.cmd1 != 0xB1 && f.cmd1 != 0xB2) return -1;
    In in(f);
    in.u16();
    const bool failed = in.u8() != 0;
    if (f.cmd1 == 0x84) { in.u16(); if (in.u8() == 0) return -1; } else in.u8();
    const uint8_t part = in.u8();
    return in.bad || failed ? -1 : part;
}

// Which of these ports (names in /dev/serial/by-id) has the Zigbee stick? The one whose name says so, else the only one.
// Never a guess between two: opening a port resets some devices. "" = cannot say.
inline std::string pick_port(const std::vector<std::string>& names) {
    static constexpr const char* kSticks[] = {"zigbee", "zig-a-zig", "zigstar", "slzb", "cc2538", "cc2652", "cc1352"};
    std::string found;
    int n = 0;
    for (const std::string& name : names) {
        std::string low = name;
        for (char& c : low) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        for (const char* s : kSticks) if (low.find(s) != std::string::npos) { found = name; n++; break; }
    }
    return n == 1 ? found : n == 0 && names.size() == 1 ? names[0] : "";
}

// ── The port (znp_port.cpp) ──────────────────────────────────────────────
enum class Open { OK, NOT_FOUND, DENIED, BUSY };
// Opens the port for this program alone and starts reading it; `event` gets every event, on the reading task.
// `lost` runs there once, when the port is gone (stick pulled out).
Open open(const char* path, void (*event)(const Frame&), void (*lost)());
// A request and its answer. false: too long, the stick refused the command, did not answer in time, or is gone.
bool call(uint8_t subsystem, uint8_t cmd, const Out& data, Frame& answer, int timeout_ms = 6000);
void send_event(uint8_t subsystem, uint8_t cmd, const Out& data);   // a command without an answer (reset)
void wake_bootloader();   // a stick that waits in its bootloader starts its firmware
void pull_reset();        // through DTR and RTS, as USB sticks wire them

}  // namespace znp
