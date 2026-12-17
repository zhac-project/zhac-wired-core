// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The signature check of a signed release (R3): a DER ECDSA P-256 signature as `openssl dgst -sha256 -sign` writes it
// into the raw r||s a PSA verify takes, and the index of the release key that verifies it. Pure: the verify itself
// is a hook (the firmware passes a PSA-backed function, the host check an equivalent one), so no IDF header here.
// Host check: test/host/release_sig/.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace relsig {

struct Key {
    const char* name;
    uint8_t point[65];   // uncompressed P-256 public key: 0x04 | X | Y
};

namespace detail {
// The order n of the P-256 group (SEC 2 section 2.4.2 / FIPS 186-4 D.1.2.3), big-endian:
// FFFFFFFF 00000000 FFFFFFFF FFFFFFFF BCE6FAAD A7179E84 F3B9CAC2 FC632551.
inline constexpr uint8_t P256_N[32] = {0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff,
                                       0xff, 0xff, 0xff, 0xff, 0xff, 0xbc, 0xe6, 0xfa, 0xad, 0xa7, 0x17,
                                       0x9e, 0x84, 0xf3, 0xb9, 0xca, 0xc2, 0xfc, 0x63, 0x25, 0x51};

// 1 <= v < n for a 32-byte big-endian v. ECDSA wants this of r and s. The software PSA verify checks it, but IDF v6.0's
// hardware one (CONFIG_MBEDTLS_HARDWARE_ECDSA_VERIFY, esp_ecdsa_transparent_verify_hash) hands r and s to the chip
// as they are, so the core refuses the rest itself and never leaves the range to the library.
inline bool in_range(const uint8_t v[32]) {
    uint8_t any = 0;
    for (size_t i = 0; i < 32; i++) any |= v[i];
    return any != 0 && memcmp(v, P256_N, 32) < 0;
}

// One DER INTEGER at der[pos] (pos moves past it): tag 02, a length inside the sequence, a non-negative value without
// a needless leading 00, at most 32 bytes once the sign byte is gone. Written right-aligned, zero-padded, to out[32].
inline bool read_int(const uint8_t* der, size_t end, size_t& pos, uint8_t out[32]) {
    if (end - pos < 2 || der[pos] != 0x02) return false;
    const size_t n = der[pos + 1];
    pos += 2;
    if (n == 0 || n > end - pos) return false;   // (a long-form length byte, >= 0x80, never fits a P-256 sequence)
    const uint8_t* v = der + pos;
    pos += n;
    size_t m = n;
    if (v[0] & 0x80) return false;   // negative
    if (m > 1 && v[0] == 0) {
        if (!(v[1] & 0x80)) return false;   // the 00 is only the sign byte of a value with the top bit set
        v++;
        m--;
    }
    if (m > 32) return false;
    memset(out, 0, 32 - m);
    memcpy(out + 32 - m, v, m);
    return true;
}
}  // namespace detail

// DER SEQUENCE { INTEGER r, INTEGER s } -> raw r||s (64 bytes, big-endian, left-padded). The whole input must be that
// one sequence (nothing before, inside or after) with 1 <= r, s < n; false on any malformed input or out-of-range
// value (raw then holds nothing usable).
inline bool der_to_raw(const uint8_t* der, size_t len, uint8_t raw[64]) {
    // A P-256 signature is at most 72 bytes, so a sequence length is always the short form (< 0x80).
    if (!der || !raw || len < 2 || der[0] != 0x30 || der[1] >= 0x80 || len != size_t{2} + der[1]) return false;
    size_t pos = 2;
    return detail::read_int(der, len, pos, raw) && detail::read_int(der, len, pos, raw + 32) && pos == len &&
           detail::in_range(raw) && detail::in_range(raw + 32);
}

// verify hook: the IDF side passes a PSA-backed function, the host harness one on the same library.
using VerifyFn = bool (*)(const uint8_t point[65], const uint8_t digest[32], const uint8_t raw_sig[64]);

// Index of the first key that verifies `digest` (SHA-256 of the whole image) under the DER signature, or -1.
inline int verify(const Key* keys, size_t n_keys, const uint8_t digest[32], const uint8_t* der, size_t der_len,
                  VerifyFn fn) {
    uint8_t raw[64];
    if (!keys || !digest || !fn || !der_to_raw(der, der_len, raw)) return -1;
    for (size_t i = 0; i < n_keys; i++)
        if (fn(keys[i].point, digest, raw)) return static_cast<int>(i);
    return -1;
}

// ---- what the OTA flow decides once the download is complete (ota_sig.cpp gathers the pieces, ota_update.cpp acts) ----

// What the signature check found. Anything but Ok refuses the update.
enum class SigOutcome { Ok, Missing, Unreadable, NoKey, CheckFailed };

// The error text of the ota.complete event, the four texts the web UI shows. "" for Ok. A value outside the enum
// reads as a failed check, never as a null or empty text.
inline const char* sig_outcome_text(SigOutcome o) {
    switch (o) {
        case SigOutcome::Ok: return "";
        case SigOutcome::Missing: return "signature missing";       // HTTP 404 / 410 on the .sig
        case SigOutcome::Unreadable: return "signature unreadable"; // too big, too slow, not a DER signature
        case SigOutcome::NoKey: return "signature does not match a release key";
        case SigOutcome::CheckFailed: break;                        // the hash, a read or the crypto library failed
    }
    return "signature check failed";
}

inline constexpr size_t kSigMax = 80;   // a P-256 DER signature is at most 72 bytes

// The size gate on the .sig body: 1..kSigMax bytes.
inline bool sig_body_ok(size_t len) { return len >= 1 && len <= kSigMax; }

// The URL of an image's signature: the image URL with ".sig" appended to its path, before any "?query" or "#fragment"
// (GitHub's asset naming, and a signed query then rides along to the redirect). False, with `out` left empty, when
// it does not fit `cap` bytes with its NUL.
inline bool sig_url(const char* image_url, char* out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!image_url) return false;
    const size_t path = strcspn(image_url, "?#");
    const size_t total = strlen(image_url);
    if (total + 4 >= cap) return false;
    memcpy(out, image_url, path);
    memcpy(out + path, ".sig", 4);
    memcpy(out + path + 4, image_url + path, total - path + 1);
    return true;
}

// The one call after the download: finish (validate the image and switch the boot slot) only on Ok, otherwise abort
// and leave the slot as it was.
enum class OtaStep { Finish, Abort };
inline OtaStep ota_decide(SigOutcome o) { return o == SigOutcome::Ok ? OtaStep::Finish : OtaStep::Abort; }

}  // namespace relsig
