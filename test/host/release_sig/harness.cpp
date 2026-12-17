// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The release signature core (main/release_sig_core.h, R3 signed releases): a DER ECDSA signature into raw r||s, and
// the index of the release key that verifies it. The verify hook here is PSA on the IDF tree's TF-PSA-Crypto, the
// same calls the firmware's hook makes. Test material only: two throwaway P-256 key pairs (private halves deleted
// after signing), a 3000-byte random sample file, the sample's SHA-256 and the DER signatures
//   openssl dgst -sha256 -sign kN.pem -out sN.sig sample.bin
// (k1 signed SIG_K1 and, over many tries, SIG_LZ / SIG_SHORT_R / SIG_SHORT_S for the integer lengths; k2 signed SIG_K2).
#include "release_sig_core.h"
#include "release_keys.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "psa/crypto.h"

static int s_fail = 0;
#define CHECK(c, m) do { if (!(c)) { s_fail++; printf("  FAIL: %s\n", m); } else printf("  ok:   %s\n", m); } while (0)

static const uint8_t K1[65] = {
  0x04, 0x36, 0xa2, 0x82, 0x8b, 0xce, 0x9e, 0x7e, 0x64, 0x89, 0xa6, 0x38,
  0x06, 0x7a, 0x55, 0x8a, 0x86, 0xf1, 0x67, 0xac, 0xd6, 0x13, 0x64, 0xed,
  0x49, 0x23, 0x00, 0xe0, 0x16, 0x8e, 0x22, 0xbf, 0x17, 0x34, 0xd7, 0xe7,
  0xf4, 0x1e, 0x4c, 0xab, 0x88, 0x99, 0xf7, 0x1a, 0x97, 0x80, 0xba, 0xf3,
  0x57, 0xc6, 0x69, 0xc9, 0xd0, 0x0f, 0xc1, 0xef, 0xb5, 0x0f, 0x0b, 0xc1,
  0x30, 0xcd, 0x50, 0x79, 0xcd,
};
static const uint8_t K2[65] = {
  0x04, 0x4e, 0x59, 0x7f, 0x1a, 0x14, 0x6c, 0x54, 0x83, 0x62, 0xec, 0x67,
  0x6c, 0x39, 0xe1, 0x16, 0x9a, 0x65, 0x87, 0x2e, 0x3f, 0xba, 0xb3, 0x0d,
  0x12, 0x9b, 0x0b, 0x4f, 0xf0, 0x40, 0x81, 0x59, 0xa2, 0x9b, 0xc8, 0x92,
  0x39, 0x69, 0x72, 0x9f, 0xd3, 0xc2, 0x59, 0xb5, 0x39, 0x0d, 0xba, 0xa0,
  0x1f, 0xc4, 0x5a, 0x89, 0x44, 0xeb, 0x37, 0x38, 0xc0, 0x15, 0xe0, 0x7b,
  0xdf, 0x8a, 0x15, 0x4a, 0xd0,
};
static const uint8_t SIG_K1[71] = {
  0x30, 0x45, 0x02, 0x21, 0x00, 0xa5, 0xc5, 0xc3, 0x23, 0x67, 0x0b, 0xe6,
  0x4b, 0x54, 0xe0, 0x0b, 0xc9, 0x8c, 0x19, 0x41, 0x0c, 0x78, 0x7c, 0x43,
  0x3f, 0x0c, 0xc4, 0x6d, 0xe8, 0x86, 0x5a, 0x19, 0x61, 0x70, 0xfe, 0xda,
  0xa2, 0x02, 0x20, 0x71, 0xde, 0x52, 0x4c, 0xc5, 0x27, 0x13, 0x40, 0x27,
  0xbf, 0xcb, 0xa2, 0x35, 0x76, 0x0b, 0xef, 0x27, 0xe3, 0xc4, 0xce, 0xe0,
  0xb9, 0x2d, 0x11, 0x88, 0x43, 0xdd, 0xf3, 0x8d, 0x86, 0xf2, 0x3a,
};
static const uint8_t SIG_K2[71] = {
  0x30, 0x45, 0x02, 0x21, 0x00, 0xbd, 0x45, 0xda, 0xa6, 0x9b, 0xf6, 0x91,
  0x81, 0x64, 0x1f, 0x09, 0x6c, 0xb4, 0x68, 0x32, 0x97, 0xab, 0x9d, 0x01,
  0xf9, 0x38, 0x11, 0x86, 0xeb, 0xf2, 0xe0, 0x86, 0x18, 0xf1, 0xd7, 0xe1,
  0x7d, 0x02, 0x20, 0x2c, 0x3b, 0x12, 0x68, 0x7a, 0x2e, 0xbc, 0xae, 0x24,
  0x27, 0xdc, 0x8b, 0x73, 0x0e, 0x85, 0x58, 0x51, 0xc7, 0xaf, 0x9c, 0xc4,
  0x52, 0x3c, 0xd2, 0xa6, 0x30, 0x1d, 0x1d, 0x1b, 0xb1, 0x50, 0xd9,
};
static const uint8_t SIG_LZ[72] = {
  0x30, 0x46, 0x02, 0x21, 0x00, 0xf2, 0xe6, 0xa3, 0x00, 0xfb, 0x45, 0xe4,
  0x6a, 0xec, 0x7d, 0x6c, 0x30, 0x54, 0x05, 0x26, 0x47, 0xa9, 0x2c, 0xb3,
  0x8e, 0xda, 0xa8, 0x9d, 0x19, 0xba, 0x4f, 0xf4, 0xc0, 0xb3, 0x35, 0x8f,
  0x66, 0x02, 0x21, 0x00, 0xa2, 0x9a, 0x25, 0x65, 0x7b, 0x47, 0xb2, 0x4d,
  0x2f, 0x44, 0xad, 0x0f, 0x06, 0xf3, 0x2c, 0xb8, 0x6d, 0xc4, 0x35, 0x86,
  0xd7, 0x0b, 0x06, 0x95, 0xfa, 0xdc, 0x98, 0xa3, 0x8d, 0xae, 0x4e, 0xb9,
};
static const uint8_t SIG_SHORT_R[70] = {
  0x30, 0x44, 0x02, 0x1f, 0x74, 0x62, 0xf4, 0x21, 0x4b, 0xfe, 0xc9, 0x95,
  0x96, 0x8b, 0x5a, 0x3e, 0xd6, 0x7c, 0x71, 0x86, 0xaf, 0xc1, 0xc3, 0xbd,
  0x12, 0x23, 0x8d, 0x4d, 0xc3, 0xbd, 0xf0, 0x21, 0x80, 0x12, 0x5e, 0x02,
  0x21, 0x00, 0xd0, 0x82, 0xc4, 0xca, 0xc5, 0x9c, 0x2a, 0x64, 0x45, 0xa4,
  0x33, 0xcf, 0xab, 0x91, 0x0d, 0x1d, 0xab, 0x6c, 0x54, 0x0a, 0xc3, 0xe2,
  0xcf, 0x1c, 0xe6, 0x6b, 0xa9, 0x99, 0x6d, 0xfb, 0xcb, 0x95,
};
static const uint8_t SIG_SHORT_S[69] = {
  0x30, 0x43, 0x02, 0x20, 0x7a, 0xb8, 0x90, 0xbc, 0x63, 0xc9, 0xb0, 0xb7,
  0xbb, 0x11, 0x7b, 0x22, 0x45, 0x18, 0xd0, 0x35, 0x2b, 0xac, 0xec, 0xba,
  0x1d, 0x37, 0x53, 0x32, 0x51, 0x3a, 0x5f, 0x5f, 0x7a, 0xe0, 0xe8, 0x9f,
  0x02, 0x1f, 0x71, 0x80, 0x96, 0x3c, 0x76, 0xae, 0x80, 0x09, 0x47, 0x10,
  0xbf, 0x09, 0xe9, 0xf4, 0x5d, 0x8b, 0x12, 0x3f, 0xd7, 0xec, 0x94, 0xd3,
  0x27, 0xae, 0x41, 0xf1, 0x03, 0xa1, 0x55, 0x68, 0xc4,
};
static const uint8_t DIGEST[32] = {
  0x1e, 0xd0, 0x31, 0x62, 0xdb, 0x24, 0xef, 0x18, 0x8c, 0x3f, 0x1f, 0x00,
  0xd0, 0xb0, 0xfb, 0xb0, 0xa5, 0x87, 0xa9, 0xbe, 0xb8, 0x10, 0x59, 0x2d,
  0x1f, 0x2e, 0x33, 0x68, 0x3e, 0xa5, 0x7c, 0x3c,
};

// ---- PSA verify hook (what the firmware's hook does) ----
static bool import_point(const uint8_t point[65], psa_key_id_t* id) {
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&a, 256);
    psa_set_key_usage_flags(&a, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&a, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    return psa_import_key(&a, point, 65, id) == PSA_SUCCESS;
}
static bool psa_verify(const uint8_t point[65], const uint8_t digest[32], const uint8_t sig[64]) {
    psa_key_id_t id;
    if (!import_point(point, &id)) return false;
    const bool ok = psa_verify_hash(id, PSA_ALG_ECDSA(PSA_ALG_SHA_256), digest, 32, sig, 64) == PSA_SUCCESS;
    psa_destroy_key(id);
    return ok;
}

// ---- helpers ----
// The input copied into a heap block of exactly n bytes, so ASan sees any read past the end.
struct Exact {
    std::unique_ptr<uint8_t[]> p;
    size_t n;
    Exact(const uint8_t* s, size_t n_) : p(new uint8_t[n_]), n(n_) { if (n_) memcpy(p.get(), s, n_); }
};
static bool conv(const uint8_t* der, size_t n, uint8_t raw[64]) {
    Exact e(der, n);
    memset(raw, 0xAA, 64);   // every byte of the result must be written, the padding too
    return relsig::der_to_raw(e.p.get(), n, raw);
}
static relsig::Key mk(const char* name, const uint8_t* pt) {
    relsig::Key k{name, {}};
    memcpy(k.point, pt, 65);
    return k;
}
static int ver(const relsig::Key* k, size_t nk, const uint8_t* dg, const uint8_t* sig, size_t n) {
    Exact e(sig, n);
    return relsig::verify(k, nk, dg, e.p.get(), n, psa_verify);
}
template <size_t N> static bool conv(const uint8_t (&d)[N], uint8_t raw[64]) { return conv(d, N, raw); }
// raw == 32 bytes of r then 32 of s, each as `r_len` / `s_len` source bytes right-aligned, zero in front
static bool raw_is(const uint8_t raw[64], const uint8_t* r, size_t r_len, const uint8_t* s, size_t s_len) {
    uint8_t want[64] = {};
    memcpy(want + 32 - r_len, r, r_len);
    memcpy(want + 64 - s_len, s, s_len);
    return memcmp(raw, want, 64) == 0;
}

// The P-256 group order n (SEC 2 / FIPS 186-4), here independently of the header's copy.
static const uint8_t ORDER_N[32] = {0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff,
                                    0xff, 0xff, 0xff, 0xff, 0xff, 0xbc, 0xe6, 0xfa, 0xad, 0xa7, 0x17,
                                    0x9e, 0x84, 0xf3, 0xb9, 0xca, 0xc2, 0xfc, 0x63, 0x25, 0x51};
// 32-byte big-endian r and s as the shortest DER openssl would write (no needless 00, one 00 before a top bit).
static size_t der2(const uint8_t r[32], const uint8_t s[32], uint8_t out[72]) {
    size_t n = 2;
    for (const uint8_t* v : {r, s}) {
        size_t skip = 0;
        while (skip < 31 && v[skip] == 0) skip++;
        const bool pad = v[skip] & 0x80;
        out[n++] = 0x02;
        out[n++] = static_cast<uint8_t>(32 - skip + pad);
        if (pad) out[n++] = 0x00;
        memcpy(out + n, v + skip, 32 - skip);
        n += 32 - skip;
    }
    out[0] = 0x30;
    out[1] = static_cast<uint8_t>(n - 2);
    return n;
}
static bool yes(const uint8_t*, const uint8_t*, const uint8_t*) { return true; }   // a hook that accepts anything

int main() {
    if (psa_crypto_init() != PSA_SUCCESS) { printf("psa_crypto_init failed\n"); return 99; }
    const relsig::Key k1 = mk("k1", K1), k2 = mk("k2", K2);
    const relsig::Key both[] = {k1, k2};
    const relsig::Key only1[] = {k1};
    uint8_t raw[64];

    // ---- the key list ----
    CHECK(ver(both, 2, DIGEST, SIG_K1, sizeof SIG_K1) == 0, "first_key_verifies");
    CHECK(ver(both, 2, DIGEST, SIG_K2, sizeof SIG_K2) == 1, "second_key_verifies (a rotated key: index 1)");
    CHECK(ver(only1, 1, DIGEST, SIG_K2, sizeof SIG_K2) == -1, "unknown_key_refused (signed by k2, only k1 listed)");
    CHECK(ver(both, 0, DIGEST, SIG_K1, sizeof SIG_K1) == -1 && ver(nullptr, 0, DIGEST, SIG_K1, sizeof SIG_K1) == -1,
          "an empty key list verifies nothing");
    {
        bool all = true;
        for (size_t i = 0; i < 32; i++) {
            uint8_t d[32];
            memcpy(d, DIGEST, 32);
            d[i] ^= 0x01;
            all = all && ver(both, 2, d, SIG_K1, sizeof SIG_K1) == -1 && ver(both, 2, d, SIG_K2, sizeof SIG_K2) == -1;
        }
        CHECK(all, "tampered_digest_refused (one bit flipped in each of the 32 bytes)");
        all = true;
        for (size_t i = 0; i < sizeof SIG_K1; i++) {
            uint8_t s[sizeof SIG_K1];
            memcpy(s, SIG_K1, sizeof s);
            s[i] ^= 0x01;
            all = all && ver(both, 2, DIGEST, s, sizeof s) == -1;
        }
        CHECK(all, "tampered_signature_refused (one bit flipped in each byte, DER-valid or not)");
    }

    // ---- DER -> raw ----
    CHECK(conv(SIG_K1, raw) && raw_is(raw, SIG_K1 + 5, 32, SIG_K1 + 39, 32),
          "r with a 00 sign byte (33 bytes) becomes 32");
    CHECK(conv(SIG_LZ, raw) && raw_is(raw, SIG_LZ + 5, 32, SIG_LZ + 40, 32), "00 sign byte on both r and s");
    CHECK(conv(SIG_SHORT_R, raw) && raw_is(raw, SIG_SHORT_R + 4, 31, SIG_SHORT_R + 38, 32) && raw[0] == 0,
          "a 31-byte r is left-padded");
    CHECK(conv(SIG_SHORT_S, raw) && raw_is(raw, SIG_SHORT_S + 4, 32, SIG_SHORT_S + 38, 31) && raw[32] == 0,
          "a 31-byte s is left-padded");
    {
        const uint8_t a[] = {0x30, 0x06, 0x02, 0x01, 0x05, 0x02, 0x01, 0x07};
        const uint8_t b[] = {0x30, 0x08, 0x02, 0x02, 0x00, 0x80, 0x02, 0x02, 0x00, 0xff};
        const uint8_t r5[] = {5}, s7[] = {7}, r80[] = {0x80}, sff[] = {0xff};
        CHECK(conv(a, raw) && raw_is(raw, r5, 1, s7, 1), "1-byte integers");
        CHECK(conv(b, raw) && raw_is(raw, r80, 1, sff, 1), "0x80 and 0xff keep their 00 sign byte out of the raw value");
    }
    CHECK(ver(only1, 1, DIGEST, SIG_LZ, sizeof SIG_LZ) == 0 && ver(only1, 1, DIGEST, SIG_SHORT_R, sizeof SIG_SHORT_R) == 0 &&
              ver(only1, 1, DIGEST, SIG_SHORT_S, sizeof SIG_SHORT_S) == 0,
          "der_leading_zero_and_short_ints: all three real signatures verify end to end");

    // ---- DER refusals ----
    {
        uint8_t g[sizeof SIG_K1 + 1];
        memcpy(g, SIG_K1, sizeof SIG_K1);
        g[sizeof SIG_K1] = 0x00;
        CHECK(!conv(g, sizeof g, raw) && ver(both, 2, DIGEST, g, sizeof g) == -1,
              "der_trailing_garbage_refused: a byte after the sequence");
        g[1] += 1;   // the sequence now claims the extra byte, the two integers do not use it
        CHECK(!conv(g, sizeof g, raw), "  and a sequence longer than its two integers");
        const uint8_t in[] = {0x30, 0x09, 0x02, 0x01, 0x05, 0x02, 0x01, 0x07, 0x00, 0x00, 0x00};
        CHECK(!conv(in, raw), "  inside the sequence, after s");
        const uint8_t sh[] = {0x30, 0x05, 0x02, 0x01, 0x05, 0x02, 0x01, 0x07};
        CHECK(!conv(sh, raw), "  a sequence shorter than the data");
        uint8_t two[sizeof SIG_K1 * 2];
        memcpy(two, SIG_K1, sizeof SIG_K1);
        memcpy(two + sizeof SIG_K1, SIG_K1, sizeof SIG_K1);
        CHECK(!conv(two, sizeof two, raw), "  a second signature behind the first");
    }
    {
        const size_t s_tag = 4 + SIG_K1[3];   // SIG_K1: sequence tag at 0, r tag at 2, s tag at 4 + 33
        bool all = true;
        const uint8_t tags[] = {0x00, 0x01, 0x03, 0x04, 0x0c, 0x30, 0x31, 0x82, 0xa0, 0xff};
        for (uint8_t t : tags) {
            uint8_t s[sizeof SIG_K1];
            for (size_t pos : {size_t{0}, size_t{2}, s_tag}) {
                memcpy(s, SIG_K1, sizeof s);
                if (s[pos] == t) continue;
                s[pos] = t;
                all = all && !conv(s, raw);
            }
        }
        CHECK(all, "der_wrong_tag_refused: sequence, r and s tags each replaced by ten other tags");
        const uint8_t longform[] = {0x30, 0x81, 0x06, 0x02, 0x01, 0x05, 0x02, 0x01, 0x07};
        CHECK(!conv(longform, raw), "  a long-form sequence length (a P-256 signature never needs one)");
    }
    {
        bool all = true;
        const uint8_t* sigs[] = {SIG_K1, SIG_LZ, SIG_SHORT_R, SIG_SHORT_S};
        const size_t lens[] = {sizeof SIG_K1, sizeof SIG_LZ, sizeof SIG_SHORT_R, sizeof SIG_SHORT_S};
        for (int j = 0; j < 4; j++) {
            for (size_t n = 0; n < lens[j]; n++) all = all && !conv(sigs[j], n, raw) && ver(both, 2, DIGEST, sigs[j], n) == -1;
            all = all && conv(sigs[j], lens[j], raw);   // the whole one still converts
        }
        CHECK(all, "der_truncated_refused: every prefix of four real signatures, none read past its end");
    }
    // ---- r and s must lie in 1..n-1 (the core checks it; the hub's hardware ECDSA verify may not) ----
    {
        uint8_t zero[32] = {}, one[32] = {}, nm1[32], np1[32], ones[32], d[72];
        one[31] = 1;
        memcpy(nm1, ORDER_N, 32);
        nm1[31] -= 1;
        memcpy(np1, ORDER_N, 32);
        np1[31] += 1;
        memset(ones, 0xff, 32);
        size_t n;
        n = der2(zero, zero, d);
        CHECK(!conv(d, n, raw), "der_zero_or_order_refused: r = 0 and s = 0 (30 06 02 01 00 02 01 00)");
        n = der2(zero, one, d);
        CHECK(!conv(d, n, raw), "  r = 0");
        n = der2(one, zero, d);
        CHECK(!conv(d, n, raw), "  s = 0");
        n = der2(ORDER_N, one, d);
        CHECK(!conv(d, n, raw), "  r = n");
        n = der2(one, ORDER_N, d);
        CHECK(!conv(d, n, raw), "  s = n");
        n = der2(np1, one, d);
        CHECK(!conv(d, n, raw), "  r = n + 1");
        n = der2(one, ones, d);
        CHECK(!conv(d, n, raw), "  s = 2^256 - 1");
        n = der2(nm1, one, d);
        CHECK(conv(d, n, raw) && memcmp(raw, nm1, 32) == 0 && raw[63] == 1, "  r = n - 1 converts (it need not verify)");
        n = der2(one, nm1, d);
        CHECK(conv(d, n, raw) && memcmp(raw + 32, nm1, 32) == 0 && raw[31] == 1, "  s = n - 1 converts");
        n = der2(one, one, d);
        CHECK(conv(d, n, raw) && relsig::verify(only1, 1, DIGEST, d, n, yes) == 0, "  r = s = 1 converts and reaches the hook");
        n = der2(zero, zero, d);
        const uint8_t z[] = {0x30, 0x06, 0x02, 0x01, 0x00, 0x02, 0x01, 0x00};
        CHECK(n == sizeof z && memcmp(d, z, n) == 0 && relsig::verify(only1, 1, DIGEST, d, n, yes) == -1,
              "  verify refuses r = s = 0 although the hook would say yes (no range check left to PSA)");
        n = der2(ORDER_N, ORDER_N, d);
        CHECK(relsig::verify(only1, 1, DIGEST, d, n, yes) == -1, "  verify refuses r = s = n although the hook would say yes");
    }
    {
        const uint8_t neg[] = {0x30, 0x06, 0x02, 0x01, 0x80, 0x02, 0x01, 0x07};                      // r negative
        const uint8_t nonmin[] = {0x30, 0x07, 0x02, 0x02, 0x00, 0x05, 0x02, 0x01, 0x07};             // 00 05
        const uint8_t empty[] = {0x30, 0x05, 0x02, 0x00, 0x02, 0x01, 0x07};                           // r has no bytes
        const uint8_t onlyr[] = {0x30, 0x03, 0x02, 0x01, 0x05};                                       // no s
        const uint8_t r_over[] = {0x30, 0x04, 0x02, 0x21, 0x00, 0x01};                                // r longer than the sequence
        const uint8_t s_over[] = {0x30, 0x06, 0x02, 0x01, 0x05, 0x02, 0x04, 0x07};                    // so is s
        const uint8_t r_over2[] = {0x30, 0x05, 0x02, 0x05, 0x01, 0x02, 0x03};                         // r takes the s header
        const uint8_t no_ints[] = {0x30, 0x00};
        uint8_t big[2 + 2 + 33 + 2 + 33];                                                             // r = 33 bytes, first not 00
        big[0] = 0x30;
        big[1] = 2 + 33 + 2 + 33;
        big[2] = 0x02;
        big[3] = 33;
        memset(big + 4, 0x11, 33);
        big[37] = 0x02;
        big[38] = 33;
        memset(big + 39, 0x11, 33);
        uint8_t huge[2 + 2 + 34 + 2 + 1];                                                             // r = 34 bytes (00 00 ..)
        huge[0] = 0x30;
        huge[1] = 2 + 34 + 2 + 1;
        huge[2] = 0x02;
        huge[3] = 34;
        memset(huge + 4, 0x00, 34);
        huge[38] = 0x02;
        huge[39] = 1;
        huge[40] = 7;
        CHECK(!conv(neg, raw) && !conv(nonmin, raw) && !conv(empty, raw) && !conv(onlyr, raw) && !conv(r_over, raw) && !conv(s_over, raw) && !conv(r_over2, raw) &&
                  !conv(no_ints, raw) &&
                  !conv(big, sizeof big, raw) && !conv(huge, sizeof huge, raw),
              "malformed integers refused: negative, 00-padded needlessly, empty, missing s, longer than the sequence, over 32 bytes");
        CHECK(!relsig::der_to_raw(nullptr, 8, raw) && !relsig::der_to_raw(SIG_K1, sizeof SIG_K1, nullptr) &&
                  ver(both, 2, DIGEST, SIG_K1, sizeof SIG_K1) == 0 &&
                  relsig::verify(both, 2, DIGEST, SIG_K1, sizeof SIG_K1, nullptr) == -1 &&
                  relsig::verify(both, 2, nullptr, SIG_K1, sizeof SIG_K1, psa_verify) == -1,
              "null pointers refused, not read");
    }

    // ---- the shipped key table ----
    {
        bool ok = kReleaseKeyCount >= 1 && kReleaseKeyCount <= 2;
        for (size_t i = 0; ok && i < kReleaseKeyCount; i++) {
            const relsig::Key& k = kReleaseKeys[i];
            psa_key_id_t id;
            ok = k.name && *k.name && k.point[0] == 0x04 && import_point(k.point, &id);   // 0x04 and on the curve
            if (ok) psa_destroy_key(id);
            for (size_t j = 0; ok && j < i; j++)
                ok = strcmp(k.name, kReleaseKeys[j].name) != 0 && memcmp(k.point, kReleaseKeys[j].point, 65) != 0;
        }
        CHECK(ok, "release_keys_well_formed: one or two keys, each named, 0x04 + a point on P-256, none repeated");
    }

    // ---- what the OTA glue decides from the pieces (ota_sig.cpp gathers them on the device) ----
    {
        char out[64];
        CHECK(relsig::sig_url("https://github.com/o/r/releases/download/v1/zhac-ota.bin", out, sizeof out) &&
                  strcmp(out, "https://github.com/o/r/releases/download/v1/zhac-ota.bin.sig") == 0,
              "sig_url_is_image_url_plus_suffix: the image URL and .sig");
        CHECK(relsig::sig_url("https://h/a.bin?token=1&x=y", out, sizeof out) && strcmp(out, "https://h/a.bin.sig?token=1&x=y") == 0,
              "sig_url_is_image_url_plus_suffix: with a query the suffix goes before the ?");
        CHECK(relsig::sig_url("https://h/a.bin?", out, sizeof out) && strcmp(out, "https://h/a.bin.sig?") == 0 &&
                  relsig::sig_url("https://h/a.bin#f", out, sizeof out) && strcmp(out, "https://h/a.bin.sig#f") == 0,
              "sig_url_is_image_url_plus_suffix: a bare ? and a #fragment likewise");
        const char* u = "https://h/path/a.bin";   // 20 chars: needs 25 bytes with the suffix and the NUL
        char fit[25], nofit[24];
        CHECK(relsig::sig_url(u, fit, sizeof fit) && strcmp(fit, "https://h/path/a.bin.sig") == 0,
              "sig_url_too_long_refused: the exact fit is taken");
        memset(nofit, 'x', sizeof nofit);
        CHECK(!relsig::sig_url(u, nofit, sizeof nofit) && !relsig::sig_url("https://h/a?q=1", nofit, 14) &&
                  !relsig::sig_url(nullptr, out, sizeof out) && !relsig::sig_url(u, nullptr, 40) && !relsig::sig_url(u, out, 0),
              "sig_url_too_long_refused: one byte short, a query that no longer fits, null and zero cap refused");
        CHECK(nofit[0] == '\0', "sig_url_too_long_refused: and the output is left empty, never half a URL");
    }
    {
        CHECK(strcmp(relsig::sig_outcome_text(relsig::SigOutcome::Missing), "signature missing") == 0 &&
                  strcmp(relsig::sig_outcome_text(relsig::SigOutcome::Unreadable), "signature unreadable") == 0 &&
                  strcmp(relsig::sig_outcome_text(relsig::SigOutcome::NoKey), "signature does not match a release key") == 0 &&
                  strcmp(relsig::sig_outcome_text(relsig::SigOutcome::CheckFailed), "signature check failed") == 0 &&
                  strcmp(relsig::sig_outcome_text(relsig::SigOutcome::Ok), "") == 0,
              "outcome_texts_match_ui_strings: the four UI texts, empty for Ok");
        CHECK(relsig::sig_outcome_text(static_cast<relsig::SigOutcome>(99)) != nullptr &&
                  *relsig::sig_outcome_text(static_cast<relsig::SigOutcome>(99)) != '\0',
              "outcome_texts_match_ui_strings: a value outside the enum is still a refusal text, never null or empty");
        CHECK(relsig::kSigMax == 80 && relsig::sig_body_ok(1) && relsig::sig_body_ok(70) && relsig::sig_body_ok(80),
              "sig_body_cap_refused: up to 80 bytes pass the size gate");
        CHECK(!relsig::sig_body_ok(81) && !relsig::sig_body_ok(4096) && !relsig::sig_body_ok(0),
              "sig_body_cap_refused: 81 bytes and more are refused (so is nothing at all)");
        using relsig::SigOutcome;
        using relsig::OtaStep;
        CHECK(relsig::ota_decide(SigOutcome::Ok) == OtaStep::Finish, "abort_not_finish_on_failure: only Ok finishes");
        CHECK(relsig::ota_decide(SigOutcome::Missing) == OtaStep::Abort && relsig::ota_decide(SigOutcome::Unreadable) == OtaStep::Abort &&
                  relsig::ota_decide(SigOutcome::NoKey) == OtaStep::Abort && relsig::ota_decide(SigOutcome::CheckFailed) == OtaStep::Abort &&
                  relsig::ota_decide(static_cast<SigOutcome>(99)) == OtaStep::Abort,
              "abort_not_finish_on_failure: the other four abort, and so does anything unknown");
    }

    printf("%s (%d failure(s))\n", s_fail ? "FAILED" : "ALL PASS", s_fail);
    return s_fail;
}
