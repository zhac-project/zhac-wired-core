// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// ota_sig.cpp — see ota_sig.h.
#include "ota_sig.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <strings.h>

#include "backup_crypto.h"   // psa_crypto_init and the streamed SHA-256 (PSA: mbedtls/sha256.h is private on IDF v6)
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ota_redirect.h"
#include "psa/crypto.h"
#include "release_keys.h"
#include "zap_tls.h"

namespace {

const char* TAG = "ota_sig";

// The .sig, whole: a server that drips bytes does not hold the update. The clock is read only between reads, and one
// read can wait up to the socket timeout (also this long): a slow server is always refused, but not at 10 s sharp.
constexpr int64_t kFetchUs = 10 * 1000 * 1000;

struct Hop { char* loc; size_t cap; bool cut; };   // the Location a hop answered with

esp_err_t on_hop_event(esp_http_client_event_t* e) {
    auto* h = static_cast<Hop*>(e->user_data);
    if (h && e->event_id == HTTP_EVENT_ON_HEADER && e->header_key && e->header_value &&
        strcasecmp(e->header_key, "Location") == 0 &&
        snprintf(h->loc, h->cap, "%s", e->header_value) >= static_cast<int>(h->cap))
        h->cut = true;
    return ESP_OK;
}

// Set by psa_verify() when PSA fails for another reason than a signature that does not fit (a key that does not
// import, no memory): ota_sig_verify() then says the check failed, not that no key matches (final review M6). Only the
// update task verifies, one update at a time.
bool s_psa_failed = false;

// The release key check on PSA: import the point as a P-256 public key, verify the hash, drop the key. r and s are
// range-checked before this (relsig::der_to_raw): IDF v6.0's hardware ECDSA verify would take them as they are.
bool psa_verify(const uint8_t point[65], const uint8_t digest[32], const uint8_t raw[64]) {
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&a, 256);
    psa_set_key_usage_flags(&a, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&a, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_key_id_t id;
    psa_status_t s = psa_import_key(&a, point, 65, &id);
    if (s != PSA_SUCCESS) {
        ESP_LOGW(TAG, "a release key did not import (%d)", static_cast<int>(s));
        s_psa_failed = true;
        return false;
    }
    s = psa_verify_hash(id, PSA_ALG_ECDSA(PSA_ALG_SHA_256), digest, 32, raw, 64);
    psa_destroy_key(id);
    if (s != PSA_SUCCESS && s != PSA_ERROR_INVALID_SIGNATURE) {
        ESP_LOGW(TAG, "the signature check ended with PSA status %d", static_cast<int>(s));
        s_psa_failed = true;
    }
    return s == PSA_SUCCESS;
}

// SHA-256 of the first `len` bytes of `part`, read back in 4 KiB pieces: exactly what was written to flash.
bool hash_partition(const esp_partition_t* part, size_t len, uint8_t digest[32]) {
    constexpr size_t kChunk = 4096;
    if (!part || len == 0 || len > part->size) return false;
    std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kChunk]);   // heap: the update task's stack is 8 KB
    backup::Sha256 h;
    if (!buf || !h.begin()) return false;
    for (size_t off = 0; off < len;) {
        const size_t n = std::min(kChunk, len - off);
        if (esp_partition_read(part, off, buf.get(), n) != ESP_OK || !h.update(buf.get(), n)) return false;
        off += n;
    }
    return h.finish(digest);
}

// The body of <image_url>.sig into out->der (one byte more than kSigMax, which only tells a longer body is refused),
// its length in out->len. Ok here means "read", the content is judged by the caller.
relsig::SigOutcome fetch_sig(const char* image_url, OtaSig* out_sig) {
    using relsig::SigOutcome;
    char url[264];   // the update URL is under 256 bytes
    if (!relsig::sig_url(image_url, url, sizeof url)) return SigOutcome::CheckFailed;
    // Signed redirect URLs run to ~1 KB: two heap buffers, as for the image (ota_update.cpp).
    constexpr size_t kUrlMax = 1536;
    std::unique_ptr<char[]> bufs(new (std::nothrow) char[2 * kUrlMax]);
    if (!bufs) return SigOutcome::CheckFailed;
    char* final_url = bufs.get();
    out_sig->net = ota_resolve_redirects(url, final_url, final_url + kUrlMax, kUrlMax, ota_fetch_hop);
    if (out_sig->net != OtaResolve::OK) return SigOutcome::Unreadable;

    esp_http_client_config_t c{};
    c.url = final_url;
    c.crt_bundle_attach = zap_tls_attach;
    c.disable_auto_redirect = true;   // the walk found the end; another redirect is no signature
    c.timeout_ms = static_cast<int>(kFetchUs / 1000);
    c.buffer_size_tx = 2048;
    esp_http_client_handle_t cl = esp_http_client_init(&c);
    if (!cl) return SigOutcome::CheckFailed;
    const int64_t t0 = esp_timer_get_time();
    SigOutcome out = SigOutcome::Unreadable;
    int status = -1;
    if (esp_http_client_open(cl, 0) == ESP_OK) {
        const int64_t clen = esp_http_client_fetch_headers(cl);   // -1 or 0 when not known
        status = esp_http_client_get_status_code(cl);
        if (status == 404 || status == 410) {
            out = SigOutcome::Missing;
        } else if (status == 200 && clen <= static_cast<int64_t>(relsig::kSigMax)) {
            size_t got = 0;
            int r = 1;
            while (got <= relsig::kSigMax && r > 0 && esp_timer_get_time() - t0 < kFetchUs) {
                r = esp_http_client_read(cl, reinterpret_cast<char*>(out_sig->der) + got, static_cast<int>(relsig::kSigMax + 1 - got));
                if (r > 0) got += static_cast<size_t>(r);
            }
            if (r >= 0 && relsig::sig_body_ok(got) && esp_timer_get_time() - t0 < kFetchUs) {
                out_sig->len = got;
                out = SigOutcome::Ok;
            }
        }
    } else {
        out_sig->net = OtaResolve::FAILED;   // no connection: "could not be reached", as for the image
    }
    esp_http_client_cleanup(cl);
    if (out == SigOutcome::Unreadable) ESP_LOGW(TAG, "no readable signature (HTTP status %d)", status);
    return out;
}

}  // namespace

// Not esp_http_client_get_url(): it leaves the query out, and a signed download URL carries its signature there
// (review 2026-10-24 F-04). Moved here from ota_update.cpp, which now uses this one.
int ota_fetch_hop(const char* url, char* next, size_t cap) {
    Hop hop{next, cap, false};
    next[0] = '\0';
    esp_http_client_config_t c{};
    c.url = url;
    c.crt_bundle_attach = zap_tls_attach;   // the CA bundle; dates once the clock is set (HS-11)
    c.disable_auto_redirect = true;
    c.buffer_size_tx = 2048;   // a signed URL in the request line, as in ota_update.cpp
    c.event_handler = on_hop_event;
    c.user_data = &hop;
    esp_http_client_handle_t cl = esp_http_client_init(&c);
    if (!cl) return -1;
    int status = -1;
    if (esp_http_client_open(cl, 0) == ESP_OK) {
        esp_http_client_fetch_headers(cl);
        status = esp_http_client_get_status_code(cl);
        if (status <= 0 || (hop.cut && ota_is_redirect(status))) status = -1;
    }
    esp_http_client_cleanup(cl);
    return status;
}

relsig::SigOutcome ota_sig_fetch(const char* image_url, OtaSig* out) {
    using relsig::SigOutcome;
    if (!out) return SigOutcome::CheckFailed;
    out->len = 0;
    out->net = OtaResolve::OK;
    if (const SigOutcome f = fetch_sig(image_url, out); f != SigOutcome::Ok) return f;
    uint8_t raw[64];
    return relsig::der_to_raw(out->der, out->len, raw) ? SigOutcome::Ok : SigOutcome::Unreadable;   // refuse a bad one now
}

relsig::SigOutcome ota_sig_verify(const esp_partition_t* part, size_t len, const OtaSig& sig) {
    using relsig::SigOutcome;
    uint8_t digest[32];
    if (!backup::crypto_init() || !hash_partition(part, len, digest)) return SigOutcome::CheckFailed;
    s_psa_failed = false;
    const int k = relsig::verify(kReleaseKeys, kReleaseKeyCount, digest, sig.der, sig.len, psa_verify);
    if (k < 0) return s_psa_failed ? SigOutcome::CheckFailed : SigOutcome::NoKey;
    ESP_LOGI(TAG, "release signature verified (key \"%s\")", kReleaseKeys[k].name);
    return SigOutcome::Ok;
}
