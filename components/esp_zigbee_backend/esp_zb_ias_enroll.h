// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_ias_enroll -- IAS zone enrolment at interview, zigbee-herdsman's sequence (controller/model/device.ts,
// interviewInternal, for every endpoint with an ssIasZone input cluster; round 2026-12-07 C11):
//   1. read iasCieAddr + zoneState; enrolled (zoneState 1) to this coordinator: done, nothing written;
//   2. write iasCieAddr = the coordinator; wait 500 ms;
//   3. send the auto-enroll Zone Enroll Response {success, zone 23};
//   4. read zoneState every 500 ms, 20 times, until it is 1.
// A zone sends its Zone Enroll Request only once its CIE address is written (ZCL trip-to-pair / auto-enroll-request),
// so without step 2 a device with no binding never enrols. herdsman fails the interview when a read goes unanswered
// or the zone never enrols; the hub does not (a sleeping sensor would never finish its interview): the caller hands
// such a device to the repair at its next frame (FIX_CIE: CIE write + enroll response while it is awake).
// Pure: the radio, the read's answer and the wait are hooks, so the sequence has a host test (test/host).
#pragma once

#include <cstdint>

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
    Enrolled,          // enrolled now (zoneState 1 after the response)
    NotEnrolled,       // answered every read, never enrolled (herdsman: interview failed)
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
        if (after.zone_state == 1) return Result::Enrolled;
    }
    return Result::NotEnrolled;
}

}  // namespace zhc_ias
