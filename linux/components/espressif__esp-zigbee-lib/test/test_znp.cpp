// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// znp.h: frames out of a noisy byte stream, data read past its end, the network record.
#include "../znp.h"

#include <cstdio>
#include <string>
#include <vector>

using znp::Frame;
static int bad = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static std::vector<uint8_t> frame(uint8_t c0, uint8_t c1, std::vector<uint8_t> d) {
    std::vector<uint8_t> f{0xFE, static_cast<uint8_t>(d.size()), c0, c1};
    f.insert(f.end(), d.begin(), d.end());
    uint8_t x = 0;
    for (size_t i = 1; i < f.size(); i++) x ^= f[i];
    f.push_back(x);
    return f;
}
// The commands found, as "cmd1:length ..."
static std::string found(const std::vector<uint8_t>& in) {
    znp::Parser p;
    Frame f;
    std::string out;
    for (const uint8_t b : in) {
        CHECK(p.feed(b));   // the reader never leaves it full
        while (p.next(f)) out += std::to_string(f.cmd1) + ":" + std::to_string(f.len) + " ";
    }
    return out;
}
static std::vector<uint8_t> join(std::initializer_list<std::vector<uint8_t>> l) {
    std::vector<uint8_t> o;
    for (const auto& v : l) o.insert(o.end(), v.begin(), v.end());
    return o;
}

int main() {
    const auto a = frame(0x61, 1, {7, 8}), b = frame(0x45, 2, {}), big = frame(0x44, 3, std::vector<uint8_t>(250, 0xFE));
    CHECK(found(a) == "1:2 ");
    CHECK(found(join({a, b, big, a})) == "1:2 2:0 3:250 1:2 ");
    CHECK(found(join({{0, 0x55, 0xEF}, a})) == "1:2 ");            // the noise of a stick that starts
    CHECK(found(join({{0xFE}, a})) == "1:2 ");                     // a lone start byte: its "length" 254 is none
    CHECK(found(join({{0xFE, 3}, a, b})) == "1:2 2:0 ");           // one that swallows the next frame, until its sum is wrong
    CHECK(found(join({{0xFE, 251}, a})) == "1:2 ");                // longer than a frame can be
    auto hurt = a;
    hurt[4] ^= 1;
    CHECK(found(join({hurt, b})) == "2:0 ");
    CHECK(found(std::vector<uint8_t>(1000, 0xFE)).empty());
    CHECK(found(std::vector<uint8_t>(a.begin(), a.end() - 1)).empty());

    const uint8_t d[] = {1, 2, 3};
    znp::In in(d, 3);
    CHECK(in.u16() == 0x0201 && !in.bad);
    CHECK(in.u16() == 3 && in.bad);                                // one byte short: zero, and said so
    CHECK(in.u64() == 0 && in.bytes(1) == nullptr);
    znp::In none(nullptr, 0);
    CHECK(none.bytes(0) == nullptr && !none.bad);

    znp::Out o;
    o.u16(0x0201).u32(0x06050403).u64(0x0E0D0C0B0A090807ULL);
    bool in_order = o.n == 14;
    for (uint8_t i = 0; i < o.n; i++) in_order &= o.b[i] == i + 1;
    CHECK(in_order && !o.bad);
    const std::vector<uint8_t> much(237);
    CHECK(o.bytes(much.data(), much.size()).bad && o.n == 14);     // 251 in all: refused whole

    std::vector<uint8_t> n(116);
    n[24] = 15; n[36] = 0x62; n[37] = 0x1A; n[57] = 0xDD; n[64] = 0xEE;
    znp::Network w;
    CHECK(znp::read_nib(n.data(), n.size(), w) && w.channel == 15 && w.pan == 0x1A62 && w.ext[0] == 0xDD && w.ext[7] == 0xEE && w.there());
    n.assign(110, 0);
    n[22] = 20; n[33] = 0xFF; n[34] = 0xFF; n[53] = 1; n[60] = 2;
    CHECK(znp::read_nib(n.data(), n.size(), w) && w.channel == 20 && w.ext[0] == 1 && w.ext[7] == 2 && !w.there());
    CHECK(!znp::read_nib(n.data(), 109, w));
    CHECK(!znp::Network{}.there());
    w = {};
    w.pan = 0;
    CHECK(!w.there());                                             // an empty record
    w.channel = 11;
    CHECK(w.there());                                              // 0 is a PAN id like any other

    znp::Frame f;
    const auto part = [&](uint8_t cmd1, std::vector<uint8_t> d) {
        f.cmd0 = 0x45; f.cmd1 = cmd1; f.len = static_cast<uint8_t>(d.size());
        std::copy(d.begin(), d.end(), f.data);
        return znp::answer_part(f);
    };
    CHECK(part(0x84, {0x21, 0x4A, 0, 0x21, 0x4A, 8, 242, 0xE0, 0xA1, 0x61, 0, 0, 0, 0}) == 242);
    CHECK(part(0x84, {0x21, 0x4A, 0x82, 0x21, 0x4A, 0}) == -1);    // refused: does not say for which endpoint
    CHECK(part(0x84, {0x21, 0x4A, 0, 0x21, 0x4A, 8}) == -1);       // cut off
    CHECK(part(0xB1, {0, 0, 0, 7, 3, 3}) == 3);                    // rows from 3
    CHECK(part(0xB2, {0, 0, 0, 9, 4, 2}) == 4);                    // the same in the answer with routes
    CHECK(part(0x85, {0x21, 0x4A, 0, 0x21, 0x4A, 1, 1}) == -1);

    znp::Parser late;
    CHECK(late.empty() && late.feed(0xFE) && late.feed(200) && !late.next(f) && !late.empty());
    late.clear();                                                  // a pause: that was no frame
    for (const uint8_t b : a) late.feed(b);
    CHECK(late.next(f) && f.len == a.size() - 5);
    const std::string cc = "usb-Texas_Instruments_CC2538_USB_CDC-if00", board = "usb-1a86_USB_Single_Serial_1-if00";
    const std::string sonoff = "usb-ITead_Sonoff_Zigbee_3.0_USB_Dongle_Plus_1-if00-port0";
    CHECK(znp::pick_port({}).empty());
    CHECK(znp::pick_port({board}) == board);                       // the only one, whatever its name
    CHECK(znp::pick_port({board, cc}) == cc && znp::pick_port({sonoff, board}) == sonoff);
    CHECK(znp::pick_port({board, board}).empty());                 // two that do not say what they are
    CHECK(znp::pick_port({cc, sonoff, board}).empty());            // two sticks
    std::puts(bad ? "FAILED" : "ok");
    return bad != 0;
}
