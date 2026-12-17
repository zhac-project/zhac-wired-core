// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The release signature of an OTA image (R3, signed releases), the IDF side: hash the image back from the update
// partition, fetch its detached <url>.sig, verify it against the keys of release_keys.h. The decisions (DER, key
// list, texts, URL, size gate) are pure, in release_sig_core.h, host-tested in test/host/release_sig/.
#pragma once

#include <cstddef>

#include "esp_partition.h"
#include "release_sig_core.h"

// Ok when the SHA-256 of the first `len` bytes of `part` (the whole downloaded image) verifies under the signature
// at `image_url` + ".sig" and one of the release keys. Anything else refuses the update (relsig::ota_decide).
// Fetches over TLS (zap_tls), following redirects as the image download does (ota_redirect.h), at most
// relsig::kSigMax bytes, about 10 s. Blocks; run it from the update task, with the download complete.
relsig::SigOutcome ota_sig_check(const esp_partition_t* part, size_t len, const char* image_url);

// One request, headers only, redirects off: the HTTP status, and for a 3xx the Location value as sent
// (ota_follow resolves a relative one). Negative when the server cannot be reached or the Location does not fit in
// `cap` bytes. The step of ota_resolve_redirects (ota_redirect.h) for both the image and its signature.
int ota_fetch_hop(const char* url, char* next, size_t cap);
