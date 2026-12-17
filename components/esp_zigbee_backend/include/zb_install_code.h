// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// zb_install_code -- an install code as the owner has it (R7), checked before esp-zigbee-lib sees it.
//
// What a device's label gives: the code in hex with its CRC-16/X-25 behind it (8, 10, 14 or 18 bytes in all; the CRC
// is stored low byte first), or the text of a QR code in the forms zigbee-herdsman accepts:
//   ...Z:<ieee16>$I:<key>...          Ubisys, Danfoss, Inovelli, Ledvance
//   ...$A:<ieee16>$I:<key>...         Aqara
//   HUE:Z:<key> M:<ieee16>            Philips Hue
//   a 95-character text               ieee = characters 40-55, key = the last 36
//   <ieee16> <key>, <ieee16>|<key>    plain pairs ('|', ',' or blanks between; a 0x in front of either is fine)
//   <key>                             bare hex: the `ieee` argument is required; blanks and dashes between groups of
//                                     digits ("83FE D340 ...", as labels print it) are dropped outside a QR text
// Real labels carry a wrong CRC now and then (herdsman repairs it silently); here that is refused unless fix_crc, which
// writes the CRC the key bytes really have.
//
// THE CODE IS A SECRET: nothing here logs it, and a refused parse leaves `out` zeroed. wipe() the Parsed once the
// stack has it. Pure C++, no IDF, no std::regex: host check test/host/test_install_code.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace zbic {

// ezb_secur_ic_type_t by total length (esp_zigbee_backend.cpp ties them to EZB_SECUR_IC_TYPE_* with static_asserts).
constexpr uint8_t kType48 = 0, kType64 = 1, kType96 = 2, kType128 = 3;

enum class Err : uint8_t { OK, NO_CODE, NOT_HEX, NO_IEEE, IEEE_DIFFERS, BAD_LENGTH, CRC_MISMATCH };

// Fixed strings for the WS reply: no quote, no backslash.
inline const char* text(Err e) {
    switch (e) {
        case Err::OK:           return "ok";
        case Err::NO_CODE:      return "install code: code required";
        case Err::NOT_HEX:      return "install code: only hex digits (0-9, A-F) are allowed";
        case Err::NO_IEEE:      return "install code: ieee required";
        case Err::IEEE_DIFFERS: return "install code: the ieee differs from the one in the QR text";
        case Err::BAD_LENGTH:   return "install code: length must be 8, 10, 14 or 18 bytes with the CRC";
        case Err::CRC_MISMATCH: return "install code: CRC does not match (typo? a label with a wrong CRC needs fix_crc)";
    }
    return "install code: error";
}

struct Parsed {
    uint64_t ieee;       // as printed, most significant byte first (ZapDevice::ieee_addr)
    uint8_t  code[18];   // key bytes as printed, CRC (low byte first) last
    uint8_t  len;        // 8, 10, 14 or 18
    uint8_t  type;       // kType48 .. kType128
    bool     crc_fixed;  // fix_crc replaced a wrong CRC
};

// A memset the compiler cannot drop.
inline void wipe(Parsed* p) {
    volatile uint8_t* b = reinterpret_cast<volatile uint8_t*>(p);
    for (size_t i = 0; i < sizeof(Parsed); i++) b[i] = 0;
}

// CRC-16/X-25: reflected 0x1021, init and xorout 0xFFFF.
inline uint16_t crc16_x25(const uint8_t* p, size_t n) {
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = (c & 1) ? static_cast<uint16_t>((c >> 1) ^ 0x8408) : static_cast<uint16_t>(c >> 1);
    }
    return static_cast<uint16_t>(~c);
}

namespace detail {

inline int nib(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
inline bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
inline bool is_sep(char c) { return c == '|' || c == ',' || is_ws(c); }
inline const char* skip_0x(const char* p, const char* e) {
    return (e - p >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) ? p + 2 : p;
}
// n hex digits at p, inside [p, e)
inline bool hexn(const char* p, const char* e, size_t n) {
    if (static_cast<size_t>(e - p) < n) return false;
    for (size_t i = 0; i < n; i++)
        if (nib(p[i]) < 0) return false;
    return true;
}
inline uint64_t hex16(const char* p) {
    uint64_t v = 0;
    for (int i = 0; i < 16; i++) v = (v << 4) | static_cast<uint64_t>(nib(p[i]));
    return v;
}
// First occurrence of the NUL-terminated `pat` in [s, e), or nullptr.
inline const char* find(const char* s, const char* e, const char* pat) {
    const size_t m = std::strlen(pat);
    for (; static_cast<size_t>(e - s) >= m; s++)
        if (std::memcmp(s, pat, m) == 0) return s;
    return nullptr;
}

inline Err parse_into(const char* text, const char* ieee_arg, bool fix_crc, Parsed* out) {
    if (!text) return Err::NO_CODE;
    const char* s = text;
    while (is_ws(*s)) s++;
    const char* e = s + std::strlen(s);
    while (e > s && is_ws(e[-1])) e--;
    if (s == e) return Err::NO_CODE;

    // The `ieee` argument: 16 hex digits, 0x optional, blanks around.
    uint64_t arg = 0;
    if (ieee_arg) {
        const char* a = ieee_arg;
        while (is_ws(*a)) a++;
        const char* ae = a + std::strlen(a);
        while (ae > a && is_ws(ae[-1])) ae--;
        if (a != ae) {
            a = skip_0x(a, ae);
            if (ae - a != 16 || !hexn(a, ae, 16)) return Err::NOT_HEX;
            arg = hex16(a);
        }
    }

    // Where the form puts the IEEE and the key. `qr`: the key ends at the first non-hex character; else the text must
    // end with it.
    const char* ieee_txt = nullptr;
    const char* key = nullptr;
    bool qr = true;
    if (const char* p = find(s, e, "$I:")) {
        key = p + 3;
        if (p - s >= 16 && hexn(p - 16, e, 16)) ieee_txt = p - 16;
    } else if (const char* p = find(s, e, "HUE:Z:")) {
        key = p + 6;
        const char* m = find(p, e, "M:");
        if (m && hexn(m + 2, e, 16)) ieee_txt = m + 2;
    } else if (e - s == 95 && hexn(s + 40, e, 16) && hexn(s + 59, e, 36)) {
        ieee_txt = s + 40;
        key = s + 59;
    } else {
        qr = false;
        const char* p = skip_0x(s, e);
        if (hexn(p, e, 16) && e - p > 16 && is_sep(p[16])) {
            ieee_txt = p;
            key = p + 16;
            while (key < e && is_sep(*key)) key++;
        } else {
            key = s;
        }
        key = skip_0x(key, e);
    }

    // The key's digits go straight into out->code; more than 36 are counted, not stored. Outside a QR text, blanks and
    // dashes between the digits are dropped: labels print the key in groups ("83FE D340 ...").
    size_t digits = 0;
    const char* k = key;
    for (; k < e; k++) {
        const int v = nib(*k);
        if (v < 0) {
            if (!qr && (is_ws(*k) || *k == '-')) continue;
            break;
        }
        if (digits < 36) out->code[digits / 2] = static_cast<uint8_t>((out->code[digits / 2] << 4) | v);
        digits++;
    }
    if (!qr) {
        while (k < e && is_ws(*k)) k++;
        if (k < e) return Err::NOT_HEX;
    }
    const size_t n = digits / 2;
    if ((digits & 1) || (n != 8 && n != 10 && n != 14 && n != 18)) return Err::BAD_LENGTH;
    out->len = static_cast<uint8_t>(n);
    out->type = n == 8 ? kType48 : n == 10 ? kType64 : n == 14 ? kType96 : kType128;

    const uint64_t t = ieee_txt ? hex16(ieee_txt) : 0;
    if (!t && !arg) return Err::NO_IEEE;
    if (t && arg && t != arg) return Err::IEEE_DIFFERS;
    out->ieee = t ? t : arg;

    const uint16_t crc = crc16_x25(out->code, n - 2);
    const uint8_t lo = static_cast<uint8_t>(crc & 0xFF), hi = static_cast<uint8_t>(crc >> 8);
    if (out->code[n - 2] != lo || out->code[n - 1] != hi) {
        if (!fix_crc) return Err::CRC_MISMATCH;
        out->code[n - 2] = lo;
        out->code[n - 1] = hi;
        out->crc_fixed = true;
    }
    return Err::OK;
}

}  // namespace detail

// `text`: the code or the QR text; `ieee_arg`: "0x..." or bare hex, or null/empty when the text carries it. On any
// error but OK `out` is all zero.
inline Err parse(const char* text, const char* ieee_arg, bool fix_crc, Parsed* out) {
    if (!out) return Err::NO_CODE;
    std::memset(out, 0, sizeof *out);
    const Err e = detail::parse_into(text, ieee_arg, fix_crc, out);
    if (e != Err::OK) wipe(out);
    return e;
}

}  // namespace zbic
