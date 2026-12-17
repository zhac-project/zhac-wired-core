// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Fuzz target: the network import (main/zb_import_core.cpp) and its stage codec (zb_import_stage.h).
//   input: [selector byte][body]; selector % 3 =
//     0 parse(body)        1 parse_apply(body)
//         an error leaves an empty plan; a plan gets a preview that never holds the network key, an open coordinator
//         backup export that is JSON and holds the plan's key, and a copy of the body padded with spaces to over the
//         limit that is refused as too large
//     2 zbstage::decode_stage(body): a blob that decodes encodes back to the same 51 bytes
// The body is the input's tail, so ASan sees any read past it. The only network key a seed carries is the tests' fake
// one, 000102030405060708090a0b0c0d0e0f.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

#include <ArduinoJson.h>

#include "fuzz.h"
#include "zb_import_core.h"
#include "zb_import_stage.h"

using namespace zbimport;

namespace {

constexpr size_t kStorage = 64;
constexpr uint8_t kFakeKey[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

// `key` as 32 hex digits and a NUL, lower or upper case, in byte order or reversed.
void spell(const uint8_t key[16], bool upper, bool reversed, char out[33]) {
    for (int i = 0; i < 16; i++) std::snprintf(out + 2 * i, 3, upper ? "%02X" : "%02x", key[reversed ? 15 - i : i]);
}

bool holds(const char* buf, size_t n, const void* needle, size_t m) { return memmem(buf, n, needle, m) != nullptr; }

void check_preview(const Plan& p) {
    constexpr size_t kCap = 1024;
    const auto buf = std::make_unique<char[]>(kCap);
    const size_t n = preview_json(p, 3, 0x1a62, buf.get(), kCap);
    FUZZ_CHECK(n > 0, "zb_import: the preview fits 1 KB");
    for (const uint8_t* key : {p.net.key, kFakeKey})
        for (int how = 0; how < 4; how++) {
            char s[33];
            spell(key, how & 1, how & 2, s);
            FUZZ_CHECK(!holds(buf.get(), n, s, 32), "zb_import: the preview never holds the network key");
        }
    FUZZ_CHECK(!holds(buf.get(), n, kFakeKey, 16), "zb_import: the preview never holds the network key");
}

void check_export(const Plan& p) {
    ExportRow rows[kStorage];
    for (size_t i = 0; i < p.n_devices; i++) rows[i] = {p.devices[i].ieee, p.devices[i].nwk};
    const size_t cap = kExportBase + p.n_devices * kExportPerDevice;
    const auto out = std::make_unique<char[]>(cap);   // exactly the documented size
    const size_t m = open_backup_json(p.net, rows, p.n_devices, "v2026121601", 1765900000, out.get(), cap);
    FUZZ_CHECK(m > 0, "zb_import: sized as documented, the export fits");
    JsonDocument d;
    // const: the document keeps its own copies of the strings, and `out` stays as written
    FUZZ_CHECK(!deserializeJson(d, static_cast<const char*>(out.get()), m), "zb_import: the export is JSON");
    char key[33];
    spell(p.net.key, false, false, key);
    const char* got = d["network_key"]["key"] | "";
    FUZZ_CHECK(std::strcmp(got, key) == 0, "zb_import: the export holds the plan's key");
}

// The body and spaces after it, past kMaxApply: the same document, but over the limit.
void check_limit(const uint8_t* body, size_t n, bool apply) {
    static char big[kMaxApply + 1];
    std::memcpy(big, body, n);
    std::memset(big + n, ' ', sizeof big - n);
    static Device storage[kStorage];
    Plan p;
    const Err e = apply ? parse_apply(big, kMaxApply + 1, &p, storage, kStorage) : parse(big, kMaxJson + 1, &p, storage, kStorage);
    FUZZ_CHECK(e == Err::TooLarge, "zb_import: never accepts a document over the limit");
}

void import(const uint8_t* body, size_t n, bool apply) {
    static Device storage[kStorage];
    Plan p;
    std::memset(&p, 0xAA, sizeof p);   // a field the parser leaves alone shows up
    const char* json = reinterpret_cast<const char*>(body);
    const Err e = apply ? parse_apply(json, n, &p, storage, kStorage) : parse(json, n, &p, storage, kStorage);
    if (e != Err::None) {
        static const uint8_t kZero[16] = {};
        FUZZ_CHECK(p.n_devices == 0 && std::memcmp(p.net.key, kZero, sizeof kZero) == 0, "zb_import: an error leaves an empty plan");
        return;
    }
    fuzz_reached();
    check_preview(p);
    check_export(p);
    check_limit(body, n, apply);
}

void stage(const uint8_t* body, size_t n) {
    zbstage::Stage st{};
    if (!zbstage::decode_stage(body, n, &st)) return;
    fuzz_reached();
    uint8_t b[zbstage::kStageLen];
    FUZZ_CHECK(zbstage::encode_stage(st, b, sizeof b) == zbstage::kStageLen && std::memcmp(b, body, zbstage::kStageLen) == 0,
               "zb_import: stage decode then encode is the same blob");
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    const uint8_t* body = data + 1;
    const size_t n = size - 1;
    switch (data[0] % 3) {
        case 0: import(body, n, false); break;
        case 1: import(body, n, true); break;
        default: stage(body, n); break;
    }
    return 0;
}
