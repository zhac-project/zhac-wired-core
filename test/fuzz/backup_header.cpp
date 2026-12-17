// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Fuzz target: the full backup's file and stage headers and the rules around them (main/backup_format.h).
//   input: [selector byte][body]; selector % 3 =
//     0 the file header: the body's first 228 bytes (zero-padded) parsed, packed and parsed again; the next 16 bytes
//       are the hub's four partition sizes (LE32) for parts_match / scripts_skipped
//     1 the stage header: the body's first 216 bytes (zero-padded), the same round trip
//     2 fc_target (4 x LE32 from the body) and newer_fw (two strings from the rest, split at its first NUL)
// parse() takes no length: the caller owns it. The target hands it a heap block of exactly the header's size, so ASan
// reports any read past it, and pads a short body with zeros.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

#include "backup_format.h"
#include "fuzz.h"

using namespace backup;

namespace {

// An exact-size heap block of `len` bytes: the body's first `len` bytes, zero-padded.
std::unique_ptr<uint8_t[]> padded(const uint8_t* body, size_t body_n, size_t len) {
    auto b = std::make_unique<uint8_t[]>(len);   // zeroed
    std::memcpy(b.get(), body, body_n < len ? body_n : len);
    return b;
}

// The u32 LE at body[at], 0 for bytes the body does not have.
uint32_t le32_at(const uint8_t* body, size_t body_n, size_t at) {
    uint8_t w[4] = {};
    for (size_t i = 0; i < 4 && at + i < body_n; i++) w[i] = body[at + i];
    return detail::get32(w);
}

bool same_name(const char* a, const char* b) { return std::strcmp(a, b) == 0; }   // parse() put a NUL in each

bool same(const Header& a, const Header& b) {
    if (a.n_parts != b.n_parts || a.kdf_iter != b.kdf_iter || std::memcmp(a.salt, b.salt, sizeof a.salt) ||
        std::memcmp(a.nonce, b.nonce, sizeof a.nonce) || a.created != b.created || a.nwk_fc != b.nwk_fc ||
        std::memcmp(a.key_check, b.key_check, sizeof a.key_check) || !same_name(a.chip, b.chip) ||
        !same_name(a.fw, b.fw) || !same_name(a.host, b.host))
        return false;
    for (size_t i = 0; i < a.n_parts; i++)
        if (!same_name(a.parts[i].name, b.parts[i].name) || a.parts[i].size != b.parts[i].size) return false;
    return true;
}

bool same(const Stage& a, const Stage& b) {
    if (a.applied != b.applied || a.fc_target != b.fc_target || a.n_parts != b.n_parts ||
        std::memcmp(a.sha256, b.sha256, sizeof a.sha256) || !same_name(a.fw, b.fw) || !same_name(a.host, b.host) ||
        a.created != b.created)
        return false;
    for (size_t i = 0; i < a.n_parts; i++)
        if (!same_name(a.parts[i].name, b.parts[i].name) || a.parts[i].size != b.parts[i].size ||
            a.parts[i].offset != b.parts[i].offset)
            return false;
    return true;
}

// `n` bytes of `p` and a NUL, in an exact-size heap block.
std::unique_ptr<char[]> cstr(const uint8_t* p, size_t n) {
    auto s = std::make_unique<char[]>(n + 1);
    if (n) std::memcpy(s.get(), p, n);
    return s;
}

void file_header(const uint8_t* body, size_t body_n) {
    const auto block = padded(body, body_n, kHeaderLen);
    Header h{};
    if (!parse(block.get(), &h)) return;
    fuzz_reached();

    const auto packed = std::make_unique<uint8_t[]>(kHeaderLen);
    pack(h, packed.get());
    Header h2{};
    FUZZ_CHECK(parse(packed.get(), &h2) && same(h, h2), "backup: pack then parse keeps every field");

    uint64_t sum = 0;
    for (size_t i = 0; i < h.n_parts; i++) sum += h.parts[i].size;
    FUZZ_CHECK(total(h) == sum && total(h) <= kMaxTotal, "backup: total is the 64-bit sum, at most kMaxTotal");

    static const uint32_t kHubSize[kMaxParts] = {0x10000, 0x20000, 0x100000, 0x200000};
    Part hub[kMaxParts] = {};
    for (size_t i = 0; i < kMaxParts; i++) {
        std::memcpy(hub[i].name, kPartNames[i], std::strlen(kPartNames[i]));
        const size_t at = kHeaderLen + 4 * i;
        hub[i].size = at + 4 <= body_n ? le32_at(body, body_n, at) : kHubSize[i];
    }
    const char* why = "unset";
    const bool match = parts_match(h, hub, kMaxParts, &why);
    FUZZ_CHECK(match == (why == nullptr), "backup: parts_match names a partition iff it refuses");
    scripts_skipped(h, hub, kMaxParts);
    newer_fw(h.fw, "v2026121601");
}

void stage_header(const uint8_t* body, size_t body_n) {
    const auto block = padded(body, body_n, kStageLen);
    Stage st{};
    if (!parse(block.get(), &st)) return;
    fuzz_reached();

    const auto packed = std::make_unique<uint8_t[]>(kStageLen);
    pack(st, packed.get());   // not st.tries: it is not in the header
    Stage st2{};
    FUZZ_CHECK(parse(packed.get(), &st2) && same(st, st2), "backup: stage pack then parse keeps every field");
}

void fc_and_version(const uint8_t* body, size_t body_n) {
    fuzz_reached();
    const uint32_t r = fc_target(le32_at(body, body_n, 0), le32_at(body, body_n, 4), le32_at(body, body_n, 8),
                                 le32_at(body, body_n, 12));
    FUZZ_CHECK((r == 0) == (le32_at(body, body_n, 0) == 0) && r % 1024 == 0 && r <= 0xF0000000u, "backup: fc_target");

    const uint8_t* rest = body_n > 16 ? body + 16 : body + body_n;
    const size_t rest_n = body_n > 16 ? body_n - 16 : 0;
    const uint8_t* nul = static_cast<const uint8_t*>(rest_n ? std::memchr(rest, 0, rest_n) : nullptr);
    const size_t a_n = nul ? static_cast<size_t>(nul - rest) : rest_n;
    const auto a = cstr(rest, a_n);
    const auto b = cstr(nul ? nul + 1 : rest + rest_n, nul ? rest_n - a_n - 1 : 0);
    FUZZ_CHECK(!(newer_fw(a.get(), b.get()) && newer_fw(b.get(), a.get())), "backup: newer_fw is one-way");
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    const uint8_t* body = data + 1;
    const size_t body_n = size - 1;
    switch (data[0] % 3) {
        case 0: file_header(body, body_n); break;
        case 1: stage_header(body, body_n); break;
        default: fc_and_version(body, body_n); break;
    }
    return 0;
}
