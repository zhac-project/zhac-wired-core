// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Byte-exact tests for the ZCL frame builders.
//
// These frames are the highest-risk code in esp_zigbee_backend: a wrong
// reportable-change width or a misplaced manufacturer code shifts every
// following byte, and the failure mode on air is a device that silently
// ignores the record. Hardware cannot be assumed available; these can run
// anywhere.
//
// Expected bytes are derived from the ZCL spec (§2.4.9 write, §2.5.7 configure
// reporting) and cross-checked against the frames zhac-components' ZNP path
// builds for the same inputs -- the two radios must be byte-identical or the
// design doc's §6.6 parity claim is meaningless.
#include "../../esp_zb_zcl_frame.h"

#include <cstdio>
#include <cstring>
#include <vector>

static int g_fail = 0;

static void expect_bytes(const char* what, const uint8_t* got, size_t got_len,
                         const std::vector<uint8_t>& want) {
    bool ok = (got_len == want.size()) &&
              (std::memcmp(got, want.data(), want.size()) == 0);
    if (!ok) {
        g_fail++;
        std::printf("FAIL %s\n  want:", what);
        for (uint8_t b : want) std::printf(" %02x", b);
        std::printf("\n  got: ");
        for (size_t i = 0; i < got_len; i++) std::printf(" %02x", got[i]);
        std::printf("\n");
    } else {
        std::printf("ok   %s (%zu bytes)\n", what, got_len);
    }
}

static void expect_eq(const char* what, long got, long want) {
    if (got != want) {
        g_fail++;
        std::printf("FAIL %s: got %ld want %ld\n", what, got, want);
    } else {
        std::printf("ok   %s == %ld\n", what, want);
    }
}

int main() {
    using namespace zhc_zcl;
    uint8_t b[128];

    // ── change_width: the table that decides whether a trailing field exists
    expect_eq("width(bool 0x10) discrete",   change_width(0x10), 0);
    expect_eq("width(enum8 0x30) discrete",  change_width(0x30), 0);
    expect_eq("width(map8 0x18) discrete",   change_width(0x18), 0);
    expect_eq("width(u8 0x20)",              change_width(0x20), 1);
    expect_eq("width(u16 0x21)",             change_width(0x21), 2);
    expect_eq("width(s16 0x29)",             change_width(0x29), 2);
    expect_eq("width(u24 0x22)",             change_width(0x22), 3);
    expect_eq("width(u32 0x23)",             change_width(0x23), 4);
    expect_eq("width(float32 0x39)",         change_width(0x39), 4);
    expect_eq("width(string 0x42) unsupported", change_width(0x42), 0xFF);
    // Time of day / date / UTCTime: analog in herdsman's isAnalogDataType, 4 bytes (genTime time).
    expect_eq("width(ToD 0xE0)",             change_width(0xE0), 4);
    expect_eq("width(date 0xE1)",            change_width(0xE1), 4);
    expect_eq("width(UTC 0xE2)",             change_width(0xE2), 4);

    // ── Configure Reporting, UTCTime (genTime time 0x0000): the 4-byte change field follows.
    {
        size_t n = configure_report(b, sizeof(b), 0x12, 0x0000, 0xE2,
                                    /*min=*/60, /*max=*/3600, /*change=*/15,
                                    /*manu=*/0);
        expect_bytes("cfg_report genTime time (UTC, 4-byte change)", b, n,
                     {0x10, 0x12, 0x06,
                      0x00,               // direction
                      0x00, 0x00,         // attr 0x0000
                      0xE2,               // UTC
                      0x3C, 0x00,         // min 60
                      0x10, 0x0E,         // max 3600
                      0x0F, 0x00, 0x00, 0x00});   // change 15
    }

    // ── Configure Reporting, discrete attribute (onOff 0x0000, bool).
    // No reportable-change field at all -- the record ends after max_interval.
    {
        size_t n = configure_report(b, sizeof(b), 0x11, 0x0000, 0x10,
                                    /*min=*/0, /*max=*/300, /*change=*/0,
                                    /*manu=*/0);
        expect_bytes("cfg_report onOff (discrete, no change field)", b, n,
                     {0x10, 0x11, 0x06,
                      0x00,               // direction
                      0x00, 0x00,         // attr 0x0000
                      0x10,               // bool
                      0x00, 0x00,         // min 0
                      0x2C, 0x01});       // max 300
    }

    // ── Configure Reporting, analog u16 (temperature 0x0000 on 0x0402),
    // reportable change 50 -> 2-byte trailing field.
    {
        size_t n = configure_report(b, sizeof(b), 0x12, 0x0000, 0x29,
                                    10, 600, 50, 0);
        expect_bytes("cfg_report temperature (s16, 2-byte change)", b, n,
                     {0x10, 0x12, 0x06,
                      0x00,
                      0x00, 0x00,
                      0x29,
                      0x0A, 0x00,         // min 10
                      0x58, 0x02,         // max 600
                      0x32, 0x00});       // change 50 LE
    }

    // ── Configure Reporting with a manufacturer code: the code goes BETWEEN
    // frame control and TSN, and FC gains bit 2.
    {
        size_t n = configure_report(b, sizeof(b), 0x13, 0x0055, 0x23,
                                    1, 60, 0x00000100, 0x115F);
        expect_bytes("cfg_report manu-specific (u32, 4-byte change)", b, n,
                     {0x14, 0x5F, 0x11, 0x13, 0x06,
                      0x00,
                      0x55, 0x00,
                      0x23,
                      0x01, 0x00,
                      0x3C, 0x00,
                      0x00, 0x01, 0x00, 0x00});
    }

    // Unsupported type must fail, not truncate.
    expect_eq("cfg_report rejects string type",
              (long)configure_report(b, sizeof(b), 1, 0, 0x42, 0, 1, 0, 0), 0);

    // ── Read Attributes: Basic manufacturerName + modelIdentifier.
    {
        const uint8_t attrs[] = {0x04, 0x00, 0x05, 0x00};
        size_t n = read_attributes(b, sizeof(b), 0x20, attrs, 2, 0);
        expect_bytes("read_attributes basic identity", b, n,
                     {0x10, 0x20, 0x00, 0x04, 0x00, 0x05, 0x00});
    }

    // ── Write Attributes, manufacturer-specific (the Aqara 0xFCC0 shape).
    {
        const uint8_t val[] = {0x01};
        size_t n = write_attribute(b, sizeof(b), 0x21, 0x0009, 0x20, val, 1,
                                   0x115F);
        expect_bytes("write_attribute lumi manu-specific", b, n,
                     {0x14, 0x5F, 0x11, 0x21, 0x02,
                      0x09, 0x00, 0x20, 0x01});
    }

    // ── Cluster-specific command, default-response disabled (flags bit0).
    {
        const uint8_t pl[] = {0xAA, 0xBB};
        size_t n = cluster_command(b, sizeof(b), 0x22, 0x0C, pl, 2, 0x01);
        expect_bytes("cluster_command with disable-default-response", b, n,
                     {0x11, 0x22, 0x0C, 0xAA, 0xBB});
    }
    {
        size_t n = cluster_command(b, sizeof(b), 0x23, 0x00, nullptr, 0, 0x00);
        expect_bytes("cluster_command no payload, default response on", b, n,
                     {0x01, 0x23, 0x00});
    }

    // Read / Write / Configure Reporting go out with the default response off, as herdsman's endpoint.read /
    // write / configureReporting send them (getOptionsWithDefaults(options, true, ...): FC bit 4; C9 review M5).

    // ── The reply path (C9): what a definition's reply asks for reaches the frame control.
    {
        // Salus iT600 syncResponse: herdsman commandResponse = cluster-specific, manufacturer code 0x1078 between
        // frame control and TSN, server to client, default response off.
        const uint8_t pl[] = {0x20, 0x00};
        size_t n = cluster_command(b, sizeof(b), 0x31, 0x81, pl, 2, 0x01 | 0x08, 0x1078);
        expect_bytes("reply: commandResponse with manufacturer code", b, n,
                     {0x1D, 0x78, 0x10, 0x31, 0x81, 0x20, 0x00});
        // SWV-ZF2 genTime: herdsman readResponse = profile-wide 0x01, server to client, default response off.
        const uint8_t rec[] = {0x00, 0x00, 0x00, 0xE2, 1, 2, 3, 4};
        n = cluster_command(b, sizeof(b), 0x42, 0x01, rec, sizeof(rec), 0x01 | 0x08 | 0x10 | 0x20);
        expect_bytes("reply: profile-wide read response", b, n,
                     {0x18, 0x42, 0x01, 0x00, 0x00, 0x00, 0xE2, 1, 2, 3, 4});
        expect_eq("reply: the manufacturer code needs room",
                  (long)cluster_command(b, 6, 1, 0x81, pl, 2, 0, 0x1078), 0);
    }

    // ── Capacity is respected rather than overrun.
    expect_eq("configure_report refuses a short buffer",
              (long)configure_report(b, 4, 1, 0, 0x23, 0, 1, 0, 0), 0);
    {
        uint8_t b[8];
        const size_t n = read_zone_status(b, sizeof(b), 0x21);
        expect_bytes("read_zone_status: zoneStatus alone, default response off", b, n, {0x10, 0x21, 0x00, 0x02, 0x00});
    }
    expect_eq("read_attributes refuses a short buffer",
              (long)read_attributes(b, 4, 1, (const uint8_t*)"\x01\x00", 1, 0x115F), 0);

    // ── parse_header: incoming frames, every length up to a full mfg header.
    // A cluster-specific frame with the manufacturer bit needs 5 bytes; the
    // 3-byte {0x05,0,0} once had its TSN read from zcl[3], past the frame.
    Header h{};
    const uint8_t mfg_cmd[] = {0x05, 0x34, 0x12, 0x07, 0x01};
    for (uint16_t n = 0; n < 5; n++)
        expect_eq("parse_header rejects a mfg frame shorter than 5", parse_header(mfg_cmd, n, &h), false);
    expect_eq("parse_header mfg frame",        parse_header(mfg_cmd, 5, &h), true);
    expect_eq("  mfg",        h.mfg, true);
    expect_eq("  mfg code",   h.mfg_code, 0x1234);
    expect_eq("  tsn",        h.tsn, 0x07);
    expect_eq("  cmd",        h.cmd, 0x01);
    expect_eq("  cluster cmd", h.cluster_specific, true);
    expect_eq("  hdr_len",    h.hdr_len, 5);
    const uint8_t plain[] = {0x18, 0x2A, 0x0A};
    for (uint16_t n = 0; n < 3; n++)
        expect_eq("parse_header rejects a frame shorter than 3", parse_header(plain, n, &h), false);
    expect_eq("parse_header plain frame",      parse_header(plain, 3, &h), true);
    expect_eq("  mfg",        h.mfg, false);
    expect_eq("  tsn",        h.tsn, 0x2A);
    expect_eq("  cmd",        h.cmd, 0x0A);
    expect_eq("  profile-wide", h.cluster_specific, false);
    expect_eq("  hdr_len",    h.hdr_len, 3);
    expect_eq("parse_header rejects null",     parse_header(nullptr, 5, &h), false);

    // ── IAS Zone enrollment (cluster 0x0500), as the ZNP path answers it
    const uint8_t enroll_req[] = {0x09, 0x33, 0x01, 0x0D, 0x00, 0x00, 0x00};  // S->C, tsn 0x33, Zone Enroll Request
    expect_eq("is_zone_enroll_request",          is_zone_enroll_request(0x0500, enroll_req, sizeof(enroll_req)), true);
    expect_eq("  not on another cluster",        is_zone_enroll_request(0x0006, enroll_req, sizeof(enroll_req)), false);
    const uint8_t status_note[] = {0x09, 0x34, 0x00, 0x01, 0x00};             // Zone Status Change Notification
    expect_eq("  not a status notification",     is_zone_enroll_request(0x0500, status_note, sizeof(status_note)), false);
    const uint8_t read_rsp[] = {0x18, 0x35, 0x01};                            // profile-wide cmd 0x01
    expect_eq("  not a profile-wide command 1",  is_zone_enroll_request(0x0500, read_rsp, sizeof(read_rsp)), false);
    expect_eq("  not a truncated frame",         is_zone_enroll_request(0x0500, enroll_req, 2), false);

    // C11: as zigbee-herdsman sends it -- enrollRsp {enrollrspcode 0, zoneid 23}, default response disabled.
    size_t n = zone_enroll_response(b, sizeof(b), 0x40, kIasZoneId);
    expect_bytes("zone_enroll_response success, zone 23 (herdsman), no default response", b, n,
                 {0x11, 0x40, 0x00, 0x00, 0x17});
    n = read_ias_state(b, sizeof(b), 0x42);
    expect_bytes("read iasCieAddr + zoneState", b, n, {0x10, 0x42, 0x00, 0x10, 0x00, 0x00, 0x00});
    {   // The answer: records in any order, a failed one carries no value.
        IasState st{};
        const uint8_t rsp[] = {0x18, 0x42, 0x01, 0x00, 0x00, 0x00, 0x30, 0x01,
                               0x10, 0x00, 0x00, 0xF0, 0xD6, 0x3D, 0xF4, 0xFE, 0xFF, 0xA0, 0xED, 0x30};
        expect_eq("ias state: parsed", parse_ias_state(rsp, sizeof(rsp), &st), true);
        expect_eq("  zoneState enrolled", st.zone_state, 1);
        expect_eq("  CIE address", st.cie == 0x30EDA0FFFEF43DD6ull, true);
        const uint8_t blank[] = {0x18, 0x43, 0x01, 0x10, 0x00, 0x00, 0xF0, 0, 0, 0, 0, 0, 0, 0, 0,
                                 0x00, 0x00, 0x00, 0x30, 0x00};
        expect_eq("ias state: not enrolled, no CIE", parse_ias_state(blank, sizeof(blank), &st) && st.zone_state == 0 &&
                                                         st.cie == 0, true);
        const uint8_t failed[] = {0x18, 0x44, 0x01, 0x10, 0x00, 0x86, 0x00, 0x00, 0x00, 0x30, 0x00};
        expect_eq("ias state: an unsupported CIE attribute reads as none", parse_ias_state(failed, sizeof(failed), &st) &&
                                                                         st.cie == 0 && st.zone_state == 0, true);
        const uint8_t other[] = {0x18, 0x45, 0x0A, 0x00, 0x00, 0x30, 0x01};   // a report, not the answer
        expect_eq("ias state: a report is not the read's answer", parse_ias_state(other, sizeof(other), &st), false);
    }
    {   // The interview's read sniffer (C11 fix round 1, M-1): which frame answers the armed read.
        const Sniff ias{0x1234, 0x0500, 2, 0x42};
        const uint8_t rsp[] = {0x18, 0x42, 0x01, 0x00, 0x00, 0x00, 0x30, 0x01};
        expect_eq("sniff: the IAS read's answer", sniff_accepts(ias, 0x1234, 0x0500, 2, rsp, sizeof(rsp)), true);
        expect_eq("sniff: not armed", sniff_accepts(Sniff{0, 0x0500, 2, 0x42}, 0x1234, 0x0500, 2, rsp, sizeof(rsp)), false);
        expect_eq("sniff: another device", sniff_accepts(ias, 0x9999, 0x0500, 2, rsp, sizeof(rsp)), false);
        expect_eq("sniff: another cluster", sniff_accepts(ias, 0x1234, 0x0001, 2, rsp, sizeof(rsp)), false);
        expect_eq("sniff: another endpoint's answer", sniff_accepts(ias, 0x1234, 0x0500, 1, rsp, sizeof(rsp)), false);
        const uint8_t late[] = {0x18, 0x41, 0x01, 0x00, 0x00, 0x00, 0x30, 0x01};
        expect_eq("sniff: a late answer to an earlier read (TSN)", sniff_accepts(ias, 0x1234, 0x0500, 2, late, sizeof(late)), false);
        const uint8_t report[] = {0x18, 0x42, 0x0A, 0x02, 0x00, 0x19, 0x01, 0x00};
        expect_eq("sniff: an IAS report", sniff_accepts(ias, 0x1234, 0x0500, 2, report, sizeof(report)), false);
        const uint8_t enroll_req[] = {0x19, 0x42, 0x01, 0x15, 0x00, 0x00, 0x00};
        expect_eq("sniff: a Zone Enroll Request (cluster-specific 0x01)",
                  sniff_accepts(ias, 0x1234, 0x0500, 2, enroll_req, sizeof(enroll_req)), false);
        const Sniff basic{0x1234, 0x0000, 1, 0x10};
        const uint8_t basic_rsp[] = {0x18, 0x10, 0x01, 0x05, 0x00, 0x00, 0x42, 0x01, 'X'};
        const uint8_t basic_rep[] = {0x18, 0x77, 0x0A, 0x05, 0x00, 0x42, 0x01, 'X'};
        expect_eq("sniff: Basic read answer", sniff_accepts(basic, 0x1234, 0x0000, 1, basic_rsp, sizeof(basic_rsp)), true);
        expect_eq("sniff: Basic report (identity from any endpoint and TSN)",
                  sniff_accepts(basic, 0x1234, 0x0000, 3, basic_rep, sizeof(basic_rep)), true);
        const uint8_t basic_cs[] = {0x19, 0x10, 0x01, 0x00};
        expect_eq("sniff: Basic cluster-specific frame", sniff_accepts(basic, 0x1234, 0x0000, 1, basic_cs, sizeof(basic_cs)), false);
    }
    // ── Get Group Membership Response body: capacity | count | ids (LE)
    {
        uint16_t ids[4]; uint8_t cnt = 99;
        const uint8_t two[] = {0x05, 0x02, 0x65, 0x00, 0xCA, 0x00};
        expect_eq("membership: two groups", parse_group_membership(two, sizeof(two), ids, 4, &cnt), true);
        expect_eq("  count", cnt, 2);
        expect_eq("  ids", ids[0] == 101 && ids[1] == 202, true);
        const uint8_t none[] = {0x05, 0x00};
        expect_eq("membership: in no group is an answer", parse_group_membership(none, sizeof(none), ids, 4, &cnt), true);
        expect_eq("  count 0", cnt, 0);
        const uint8_t missing[] = {0x05, 0x01};
        expect_eq("membership: an advertised id that is missing is malformed",
                  parse_group_membership(missing, sizeof(missing), ids, 4, &cnt), false);
        const uint8_t partial[] = {0x05, 0x02, 0x65, 0x00, 0xCA};
        expect_eq("membership: half an id is malformed", parse_group_membership(partial, sizeof(partial), ids, 4, &cnt), false);
        expect_eq("membership: no count is malformed", parse_group_membership(two, 1, ids, 4, &cnt), false);
        expect_eq("membership: more than the caller holds keeps the first",
                  parse_group_membership(two, sizeof(two), ids, 1, &cnt) && cnt == 1 && ids[0] == 101, true);
    }

    // ── The answer to our Configure Reporting (research 2026-11-18 A5): the status for the one attribute we asked
    // for, or -1 for any other frame.
    {
        const uint8_t ok_all[] = {0x18, 0x21, 0x07, 0x00};
        expect_eq("cfg-report rsp: lone success", configure_report_status(ok_all, sizeof(ok_all), 0x21, 0x0400), 0);
        const uint8_t refused[] = {0x18, 0x21, 0x07, 0x86};
        expect_eq("cfg-report rsp: lone failure", configure_report_status(refused, sizeof(refused), 0x21, 0x0400), 0x86);
        const uint8_t recs[] = {0x18, 0x21, 0x07, 0x8C, 0x00, 0x00, 0x04, 0x86, 0x00, 0x21, 0x00};
        expect_eq("cfg-report rsp: our record", configure_report_status(recs, sizeof(recs), 0x21, 0x0400), 0x8C);
        expect_eq("cfg-report rsp: the other record", configure_report_status(recs, sizeof(recs), 0x21, 0x0021), 0x86);
        expect_eq("cfg-report rsp: only others failed = ours succeeded",
                  configure_report_status(recs, sizeof(recs), 0x21, 0x0000), 0);
        const uint8_t each_ok[] = {0x18, 0x21, 0x07, 0x00, 0x00, 0x00, 0x04};
        expect_eq("cfg-report rsp: a success record", configure_report_status(each_ok, sizeof(each_ok), 0x21, 0x0400), 0);
        const uint8_t mfg[] = {0x1C, 0x5F, 0x11, 0x21, 0x07, 0x00};
        expect_eq("cfg-report rsp: manufacturer-specific header", configure_report_status(mfg, sizeof(mfg), 0x21, 0x00F7), 0);
        const uint8_t dflt[] = {0x18, 0x21, 0x0B, 0x06, 0x82};
        expect_eq("cfg-report rsp: default response to it", configure_report_status(dflt, sizeof(dflt), 0x21, 0x0400), 0x82);
        const uint8_t dflt_other[] = {0x18, 0x21, 0x0B, 0x00, 0x82};
        expect_eq("cfg-report rsp: default response to another command",
                  configure_report_status(dflt_other, sizeof(dflt_other), 0x21, 0x0400), -1);
        expect_eq("cfg-report rsp: another transaction", configure_report_status(ok_all, sizeof(ok_all), 0x22, 0x0400), -1);
        const uint8_t specific[] = {0x19, 0x21, 0x07, 0x00};
        expect_eq("cfg-report rsp: a cluster command 0x07 is not it",
                  configure_report_status(specific, sizeof(specific), 0x21, 0x0400), -1);
        expect_eq("cfg-report rsp: no status is not an answer", configure_report_status(ok_all, 3, 0x21, 0x0400), -1);
    }

    // ── wants_default_response: which unicast frames ZHAC answers itself.
    auto wants = [](uint16_t cluster, std::vector<uint8_t> f) {
        Header fh;
        return parse_header(f.data(), f.size(), &fh) && wants_default_response(cluster, fh);
    };
    expect_eq("default response: On/Off toggle",                 wants(0x0006, {0x01, 0x10, 0x02}), true);
    expect_eq("default response: a mfg-specific command",        wants(0xFCC0, {0x05, 0x5F, 0x11, 0x10, 0x02}), true);
    expect_eq("default response: opted out (fc bit 4)",          wants(0x0006, {0x11, 0x10, 0x02}), false);
    expect_eq("default response: a report",                      wants(0x0402, {0x08, 0x10, 0x0A}), true);
    expect_eq("default response: never to a Default Response",   wants(0x0006, {0x08, 0x10, 0x0B}), false);
    expect_eq("default response: never to a Read Attributes Rsp", wants(0x0000, {0x08, 0x10, 0x01}), false);
    expect_eq("default response: Read Attributes",               wants(0x0000, {0x00, 0x10, 0x00}), true);
    expect_eq("default response: not genTime Read (answered)",   wants(0x000A, {0x00, 0x10, 0x00}), false);
    // The stack's OTA server answers the OTA cluster itself; a second reply to the same TSN is one a device may take
    // as the answer (P6 review, 2026-11-19).
    expect_eq("default response: not OTA Query Next Image",      wants(0x0019, {0x01, 0x10, 0x01}), false);
    expect_eq("default response: not OTA Image Block Request",   wants(0x0019, {0x01, 0x11, 0x03}), false);
    expect_eq("default response: not OTA Upgrade End Request",   wants(0x0019, {0x01, 0x12, 0x06}), false);
    expect_eq("default response: not an OTA attribute report",   wants(0x0019, {0x08, 0x13, 0x0A}), false);

    // A frame of the device library: 0 is a placeholder; a reply carries the number of the command it answers.
    auto numbered = [](std::vector<uint8_t> f) { return library_tsn(f.data(), (f[0] & 0x04) ? 3 : 1, 0x55); };
    expect_eq("library frame: a command gets the next number",       numbered({0x01, 0x00, 0x02}), 0x55);
    expect_eq("library frame: a command's own number is replaced",   numbered({0x11, 0x07, 0x02}), 0x55);
    expect_eq("library frame: server to client without a number",    numbered({0x19, 0x00, 0x04, 0x03}), 0x55);
    expect_eq("library frame: armRsp keeps the keypad's number",     numbered({0x19, 0x07, 0x00, 0x04}), 0x07);
    expect_eq("library frame: a manufacturer-specific reply",        numbered({0x1D, 0x2F, 0x15, 0x09, 0x01}), 0x09);

    n = write_cie_address(b, sizeof(b), 0x41, 0x30EDA0FFFEF43DD6ull);
    expect_bytes("write IAS_CIE_Address", b, n,
                 {0x10, 0x41, 0x02, 0x10, 0x00, 0xF0, 0xD6, 0x3D, 0xF4, 0xFE, 0xFF, 0xA0, 0xED, 0x30});

    if (g_fail) {
        std::printf("\n%d FAILURE(S)\n", g_fail);
        return 1;
    }
    std::printf("\nall ZCL frame layouts OK\n");
    return 0;
}
