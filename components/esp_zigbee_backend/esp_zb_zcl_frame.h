// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_zcl_frame -- pure ZCL frame builders, no ESP dependencies.
//
// Split out of esp_zb_configure.cpp for one reason: these are byte-exact wire
// formats and they are the highest-risk code in the backend. A reportable-
// change field that is one byte too wide or a manufacturer code written in the
// wrong position does not fail loudly -- it shifts every following byte, and
// the device simply rejects the record or, worse, accepts a garbage interval.
// On-air testing needs hardware; these functions do not. See test/host/.
//
// Nothing here allocates, logs, or touches the radio. Callers supply the
// buffer and the transaction sequence number.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace zhc_zcl {

// Reportable-change field width by ZCL attribute data type.
//   0    = discrete type; the field is OMITTED entirely
//   1..4 = analog, width matches the type
//   0xFF = unsupported -> caller must fail rather than truncate
inline uint8_t change_width(uint8_t t) {
    switch (t) {
        case 0x10:                                      // Bool
        case 0x18: case 0x19: case 0x1A: case 0x1B:
        case 0x1C: case 0x1D: case 0x1E: case 0x1F:     // bitmap8..bitmap64
        case 0x30: case 0x31:                           // ENUM8 / ENUM16
            return 0;
        case 0x20: case 0x28: return 1;                 // u8, s8
        case 0x21: case 0x29: case 0x38: return 2;      // u16, s16, semi-float
        case 0x22: case 0x2A: return 3;                 // u24, s24
        case 0x23: case 0x2B: case 0x39: return 4;      // u32, s32, float32
        case 0xE0: case 0xE1: case 0xE2: return 4;      // time of day, date, UTCTime (herdsman: analog)
        case 0x24: case 0x2C: return 5;                 // u40, s40
        case 0x25: case 0x2D: return 6;                 // u48, s48 (seMetering energy)
        case 0x26: case 0x2E: return 7;                 // u56, s56
        case 0x27: case 0x2F: case 0x3A: return 8;      // u64, s64, double
        default: return 0xFF;
    }
}

// ZCL frame header:
//
//   FC | [manu_lo manu_hi] | TSN | CMD
//
// FC bits: 0 = cluster-specific, 2 = manufacturer-specific,
//          3 = direction (0 = client->server), 4 = disable default response.
//
// The manufacturer code sits BETWEEN the frame control and the TSN, not after
// the command -- getting that wrong is the classic way to make Aqara 0xFCC0
// writes fail in a way that looks like a device problem.
inline size_t hdr(uint8_t* buf, uint16_t manu, uint8_t tsn, uint8_t cmd,
                  bool cluster_specific, bool disable_default_rsp, bool server_to_client = false) {
    uint8_t fc = 0;
    if (cluster_specific)    fc |= 0x01;
    if (manu)                fc |= 0x04;
    if (server_to_client)    fc |= 0x08;
    if (disable_default_rsp) fc |= 0x10;

    size_t p = 0;
    buf[p++] = fc;
    if (manu) {
        buf[p++] = static_cast<uint8_t>(manu & 0xFF);
        buf[p++] = static_cast<uint8_t>((manu >> 8) & 0xFF);
    }
    buf[p++] = tsn;
    buf[p++] = cmd;
    return p;
}

// Configure Reporting (cmd 0x06), one attribute record, ZCL §2.5.7:
//
//   header | direction(0) | attr_id LE | type | min LE | max LE | [change]
//
// direction 0 means "device sends reports TO us".
// Returns bytes written, or 0 on unsupported type / insufficient capacity.
inline size_t configure_report(uint8_t* buf, size_t cap, uint8_t tsn,
                               uint16_t attr_id, uint8_t attr_type,
                               uint16_t min_interval, uint16_t max_interval,
                               uint32_t reportable_change, uint16_t manu) {
    const uint8_t w = change_width(attr_type);
    if (w == 0xFF) return 0;
    const size_t need = (manu ? 5u : 3u) + 8u + w;
    if (cap < need) return 0;

    size_t p = hdr(buf, manu, tsn, 0x06, /*cluster_specific=*/false,
                   /*disable_default_rsp=*/true);   // herdsman configureReporting
    buf[p++] = 0x00;
    buf[p++] = static_cast<uint8_t>(attr_id & 0xFF);
    buf[p++] = static_cast<uint8_t>((attr_id >> 8) & 0xFF);
    buf[p++] = attr_type;
    buf[p++] = static_cast<uint8_t>(min_interval & 0xFF);
    buf[p++] = static_cast<uint8_t>((min_interval >> 8) & 0xFF);
    buf[p++] = static_cast<uint8_t>(max_interval & 0xFF);
    buf[p++] = static_cast<uint8_t>((max_interval >> 8) & 0xFF);
    for (uint8_t i = 0; i < w; i++) {
        buf[p++] = static_cast<uint8_t>((static_cast<uint64_t>(reportable_change) >> (8 * i)) & 0xFF);
    }
    return p;
}

// Read Attributes (cmd 0x00). `attr_ids_le` is already little-endian.
inline size_t read_attributes(uint8_t* buf, size_t cap, uint8_t tsn,
                              const uint8_t* attr_ids_le, uint8_t count,
                              uint16_t manu) {
    if (!attr_ids_le || count == 0) return 0;
    const size_t n = static_cast<size_t>(count) * 2;
    if (cap < (manu ? 5u : 3u) + n) return 0;
    size_t p = hdr(buf, manu, tsn, 0x00, false, true);   // default response off, as herdsman's read
    std::memcpy(buf + p, attr_ids_le, n);
    return p + n;
}

// Write Attributes (cmd 0x02), single record:
//   header | attr_id LE | type | value
inline size_t write_attribute(uint8_t* buf, size_t cap, uint8_t tsn,
                              uint16_t attr_id, uint8_t attr_type,
                              const uint8_t* val, uint8_t len, uint16_t manu) {
    if (len && !val) return 0;
    if (cap < (manu ? 5u : 3u) + 3u + len) return 0;
    size_t p = hdr(buf, manu, tsn, 0x02, false, true);   // default response off, as herdsman's write
    buf[p++] = static_cast<uint8_t>(attr_id & 0xFF);
    buf[p++] = static_cast<uint8_t>((attr_id >> 8) & 0xFF);
    buf[p++] = attr_type;
    if (len) std::memcpy(buf + p, val, len);
    return p + len;
}

// A command, cluster-specific unless flagged. `flags` are embedded-zhc's
// kStepFlag* bits: 0x01 disable default response, 0x08 server to client (a
// commandResponse / readResponse, C9 reply path), 0x20 profile-wide; `manu`
// non-zero = manufacturer-specific with that code. The caller picks `tsn` (the
// answered frame's for kStepFlagReplyTsn 0x10, else the next one).
inline size_t cluster_command(uint8_t* buf, size_t cap, uint8_t tsn,
                              uint8_t cmd_id, const uint8_t* payload,
                              uint8_t payload_len, uint8_t flags, uint16_t manu = 0) {
    if (payload_len && !payload) return 0;
    if (cap < (manu ? 5u : 3u) + payload_len) return 0;
    size_t p = hdr(buf, manu, tsn, cmd_id, (flags & 0x20) == 0,
                   (flags & 0x01) != 0, (flags & 0x08) != 0);
    if (payload_len) std::memcpy(buf + p, payload, payload_len);
    return p + payload_len;
}

// The sequence number of a frame the device library encoded, whose number stands at `tsn_at`: `next`, for the library
// writes the placeholder 0. A frame to a device's client side with a number of its own is a reply to the command that
// carried it (a keypad's Arm is answered with armRsp) and keeps it.
inline uint8_t library_tsn(const uint8_t* f, size_t tsn_at, uint8_t next) {
    return (f[0] & 0x08) && f[tsn_at] ? f[tsn_at] : next;
}

// An incoming frame's ZCL header (§2.4.1). Radio input: every ingress helper
// goes through this rather than indexing the frame itself, because the TSN and
// command id move by two bytes when the manufacturer-specific bit is set and a
// 3-byte frame with that bit has neither.
struct Header {
    uint8_t  fc;                // frame control
    bool     cluster_specific;  // frame type 01; else profile-wide
    bool     mfg;
    uint16_t mfg_code;
    uint8_t  tsn;
    uint8_t  cmd;
    uint8_t  hdr_len;           // 3, or 5 with a manufacturer code
};

inline bool parse_header(const uint8_t* zcl, size_t len, Header* out) {
    if (!zcl || len < 3) return false;
    const bool mfg = (zcl[0] & 0x04) != 0;
    const uint8_t n = mfg ? 5 : 3;
    if (len < n) return false;
    out->fc               = zcl[0];
    out->cluster_specific = (zcl[0] & 0x03) == 0x01;
    out->mfg              = mfg;
    out->mfg_code         = mfg ? static_cast<uint16_t>(zcl[1] | (zcl[2] << 8)) : 0;
    out->tsn              = zcl[n - 2];
    out->cmd              = zcl[n - 1];
    out->hdr_len          = n;
    return true;
}

// Whether ZHAC answers a unicast frame with a Default Response (ZCL §2.5.12): every command whose frame control did
// not opt out (bit 4), never a profile-wide response, not genTime Read Attributes (answered in full), and nothing on
// the OTA cluster: the stack's OTA server (esp_zb_ota.cpp) answers those frames, and a second reply to a Query Next
// Image or an Image Block Request is one the device may take as the answer.
inline bool wants_default_response(uint16_t cluster, const Header& h) {
    if (h.fc & 0x10 || cluster == 0x0019) return false;        // opted out; the OTA server's own
    if (h.cluster_specific) return true;
    switch (h.cmd) {   // profile-wide responses, never answered
        case 0x01: case 0x04: case 0x05: case 0x07: case 0x09:
        case 0x0B: case 0x0D: case 0x10: case 0x12: case 0x14: case 0x16: return false;
        default: return !(h.cmd == 0x00 && cluster == 0x000A);
    }
}

// The device's answer to our Configure Reporting (cmd 0x06) for attribute `attr_id`, sent with `tsn` (ZCL
// §2.5.8, §2.5.12). A Configure Reporting Response (profile-wide 0x07) is a lone status when every record
// succeeded, else [status | direction | attr_id LE] records, often only the failed ones. A Default Response
// (0x0B) to command 0x06 is [cmd | status]: an error, or no support for the command. Returns that attribute's
// status (0x00 = success), or -1 when the frame is not such an answer.
inline int configure_report_status(const uint8_t* zcl, size_t len, uint8_t tsn, uint16_t attr_id) {
    Header h;
    if (!parse_header(zcl, len, &h) || h.cluster_specific || h.tsn != tsn || len <= h.hdr_len) return -1;
    const uint8_t* b = zcl + h.hdr_len;
    const size_t   n = len - h.hdr_len;
    if (h.cmd == 0x0B) return n >= 2 && b[0] == 0x06 ? b[1] : -1;
    if (h.cmd != 0x07) return -1;
    if (n < 4) return b[0];   // the lone status (a shorter record is read the same way)
    for (size_t i = 0; i + 4 <= n; i += 4) {
        if (static_cast<uint16_t>(b[i + 2] | (b[i + 3] << 8)) == attr_id) return b[i];
    }
    return 0;   // only the failed records are listed, and ours is not one
}

// IAS Zone (0x0500) enrollment: a sensor that is not enrolled sends Zone
// Enroll Request (cluster command 0x01) and stays silent until it gets a Zone
// Enroll Response; a few also want IAS_CIE_Address (0x0010) written first.
inline bool is_zone_enroll_request(uint16_t cluster, const uint8_t* zcl, size_t len) {
    Header h;
    return cluster == 0x0500 && parse_header(zcl, len, &h) && h.cluster_specific && h.cmd == 0x01;
}

// Zone Enroll Response (cmd 0x00): [code 0x00 = success, zone id], default response disabled (herdsman's
// enrollRsp). `tsn`: the request's when it answers one, else the next.
inline size_t zone_enroll_response(uint8_t* buf, size_t cap, uint8_t tsn, uint8_t zone_id) {
    const uint8_t payload[] = {0x00, zone_id};
    return cluster_command(buf, cap, tsn, 0x00, payload, sizeof(payload), 0x01);
}

// zigbee-herdsman's zone id: every enroll response it sends carries 23 (device.ts, auto enroll and the answer to a
// Zone Enroll Request alike).
constexpr uint8_t kIasZoneId = 23;

// Read iasCieAddr (0x0010) and zoneState (0x0000) of ssIasZone, as herdsman's interview reads them.
inline size_t read_ias_state(uint8_t* buf, size_t cap, uint8_t tsn) {
    static const uint8_t kAttrs[] = {0x10, 0x00, 0x00, 0x00};
    return read_attributes(buf, cap, tsn, kAttrs, 2, 0);
}

// Read zoneStatus (0x0002) of ssIasZone: a zone notifies only a change, so this is how its state is known before one.
inline size_t read_zone_status(uint8_t* buf, size_t cap, uint8_t tsn) {
    static const uint8_t kAttr[] = {0x02, 0x00};
    return read_attributes(buf, cap, tsn, kAttr, 1, 0);
}

// The interview's read sniffer (esp_zb_interview.cpp): whether a frame from `nwk` answers the armed read. Basic: a
// Read Attributes Response or a Report from any endpoint (both carry the identity). ssIasZone: only the Read
// Attributes Response to this read (its TSN, from its endpoint), so a late answer to an earlier endpoint's read, a
// report or a Zone Enroll Request (cluster-specific 0x01) is never taken for it. Profile-wide frames only.
struct Sniff { uint16_t nwk; uint16_t cluster; uint8_t ep; uint8_t tsn; };   // nwk 0 = not armed
inline bool sniff_accepts(const Sniff& want, uint16_t nwk, uint16_t cluster, uint8_t src_ep, const uint8_t* zcl,
                          size_t len) {
    Header h;
    if (want.nwk == 0 || nwk != want.nwk || cluster != want.cluster || !parse_header(zcl, len, &h) ||
        (h.fc & 0x03) != 0x00) return false;
    if (cluster == 0x0000) return h.cmd == 0x01 || h.cmd == 0x0A;
    return h.cmd == 0x01 && h.tsn == want.tsn && src_ep == want.ep;
}

// Its answer (a Read Attributes Response, records in any order): the CIE address and the zone state, 0 for
// either when the device did not give it (an unsupported attribute reads as not enrolled). False for any other
// frame.
struct IasState { uint64_t cie; uint8_t zone_state; };
inline bool parse_ias_state(const uint8_t* zcl, size_t len, IasState* out) {
    Header h;
    if (!out || !parse_header(zcl, len, &h) || h.cluster_specific || h.cmd != 0x01) return false;
    *out = IasState{0, 0};
    size_t p = h.hdr_len;
    while (p + 3 <= len) {
        const uint16_t attr = static_cast<uint16_t>(zcl[p] | (zcl[p + 1] << 8));
        const uint8_t status = zcl[p + 2];
        p += 3;
        if (status != 0x00) continue;                 // no type, no value
        if (p >= len) break;
        const uint8_t type = zcl[p++];
        const size_t w = type == 0xF0 ? 8 : (type == 0x30 || type == 0x20 || type == 0x18) ? 1 : 0;
        if (!w || p + w > len) break;                 // an unknown width: cannot walk on
        if (attr == 0x0010 && w == 8)
            for (size_t i = 0; i < 8; i++) out->cie |= static_cast<uint64_t>(zcl[p + i]) << (8 * i);
        if (attr == 0x0000 && w == 1) out->zone_state = zcl[p];
        p += w;
    }
    return true;
}

// Write IAS_CIE_Address (attr 0x0010, type 0xF0 IEEE address, little-endian).
inline size_t write_cie_address(uint8_t* buf, size_t cap, uint8_t tsn, uint64_t ieee) {
    uint8_t le[8];
    for (int i = 0; i < 8; i++) le[i] = static_cast<uint8_t>(ieee >> (i * 8));
    return write_attribute(buf, cap, tsn, 0x0010, 0xF0, le, sizeof(le), 0);
}

// Get Group Membership Response body (past the ZCL header): capacity(1) |
// count(1) | count group ids, LE. The whole advertised list must be there --
// a frame that claims more ids than it carries is malformed, not "in fewer
// groups", and must not replace what the hub knows (review F14). More ids
// than the caller can hold is fine: the first `max` are kept.
inline bool parse_group_membership(const uint8_t* body, size_t len,
                                   uint16_t* out, uint8_t max, uint8_t* out_count) {
    if (!body || len < 2) return false;
    const uint8_t count = body[1];
    if (len < 2u + 2u * count) return false;
    uint8_t w = 0;
    for (uint8_t i = 0; i < count && w < max; i++)
        out[w++] = static_cast<uint16_t>(body[2 + 2 * i] | (body[3 + 2 * i] << 8));
    *out_count = w;
    return true;
}

}  // namespace zhc_zcl
