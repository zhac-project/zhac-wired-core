// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_interview_merge -- what an interview owns of a device record.
//
// An interview works on a snapshot for seconds to minutes. Meanwhile a rejoin
// moves the short address, a late Basic report brings the identity, a leave
// marks the device removed, configure finishes, reports refresh last_seen and
// link quality. Copying the whole snapshot back threw all of that away and
// persisted the stale record (review F07). Only the fields the interview read
// are merged; everything else stays as the live record has it. Call under the
// pool lock.
#pragma once

#include <cstring>

#include "zap_common.h"

// Whether this interview reads the device's Basic cluster: when it has no identity yet, and also when it has one but
// the hub keeps no applicationVersion for it (a re-interview of a device paired before the version was kept, or an
// identity that came by the late path): definition matching needs it (HOBEIAN ZG-101Z vs ZG-101ZD; W6-B fix round 2,
// I-B). `app_version`: zhac_adapter_app_version, -1 none.
inline bool interview_reads_basic(bool known_identity, int app_version) {
    return !known_identity || app_version < 0;
}

// The endpoints of the device's answer, or none (`answered` false: asleep, off, out of reach): then what the record has
// stays, and only a device nothing is known of gets endpoint 1. An endpoint that was there before keeps its clusters
// until its own descriptor is read (interview_clusters): a re-interview of a lamp that is off must not cost the hub the
// endpoints it sends commands to.
inline void interview_endpoints(ZapDevice* work, bool answered, const uint8_t* eps, uint8_t n) {
    if (!answered) {
        if (work->endpoint_count == 0) {
            work->endpoint_count = 1;
            work->endpoints[0]   = 1;
        }
        return;
    }
    const ZapDevice old = *work;
    work->endpoint_count = n < 8 ? n : 8;
    std::memset(work->endpoints,    0, sizeof(work->endpoints));
    std::memset(work->clusters,     0, sizeof(work->clusters));
    std::memset(work->clusters_out, 0, sizeof(work->clusters_out));
    for (uint8_t i = 0; i < work->endpoint_count; i++) {
        work->endpoints[i] = eps[i];
        for (uint8_t o = 0; o < old.endpoint_count && o < 8; o++) {
            if (old.endpoints[o] != eps[i]) continue;
            std::memcpy(work->clusters[i],     old.clusters[o],     sizeof(work->clusters[i]));
            std::memcpy(work->clusters_out[i], old.clusters_out[o], sizeof(work->clusters_out[i]));
            break;
        }
    }
}

// The clusters endpoint number `i` answered with (at most ZAP_CLUSTERS_PER_EP each).
inline void interview_clusters(ZapDevice* work, uint8_t i, const uint16_t* in, uint8_t n_in, const uint16_t* out,
                               uint8_t n_out) {
    std::memset(work->clusters[i],     0, sizeof(work->clusters[i]));
    std::memset(work->clusters_out[i], 0, sizeof(work->clusters_out[i]));
    for (uint8_t c = 0; c < n_in;  c++) work->clusters[i][c]     = in[c];
    for (uint8_t c = 0; c < n_out; c++) work->clusters_out[i][c] = out[c];
}

inline void interview_merge(ZapDevice* live, const ZapDevice& iv) {
    // Topology: what this interview read, the record's own where a query got no answer (interview_endpoints).
    live->device_type       = iv.device_type;
    live->manufacturer_code = iv.manufacturer_code;
    live->endpoint_count    = iv.endpoint_count;
    std::memcpy(live->endpoints,    iv.endpoints,    sizeof(live->endpoints));
    std::memcpy(live->clusters,     iv.clusters,     sizeof(live->clusters));
    std::memcpy(live->clusters_out, iv.clusters_out, sizeof(live->clusters_out));

    // Identity and what follows from it -- unless this attempt found none and
    // the live record got one meanwhile (a Basic report on the late path).
    const bool iv_identity   = iv.model_id[0] || iv.manufacturer_name[0];
    const bool live_identity = live->model_id[0] || live->manufacturer_name[0];
    if (iv_identity || !live_identity) {
        std::memcpy(live->model_id, iv.model_id, sizeof(live->model_id));
        std::memcpy(live->manufacturer_name, iv.manufacturer_name, sizeof(live->manufacturer_name));
        live->interview_state = iv.interview_state;
        live->support_state   = iv.support_state;
        if (iv.power_source) live->power_source = iv.power_source;
    }

    if (!live->nwk_addr) live->nwk_addr = iv.nwk_addr;     // a rejoin's newer address wins
    if (iv.last_seen > live->last_seen) live->last_seen = iv.last_seen;
}

// Configured from the start again, whatever came of it before (the configure worker skips a device that is DONE). Call
// under the pool lock.
inline void configure_again(ZapDevice* d) {
    d->configure_state    = static_cast<uint8_t>(ConfigureState::PENDING);
    d->configure_attempts = 0;
}

// Back after leaving (most likely factory-reset and paired again; a plain power cycle does not leave): its bindings
// and reporting are gone, so configure runs again (DONE kept it from that, review F16), and an IAS zone's CIE address
// went too, so it is enrolled again at its next frame (FIX_CIE, C11). The identity is known, so no interview runs
// (rejoin path). Call under the pool lock.
inline void rejoined_after_leave(ZapDevice* d) {
    configure_again(d);
    for (uint8_t e = 0; e < d->endpoint_count && e < 8; e++)
        for (uint8_t c = 0; c < ZAP_CLUSTERS_PER_EP; c++)
            if (d->clusters[e][c] == 0x0500) d->flags |= ZAP_DEV_FIX_CIE;
}
