// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Install codes (R7): the hex a label prints (the code plus its CRC-16/X-25, low byte first) and the QR texts the
// vendors print, checked before esp-zigbee-lib sees them. Vectors are zigbee-herdsman's own (test/utils.test.ts,
// test/controller.test.ts), which shows real labels with a wrong CRC: those need fix_crc.
#include "../../include/zb_install_code.h"

#include <cstdio>
#include <cstring>

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

using zbic::Err;
using zbic::Parsed;

static Parsed run(const char* text, const char* ieee, bool fix, Err* e) {
    Parsed p;
    std::memset(&p, 0xCC, sizeof p);
    *e = zbic::parse(text, ieee, fix, &p);
    return p;
}

static bool bytes_are(const Parsed& p, const char* hex) {
    const size_t n = std::strlen(hex) / 2;
    if (p.len != n) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned v = 0;
        std::sscanf(hex + 2 * i, "%2x", &v);
        if (p.code[i] != v) return false;
    }
    return true;
}

static const char* kIeee = "0x00124b0001020304";

static void crc_stored_low_byte_first() {
    const uint8_t b[] = {0x83, 0xFE, 0xD3, 0x40, 0x7A, 0x93, 0x97, 0x23, 0xA5, 0xC6, 0x39, 0xB2, 0x69, 0x16, 0xD5, 0x05};
    expect("crc16 of the first 16 bytes is 0xB5C3", zbic::crc16_x25(b, sizeof b) == 0xB5C3);
    Err e;
    Parsed p = run("83FED3407A939723A5C639B26916D505C3B5", kIeee, false, &e);
    expect("  bytes 16 and 17 are C3 B5", e == Err::OK && p.len == 18 && p.code[16] == 0xC3 && p.code[17] == 0xB5);
    expect("  the code is kept as printed", bytes_are(p, "83FED3407A939723A5C639B26916D505C3B5"));
    expect("  nothing was fixed", !p.crc_fixed);
    const uint8_t c[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    expect("crc16 check value of CRC-16/X-25 (123456789) is 0x906E", zbic::crc16_x25(c, sizeof c) == 0x906E);
}

static void valid_lengths_8_10_14_18() {
    struct V { const char* hex; uint8_t len, type; } v[] = {
        {"83FED3407A932B70", 8, zbic::kType48},
        {"83FED3407A93972397FC", 10, zbic::kType64},
        {"83FED3407A939723A5C639FF4C12", 14, zbic::kType96},
        {"83FED3407A939723A5C639B26916D505C3B5", 18, zbic::kType128},
    };
    for (const V& x : v) {
        Err e;
        Parsed p = run(x.hex, kIeee, false, &e);
        char what[64];
        std::snprintf(what, sizeof what, "%u bytes: ok, type %u", x.len, x.type);
        expect(what, e == Err::OK && p.len == x.len && p.type == x.type && bytes_are(p, x.hex) && p.ieee == 0x00124b0001020304ULL);
    }
    expect("types are 0..3", zbic::kType48 == 0 && zbic::kType64 == 1 && zbic::kType96 == 2 && zbic::kType128 == 3);
}

static void bad_crc_refused_unless_fix_crc() {
    const char* bad = "FFFED3407A939723A5C639B26916D505C3B5";
    Err e;
    run(bad, kIeee, false, &e);
    expect("a wrong CRC is refused", e == Err::CRC_MISMATCH);
    Parsed p = run(bad, kIeee, true, &e);
    expect("fix_crc recomputes it: tail EE B1", e == Err::OK && p.len == 18 && p.code[16] == 0xEE && p.code[17] == 0xB1);
    expect("  and says so", p.crc_fixed);
    expect("  the key bytes are untouched", bytes_are(p, "FFFED3407A939723A5C639B26916D505EEB1"));
    p = run("83FED3407A932B70", kIeee, true, &e);
    expect("fix_crc on a right CRC changes nothing", e == Err::OK && !p.crc_fixed && bytes_are(p, "83FED3407A932B70"));
}

static void no_crc_or_odd_lengths_refused() {
    Err e;
    run("83FED3407A93", kIeee, false, &e);                       // 6 bytes
    expect("6 bytes (a key with no CRC) is refused", e == Err::BAD_LENGTH);
    run("83FED3407A939723A5C639FF", kIeee, false, &e);           // 12
    expect("12 bytes is refused", e == Err::BAD_LENGTH);
    run("83FED3407A939723A5C639B26916D505", kIeee, false, &e);   // 16
    expect("16 bytes is refused", e == Err::BAD_LENGTH);
    run("83FED3", kIeee, false, &e);                             // 3
    expect("3 bytes is refused", e == Err::BAD_LENGTH);
    run("83FED3407A932B7", kIeee, false, &e);                    // 15 digits
    expect("an odd number of digits is refused", e == Err::BAD_LENGTH);
    run("83FED3407A939723A5C639B26916D505C3B5FF", kIeee, false, &e);   // 19 bytes
    expect("19 bytes is refused", e == Err::BAD_LENGTH);
    run("83FED3407A939723A5C639B26916D505C3B5FF00112233445566778899AABBCCDDEEFF00112233445566778899AABBCCDDEEFF00", kIeee, false, &e);
    expect("a very long key is refused, not truncated", e == Err::BAD_LENGTH);
    run("Z:0102030405060708$I:%M:1", nullptr, false, &e);
    expect("a QR with an empty key is refused", e == Err::BAD_LENGTH);
}

static void ieee_required() {
    Err e;
    run("83FED3407A932B70", nullptr, false, &e);
    expect("bare hex without an ieee: refused", e == Err::NO_IEEE);
    run("83FED3407A932B70", "", false, &e);
    expect("  an empty ieee is none", e == Err::NO_IEEE);
    run("83FED3407A932B70", "0x0000000000000000", false, &e);
    expect("  an all-zero ieee is none", e == Err::NO_IEEE);
    Parsed p = run("83FED3407A932B70", "6c5cb1fffe44fdfd", false, &e);
    expect("  an ieee without 0x is fine", e == Err::OK && p.ieee == 0x6c5cb1fffe44fdfdULL);
    p = run("83FED3407A932B70", "  0X6C5CB1FFFE44FDFD ", false, &e);
    expect("  0X, capitals and spaces around are fine", e == Err::OK && p.ieee == 0x6c5cb1fffe44fdfdULL);
}

static void ieee_differs_refused() {
    Err e;
    run("Z:0102030405060708$I:0102030405060708090A0B0C0D0E0F1090FD%G", "0x0102030405060709", false, &e);
    expect("the text names another device than the ieee argument", e == Err::IEEE_DIFFERS);
    Parsed p = run("Z:0102030405060708$I:0102030405060708090A0B0C0D0E0F1090FD%G", "0x0102030405060708", false, &e);
    expect("  the same ieee as the text is fine", e == Err::OK && p.ieee == 0x0102030405060708ULL);
    run("Z:0102030405060708$I:0102030405060708090A0B0C0D0E0F1090FD%G", "0x0102", false, &e);
    expect("  a short ieee argument is not an ieee", e == Err::NOT_HEX);
}

static void not_hex_refused() {
    Err e;
    run("83FED3407A93GG23", kIeee, false, &e);
    expect("a non-hex character", e == Err::NOT_HEX);
    run("hello", kIeee, false, &e);
    expect("text that is no code", e == Err::NOT_HEX);
    run("83FED3407A932B70 junk", kIeee, false, &e);
    expect("junk after a bare key", e == Err::NOT_HEX);
    run("83FED3407A932B70", "0xZZ24b0001020304", false, &e);
    expect("a non-hex ieee argument", e == Err::NOT_HEX);
}

static void no_code() {
    Err e;
    run(nullptr, kIeee, false, &e);
    expect("null is no code", e == Err::NO_CODE);
    run("", kIeee, false, &e);
    expect("empty is no code", e == Err::NO_CODE);
    run(" \t\r\n ", kIeee, false, &e);
    expect("blanks are no code", e == Err::NO_CODE);
    expect("null out is refused, not a crash", zbic::parse("83FED3407A932B70", kIeee, false, nullptr) == Err::NO_CODE);
}

static void qr_forms_ok() {
    Err e;
    Parsed p = run("Z:0102030405060708$I:0102030405060708090A0B0C0D0E0F1090FD%G$M:S1-R%M:10F2", nullptr, false, &e);
    expect("Ubisys", e == Err::OK && p.ieee == 0x0102030405060708ULL && p.len == 18 && p.type == zbic::kType128 &&
                         bytes_are(p, "0102030405060708090A0B0C0D0E0F1090FD"));
    p = run("G$M:IC2%Z:540F57FFFE599FAA$I:D79CB21C6D197CE7A3339A683A90DFF2442A%M:1246", nullptr, false, &e);
    expect("Danfoss", e == Err::OK && p.ieee == 0x540F57FFFE599FAAULL && p.len == 18 &&
                          bytes_are(p, "D79CB21C6D197CE7A3339A683A90DFF2442A"));
    p = run("Z:F0D1B8000017389A$I:6AB6973274EE6F720200530162754044C930%M:1189$D:008B452720", nullptr, false, &e);
    expect("Ledvance", e == Err::OK && p.ieee == 0xF0D1B8000017389AULL && p.len == 18 &&
                           bytes_are(p, "6AB6973274EE6F720200530162754044C930"));
    p = run("G$M:69775$S:680S00003915$D:0000000017B2335C%Z$A:54EF44100006E7DF$I:3313A005E177A647FC7925620AB207C4BEF5", nullptr,
            false, &e);
    expect("Aqara ($A: names the ieee)", e == Err::OK && p.ieee == 0x54EF44100006E7DFULL && p.len == 18 &&
                                             bytes_are(p, "3313A005E177A647FC7925620AB207C4BEF5"));
    p = run("Z:0102030405060708$I:0102030405060708090A0B0C0D0E0F1090FD%G", "0102030405060708", false, &e);
    expect("a QR with an ieee argument that agrees", e == Err::OK && p.ieee == 0x0102030405060708ULL);
    p = run("  Z:0102030405060708$I:0102030405060708090A0B0C0D0E0F1090FD\n", nullptr, false, &e);
    expect("a QR with blanks around it, no % after the key", e == Err::OK && p.len == 18);
    p = run("Z:f0d1b8000017389a$I:0102030405060708090a0b0c0d0e0f1090fd", nullptr, false, &e);
    expect("lowercase hex in a QR", e == Err::OK && p.len == 18 && p.ieee == 0xF0D1B8000017389AULL);
}

static void plain_pairs_ok() {
    Err e;
    Parsed p = run("0x6C5CB1FFFE44FDFD 83FED3407A932B70", nullptr, false, &e);
    expect("<0x ieee> <key>", e == Err::OK && p.ieee == 0x6C5CB1FFFE44FDFDULL && p.len == 8);
    p = run("6c5cb1fffe44fdfd|83FED3407A93972397FC", nullptr, false, &e);
    expect("<ieee>|<key>", e == Err::OK && p.ieee == 0x6C5CB1FFFE44FDFDULL && p.len == 10);
    p = run("6c5cb1fffe44fdfd,83FED3407A939723A5C639FF4C12", nullptr, false, &e);
    expect("<ieee>,<key>", e == Err::OK && p.ieee == 0x6C5CB1FFFE44FDFDULL && p.len == 14);
    p = run("6c5cb1fffe44fdfd  |  83FED3407A932B70", nullptr, false, &e);
    expect("blanks around the pipe", e == Err::OK && p.len == 8);
    p = run("0x83FED3407A932B70", kIeee, false, &e);
    expect("a bare key with 0x", e == Err::OK && p.len == 8 && bytes_are(p, "83FED3407A932B70"));
    run("6c5cb1fffe44fdfd 83FED3407A932B70", "0x6c5cb1fffe44fdfe", false, &e);
    expect("a pair that disagrees with the ieee argument", e == Err::IEEE_DIFFERS);
}

static void hue_form_ok() {
    Err e;
    Parsed p = run("HUE:Z:83FED3407A932B70 M:6C5CB1FFFE44FDFD", nullptr, false, &e);
    expect("HUE:Z:<key> M:<ieee>", e == Err::OK && p.ieee == 0x6C5CB1FFFE44FDFDULL && p.len == 8 && bytes_are(p, "83FED3407A932B70"));
    run("HUE:Z:83FED3407A932B70", nullptr, false, &e);
    expect("  without M: no ieee", e == Err::NO_IEEE);
    p = run("HUE:Z:83FED3407A932B70", kIeee, false, &e);
    expect("  without M: the argument", e == Err::OK && p.ieee == 0x00124b0001020304ULL);
}

static void qr_wrong_crc_labels_need_fix_crc() {
    const char* ino = "Z:6C5CB1FFFE44FDFD$I:5492072F8DE72829FEE139CF8ACA4F43EF21";
    Err e;
    run(ino, nullptr, false, &e);
    expect("Inovelli: refused", e == Err::CRC_MISMATCH);
    Parsed p = run(ino, nullptr, true, &e);
    expect("  fix_crc: tail 85 44", e == Err::OK && p.crc_fixed && p.code[16] == 0x85 && p.code[17] == 0x44 && p.ieee == 0x6C5CB1FFFE44FDFDULL);
    const char* z = "Z:4CC206FFFE306C43$I:150A1A57D11A1A01362622DBA97ACF0F9185%M:1";
    run(z, nullptr, false, &e);
    expect("second label: refused", e == Err::CRC_MISMATCH);
    p = run(z, nullptr, true, &e);
    expect("  fix_crc: tail 0C CA", e == Err::OK && p.crc_fixed && p.code[16] == 0x0C && p.code[17] == 0xCA);
}

static void zb_qr_95_chars() {
    const char* q = "RB01SG0D831018264800400000000000000000009035EAFFFE424783DLKAE3B287281CF16F550733A0CEC38AA31E802";
    Err e;
    Parsed p = run(q, nullptr, false, &e);
    expect("95 characters: ieee from chars 40-55", e == Err::OK && p.ieee == 0x9035EAFFFE424783ULL);
    expect("  key = the last 36 characters, valid CRC", p.len == 18 && bytes_are(p, "AE3B287281CF16F550733A0CEC38AA31E802") && !p.crc_fixed);
    char shorter[100];
    std::snprintf(shorter, sizeof shorter, "%.94s", q);
    run(shorter, nullptr, false, &e);
    expect("94 characters is no such QR", e == Err::NOT_HEX);
}

static void grouped_keys_as_printed() {
    // Labels print the key in groups ("83FE D340 ..."): blanks and dashes inside a key are not part of it.
    Err e;
    Parsed p = run("83FE D340 7A93 2B70", kIeee, false, &e);
    expect("a key in groups of four, with the ieee argument", e == Err::OK && p.len == 8 && bytes_are(p, "83FED3407A932B70"));
    p = run("83FE-D340-7A93-2B70", kIeee, false, &e);
    expect("  dashes between the groups", e == Err::OK && p.len == 8 && bytes_are(p, "83FED3407A932B70"));
    p = run(" 83FED340 7A939723  A5C639B2-6916D505 C3B5 ", kIeee, false, &e);
    expect("  uneven groups, 18 bytes, same bytes as the ungrouped key",
           e == Err::OK && p.len == 18 && bytes_are(p, "83FED3407A939723A5C639B26916D505C3B5"));
    p = run("0x83FE D340 7A93 2B70", kIeee, false, &e);
    expect("  a 0x in front", e == Err::OK && p.len == 8 && bytes_are(p, "83FED3407A932B70"));
    p = run("0x6C5CB1FFFE44FDFD 83FE D340 7A93 2B70", nullptr, false, &e);
    expect("  after an <ieee> in the text", e == Err::OK && p.ieee == 0x6C5CB1FFFE44FDFDULL && bytes_are(p, "83FED3407A932B70"));
    run("FFFE D340 7A93 9723 A5C6 39B2 6916 D505 C3B5", kIeee, false, &e);
    expect("a grouped key with a wrong CRC is still refused", e == Err::CRC_MISMATCH);
    Parsed f = run("FFFE D340 7A93 9723 A5C6 39B2 6916 D505 C3B5", kIeee, true, &e);
    expect("  and fix_crc repairs it", e == Err::OK && f.crc_fixed && f.code[16] == 0xEE && f.code[17] == 0xB1);
    run("83FE D340 7A93 2B7", kIeee, false, &e);
    expect("a grouped key with an odd digit count is refused", e == Err::BAD_LENGTH);
    run("83FE D340 7A93 2B70 junk", kIeee, false, &e);
    expect("  junk after a grouped key", e == Err::NOT_HEX);
    run("83FE D340 7A93 2B70", nullptr, false, &e);
    expect("  no ieee anywhere: ieee required", e == Err::NO_IEEE);
}

static void texts() {
    const Err all[] = {Err::OK, Err::NO_CODE, Err::NOT_HEX, Err::NO_IEEE, Err::IEEE_DIFFERS, Err::BAD_LENGTH, Err::CRC_MISMATCH};
    bool clean = true;
    for (Err x : all) {
        const char* t = zbic::text(x);
        if (!t || !*t) { clean = false; continue; }
        for (const char* c = t; *c; c++)
            if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) clean = false;   // a fixed string, safe in JSON
    }
    expect("every error has a text with no quote or backslash", clean);
    expect("CRC text", std::strcmp(zbic::text(Err::CRC_MISMATCH),
                                   "install code: CRC does not match (typo? a label with a wrong CRC needs fix_crc)") == 0);
    expect("ieee text", std::strcmp(zbic::text(Err::NO_IEEE), "install code: ieee required") == 0);
}

int main() {
    crc_stored_low_byte_first();
    valid_lengths_8_10_14_18();
    bad_crc_refused_unless_fix_crc();
    no_crc_or_odd_lengths_refused();
    ieee_required();
    ieee_differs_refused();
    not_hex_refused();
    no_code();
    qr_forms_ok();
    plain_pairs_ok();
    hue_form_ok();
    qr_wrong_crc_labels_need_fix_crc();
    zb_qr_95_chars();
    grouped_keys_as_printed();
    texts();
    std::printf("%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail ? 1 : 0;
}
