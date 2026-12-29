// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_ias_enroll -- IAS zone enrolment at interview, zigbee-herdsman's sequence (controller/model/device.ts,
// interviewInternal, for every endpoint with an ssIasZone input cluster; round 2026-12-07 C11):
//   1. read iasCieAddr + zoneState; enrolled (zoneState 1) to this coordinator: done, nothing written;
//   2. write iasCieAddr = the coordinator; wait 500 ms;
//   3. send the auto-enroll Zone Enroll Response {success, zone 23};
//   4. read zoneState every 500 ms, 20 times, until it is 1 with iasCieAddr = the coordinator.
// A zone sends its Zone Enroll Request only once its CIE address is written (ZCL trip-to-pair / auto-enroll-request),
// so without step 2 a device with no binding never enrols. herdsman fails the interview when a read goes unanswered
// or the zone never enrols; the hub does not (a sleeping sensor would never finish its interview): the caller hands
// such a device to the repair at its next frame (FIX_CIE: CIE write + enroll response while it is awake).
// Pure: the radio, the read's answer and the wait are hooks, so the sequence has a host test (test/host).
#pragma once

#include <cstdint>

#include "zap_common.h"

namespace zhc_ias {

constexpr uint8_t  kZoneId       = 23;    // herdsman's, auto enroll and answers alike
constexpr uint32_t kEnrollWaitMs = 500;   // CIE write -> enroll response, and between the zoneState reads
constexpr int      kStateReads   = 20;

struct State {
    bool     ok;           // the read was answered
    uint64_t cie;          // iasCieAddr, 0 = none
    uint8_t  zone_state;   // 1 = enrolled
};

enum class Result : uint8_t {
    AlreadyEnrolled,   // enrolled to this coordinator: nothing sent
    Enrolled,          // enrolled now (zoneState 1 and our CIE after the response)
    NotEnrolled,       // answered every read, never enrolled to us (herdsman: interview failed)
    NoAnswer,          // a read went unanswered, or the wait was cut short: asleep or gone
    NotSent,           // the radio would not take the write or the response
};

// read() -> State; write_cie() -> bool (queued); enroll_rsp() -> bool; wait(ms) -> bool (false = cut short).
template <class Read, class WriteCie, class EnrollRsp, class Wait>
Result enroll(uint64_t coordinator, Read&& read, WriteCie&& write_cie, EnrollRsp&& enroll_rsp, Wait&& wait) {
    const State before = read();
    if (!before.ok) return Result::NoAnswer;
    if (before.zone_state == 1 && before.cie == coordinator) return Result::AlreadyEnrolled;
    if (!write_cie()) return Result::NotSent;
    if (!wait(kEnrollWaitMs)) return Result::NoAnswer;
    if (!enroll_rsp()) return Result::NotSent;
    for (int i = 0; i < kStateReads; ++i) {
        if (!wait(kEnrollWaitMs)) return Result::NoAnswer;
        const State after = read();
        if (!after.ok) return Result::NoAnswer;
        // Enrolled to THIS hub only: zoneState 1 with another CIE (a zone moved from another coordinator that kept
        // its old address) is not, its alarms go there (C11 fix round 2, M-2; herdsman checks zoneState only).
        if (after.zone_state == 1 && after.cie == coordinator) return Result::Enrolled;
    }
    return Result::NotEnrolled;
}

// Every endpoint with an ssIasZone input cluster, in endpoint order (herdsman enrols each: device.ts:1115 runs inside
// the endpoint loop). Returns the count; `out` holds up to 8.
inline uint8_t ias_endpoints(const ZapDevice& d, uint8_t out[8]) {
    uint8_t n = 0;
    for (uint8_t e = 0; e < d.endpoint_count && e < 8; e++)
        for (uint8_t c = 0; c < ZAP_CLUSTERS_PER_EP; c++)
            if (d.clusters[e][c] == 0x0500) { out[n++] = d.endpoints[e]; break; }
    return n;
}

// fn(ep) for each of them.
template <class Fn>
void for_each_zone(const ZapDevice& d, Fn&& fn) {
    uint8_t eps[8];
    const uint8_t n = ias_endpoints(d, eps);
    for (uint8_t i = 0; i < n; i++) fn(eps[i]);
}

// The interview's step 6 over the device's zones: enroll_ep(ep) -> Result (enroll() on that endpoint);
// preempted() -> bool (another device announced). True = hand the device to the repair at its next frame (FIX_CIE).
// Not awake (no identity: the Basic read went unanswered) or no coordinator address yet: nothing is sent, the repair
// does it (herdsman enrols whatever the Basic read gave, device.ts:1108-1116). Another device's announce stops the
// loop only once this device stopped answering: an awake device finishes its zones.
template <class EnrollEp, class Preempted>
bool enroll_all(const ZapDevice& d, uint64_t coordinator, bool awake, EnrollEp&& enroll_ep, Preempted&& preempted) {
    uint8_t eps[8];
    const uint8_t n = ias_endpoints(d, eps);
    if (!n) return false;
    if (!awake || !coordinator) return true;
    bool repair = false;
    for (uint8_t i = 0; i < n; i++) {
        const Result r = enroll_ep(eps[i]);
        if (r != Result::AlreadyEnrolled && r != Result::Enrolled) repair = true;
        if (r == Result::NoAnswer && preempted()) break;
    }
    return repair;
}

// The repair at the device's next frame (FIX_CIE), on every zone: write_cie(ep) and enroll_rsp(ep) -> bool (queued;
// they never wait: the stack task runs this). Done = every send queued, drop the flag; Retry = keep it.
enum class Repair : uint8_t { NoZone, Done, Retry };
template <class WriteCie, class EnrollRsp>
Repair repair_cie(const ZapDevice& d, WriteCie&& write_cie, EnrollRsp&& enroll_rsp) {
    uint8_t eps[8];
    const uint8_t n = ias_endpoints(d, eps);
    if (!n) return Repair::NoZone;
    bool all = true;
    for (uint8_t i = 0; i < n; i++) {   // a write not queued: no response to that zone
        if (!write_cie(eps[i]) || !enroll_rsp(eps[i])) all = false;
    }
    return all ? Repair::Done : Repair::Retry;
}

}  // namespace zhc_ias
