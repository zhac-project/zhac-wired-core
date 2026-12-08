// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// C11: IAS zone enrolment at interview (esp_zb_ias_enroll.h), zigbee-herdsman's sequence
// (controller/model/device.ts interviewInternal): read iasCieAddr + zoneState; enrolled to this coordinator ->
// nothing; else write iasCieAddr, wait 500 ms, auto-enroll response (zone 23), then read zoneState every 500 ms,
// 20 times, until it is 1. The hub never fails the interview on it (herdsman does): a device that does not answer
// or does not enrol is handed to the repair at its next frame.
#include "../../esp_zb_ias_enroll.h"

#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

namespace {
constexpr uint64_t kCoord = 0x30EDA0FFFEF43DD6ull;
struct Fake {
    std::vector<std::string> log;
    std::vector<zhc_ias::State> reads;   // answers in order; past the end: the last one
    size_t next = 0;
    bool write_ok = true, rsp_ok = true, wait_ok = true;
    uint32_t waited = 0;
    zhc_ias::Result run() {
        return zhc_ias::enroll(kCoord,
            [&] { log.push_back("read"); const auto s = reads[next < reads.size() ? next : reads.size() - 1]; next++; return s; },
            [&] { log.push_back("write"); return write_ok; },
            [&] { log.push_back("rsp"); return rsp_ok; },
            [&](uint32_t ms) { waited += ms; log.push_back("wait" + std::to_string(ms)); return wait_ok; });
    }
};
zhc_ias::State st(uint8_t zone, uint64_t cie) { return zhc_ias::State{true, cie, zone}; }
const zhc_ias::State kNoAnswer{false, 0, 0};
}  // namespace

int main() {
    using zhc_ias::Result;
    {
        Fake f; f.reads = {st(1, kCoord)};
        expect("enrolled to this coordinator: one read, nothing written", f.run() == Result::AlreadyEnrolled &&
               f.log == std::vector<std::string>{"read"});
    }
    {
        Fake f; f.reads = {st(1, 0x1111)};
        expect("enrolled to another CIE: enrolled again", f.run() == Result::Enrolled && f.log.size() > 1 && f.log[1] == "write");
    }
    {
        Fake f; f.reads = {st(0, 0), st(0, kCoord), st(1, kCoord)};
        expect("not enrolled: write, 500 ms, enroll response, read every 500 ms until zoneState 1",
               f.run() == Result::Enrolled &&
                   f.log == std::vector<std::string>{"read", "write", "wait500", "rsp", "wait500", "read", "wait500", "read"});
    }
    {
        Fake f; f.reads = {st(0, 0)};
        expect("never enrols: 20 reads after the response, then given up", f.run() == Result::NotEnrolled && f.next == 21 &&
               f.waited == 500 + 20 * 500);
    }
    {
        Fake f; f.reads = {kNoAnswer};
        expect("asleep (no answer to the first read): nothing written, interview goes on",
               f.run() == Result::NoAnswer && f.log == std::vector<std::string>{"read"});
    }
    {
        Fake f; f.reads = {st(0, 0), kNoAnswer};
        expect("asleep after the response: stops at the first unanswered read", f.run() == Result::NoAnswer && f.next == 2);
    }
    {
        Fake f; f.reads = {st(0, 0)}; f.write_ok = false;
        expect("write not sent: no response, not sent", f.run() == Result::NotSent && f.log.back() == "write");
    }
    {
        Fake f; f.reads = {st(0, 0)}; f.wait_ok = false;
        expect("cut short (another device announced): stops after the wait", f.run() == Result::NoAnswer &&
               f.log == std::vector<std::string>{"read", "write", "wait500"});
    }
    expect("herdsman's zone id", zhc_ias::kZoneId == 23);
    std::printf("%s (%d failed)\n", g_fail ? "FAILED" : "OK", g_fail);
    return g_fail ? 1 : 0;
}
