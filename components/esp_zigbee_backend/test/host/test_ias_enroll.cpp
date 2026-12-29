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
        Fake f; f.reads = {st(1, 0x1111), st(1, kCoord)};
        expect("enrolled to another CIE (moved from z2m): write + response, enrolled once the CIE is ours",
               f.run() == Result::Enrolled &&
                   f.log == std::vector<std::string>{"read", "write", "wait500", "rsp", "wait500", "read"});
    }
    {   // C11 fix round 2 (M-2): zoneState 1 with the old coordinator's CIE is not enrolled to this hub.
        Fake f; f.reads = {st(1, 0x1111)};
        expect("foreign CIE kept after the write: not enrolled (repair at the next frame), never 'Enrolled'",
               f.run() == Result::NotEnrolled && f.log[1] == "write" && f.log[3] == "rsp" && f.next == 21);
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

    // ── C11 fix round 1: every IAS endpoint, at interview and in the repair at the next frame ──
    // A two-zone device (ep 1 ssIasZone, ep 2 genOnOff only, ep 3 ssIasZone).
    ZapDevice two{};
    two.endpoint_count = 3;
    two.endpoints[0] = 1; two.clusters[0][0] = 0x0000; two.clusters[0][1] = 0x0500;
    two.endpoints[1] = 2; two.clusters[1][0] = 0x0006;
    two.endpoints[2] = 3; two.clusters[2][0] = 0x0500;
    ZapDevice none{};
    none.endpoint_count = 1; none.endpoints[0] = 1; none.clusters[0][0] = 0x0006;
    {
        uint8_t eps[8];
        expect("ias_endpoints: both zones, in order", zhc_ias::ias_endpoints(two, eps) == 2 && eps[0] == 1 && eps[1] == 3);
        expect("ias_endpoints: none", zhc_ias::ias_endpoints(none, eps) == 0);
    }
    {   // I-1: the repair writes the CIE address and the enroll response to every zone.
        std::vector<std::string> log;
        const auto r = zhc_ias::repair_cie(two,
            [&](uint8_t ep) { log.push_back("write" + std::to_string(ep)); return true; },
            [&](uint8_t ep) { log.push_back("rsp" + std::to_string(ep)); return true; });
        expect("repair: every IAS endpoint, write then response", r == zhc_ias::Repair::Done &&
               log == std::vector<std::string>{"write1", "rsp1", "write3", "rsp3"});
    }
    {
        std::vector<std::string> log;
        const auto r = zhc_ias::repair_cie(two,
            [&](uint8_t ep) { log.push_back("write" + std::to_string(ep)); return ep != 3; },
            [&](uint8_t ep) { log.push_back("rsp" + std::to_string(ep)); return true; });
        expect("repair: a send not queued keeps the flag (next frame again)", r == zhc_ias::Repair::Retry &&
               log == std::vector<std::string>{"write1", "rsp1", "write3"});
    }
    {
        const auto r = zhc_ias::repair_cie(two, [](uint8_t) { return true; }, [](uint8_t) { return false; });
        expect("repair: an enroll response not queued keeps the flag", r == zhc_ias::Repair::Retry);
    }
    {
        int calls = 0;
        const auto r = zhc_ias::repair_cie(none, [&](uint8_t) { ++calls; return true; }, [&](uint8_t) { ++calls; return true; });
        expect("repair: no IAS endpoint, nothing sent, flag dropped", r == zhc_ias::Repair::NoZone && calls == 0);
    }
    {
        std::vector<int> eps;
        zhc_ias::for_each_zone(two, [&](uint8_t ep) { eps.push_back(ep); });
        zhc_ias::for_each_zone(none, [&](uint8_t) { eps.push_back(-1); });
        expect("status read: every IAS endpoint, none on a device without one", eps == std::vector<int>{1, 3});
    }
    // The interview loop (enroll_all): which endpoints, and when the device goes to the repair.
    using Seq = std::vector<Result>;
    struct Loop {
        std::vector<int> eps;
        bool run(const ZapDevice& d, uint64_t coord, bool awake, Seq results, bool preempted = false) {
            size_t i = 0;
            return zhc_ias::enroll_all(d, coord, awake,
                [&](uint8_t ep) { eps.push_back(ep); return results[i < results.size() ? i++ : results.size() - 1]; },
                [&] { return preempted; });
        }
    };
    {
        Loop l;
        expect("loop: both zones enrolled, no repair", !l.run(two, kCoord, true, {Result::Enrolled, Result::AlreadyEnrolled}) &&
               l.eps == std::vector<int>{1, 3});
    }
    for (Result bad : {Result::NoAnswer, Result::NotEnrolled, Result::NotSent}) {
        Loop l;
        expect("loop: second zone not enrolled -> repair, both tried",
               l.run(two, kCoord, true, {Result::Enrolled, bad}) && l.eps == std::vector<int>{1, 3});
    }
    {
        Loop l;
        expect("loop: first zone unanswered -> repair, the second still tried",
               l.run(two, kCoord, true, {Result::NoAnswer, Result::Enrolled}) && l.eps == std::vector<int>{1, 3});
    }
    {
        Loop l;
        expect("loop: unanswered while another device announced -> stop, repair",
               l.run(two, kCoord, true, {Result::NoAnswer, Result::Enrolled}, true) && l.eps == std::vector<int>{1});
    }
    {
        Loop l;
        expect("loop: an answering device is not cut short by another's announce (M-4)",
               !l.run(two, kCoord, true, {Result::Enrolled, Result::Enrolled}, true) && l.eps == std::vector<int>{1, 3});
    }
    {
        Loop l;
        expect("loop: no coordinator address yet -> repair, nothing sent", l.run(two, 0, true, {Result::Enrolled}) && l.eps.empty());
    }
    {
        Loop l;
        expect("loop: no identity (asleep through the Basic read) -> repair, nothing sent (I-2)",
               l.run(two, kCoord, false, {Result::Enrolled}) && l.eps.empty());
    }
    {
        Loop l;
        expect("loop: no IAS endpoint -> nothing, no repair", !l.run(none, kCoord, true, {Result::NoAnswer}) &&
               !l.run(none, kCoord, false, {Result::NoAnswer}) && !l.run(none, 0, true, {Result::NoAnswer}) && l.eps.empty());
    }
    std::printf("%s (%d failed)\n", g_fail ? "FAILED" : "OK", g_fail);
    return g_fail ? 1 : 0;
}
