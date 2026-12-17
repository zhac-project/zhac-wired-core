// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The release signature of an OTA image (R3, signed releases), the IDF side: fetch its detached <url>.sig, hash the
// image back from the update partition, verify it against the keys of release_keys.h. The decisions (DER, key
// list, texts, URL, size gate) are pure, in release_sig_core.h, host-tested in test/host/release_sig/.
#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_partition.h"
#include "ota_redirect.h"
#include "release_sig_core.h"

// The signature takes two steps, one TLS session at a time (the S31's internal RAM has room for one):
//   1. ota_sig_fetch(), BEFORE the image download starts: the detached signature at `image_url` + ".sig", over TLS
//      (zap_tls), redirects followed as the image's are (ota_redirect.h), at most relsig::kSigMax bytes, about 10 s
//      (the clock is read between reads: a slow server is refused, but may take longer). Its connection is closed
//      again when it returns. A missing or unreadable signature refuses the update here, before any image byte is
//      fetched.
//   2. ota_sig_verify(), after the download and before esp_https_ota_finish(): SHA-256 of the first `len` bytes of
//      `part` (the whole image as written to flash), checked against the signature and the release keys.
// Anything but Ok refuses the update (relsig::ota_decide). Both block: run them from the update task.
struct OtaSig {
    uint8_t der[relsig::kSigMax + 1];   // the signature as fetched: a DER sequence, already shown well-formed
    size_t len = 0;
    OtaResolve net = OtaResolve::OK;    // not OK: the .sig's server could not be reached, or redirected wrongly
};

// Ok: `*out` holds a well-formed DER signature (not yet checked against anything). Unreadable with out->net set: the
// server was the problem (its redirect walk, or the request itself), told with the image's texts.
relsig::SigOutcome ota_sig_fetch(const char* image_url, OtaSig* out);

// Ok: the image in `part` is signed by one of the release keys.
relsig::SigOutcome ota_sig_verify(const esp_partition_t* part, size_t len, const OtaSig& sig);

// One request, headers only, redirects off: the HTTP status, and for a 3xx the Location value as sent
// (ota_follow resolves a relative one). Negative when the server cannot be reached or the Location does not fit in
// `cap` bytes. The step of ota_resolve_redirects (ota_redirect.h) for both the image and its signature.
int ota_fetch_hop(const char* url, char* next, size_t cap);
