// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// An interview works on a snapshot for seconds to minutes. What happened to
// the live record meanwhile must survive its commit (review F07).
#include "../../esp_zb_interview_merge.h"

#include <cstdio>
#include <cstring>

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

static ZapDevice before() {   // the record when the interview took its snapshot
    ZapDevice d{};
    d.ieee_addr = 0xA4C1380000000001ull;
    d.nwk_addr  = 0x1111;
    d.last_seen = 1000;
    std::strcpy(d.friendly_name, "hall");
    return d;
}

int main() {
    // W6-B fix round 2 (I-B): a known device whose applicationVersion the hub does not keep is read again.
    expect("no identity: Basic read", interview_reads_basic(false, -1) && interview_reads_basic(false, 145));
    expect("identity but no version kept: Basic read (re-interview, late identity)", interview_reads_basic(true, -1));
    expect("identity and version kept: no read", !interview_reads_basic(true, 145));

    // The interview's result: topology and identity read from the device.
    ZapDevice iv = before();
    iv.device_type = 2;
    iv.manufacturer_code = 0x1141;
    iv.endpoint_count = 1;
    iv.endpoints[0] = 1;
    iv.clusters[0][0] = 0x0500;
    std::strcpy(iv.model_id, "TS0202");
    std::strcpy(iv.manufacturer_name, "_TZ3000_abc");
    iv.power_source = 3;
    iv.interview_state = static_cast<uint8_t>(InterviewState::IDENTITY_READY);
    iv.support_state = static_cast<uint8_t>(SupportState::MATCHED);
    iv.last_seen = 1005;

    {   // meanwhile: rejoin under a new address, configure done, renamed, seen later
        ZapDevice live = before();
        live.nwk_addr = 0x2222;
        live.configure_state = static_cast<uint8_t>(ConfigureState::DONE);
        std::strcpy(live.friendly_name, "hallway");
        live.last_seen = 1010;
        live.link_quality = 200;
        interview_merge(&live, iv);
        expect("a rejoin's newer address stays", live.nwk_addr == 0x2222);
        expect("configure state stays", live.configure_state == static_cast<uint8_t>(ConfigureState::DONE));
        expect("the user's name stays", std::strcmp(live.friendly_name, "hallway") == 0);
        expect("the later last_seen stays", live.last_seen == 1010);
        expect("link quality stays", live.link_quality == 200);
        expect("topology comes from the interview", live.endpoint_count == 1 && live.clusters[0][0] == 0x0500 &&
                                                    live.device_type == 2 && live.manufacturer_code == 0x1141);
        expect("identity comes from the interview", std::strcmp(live.model_id, "TS0202") == 0 &&
                                                    live.support_state == static_cast<uint8_t>(SupportState::MATCHED));
    }
    {   // meanwhile: a leave marked it removed
        ZapDevice live = before();
        zap_dev_mark_removed(&live);
        interview_merge(&live, iv);
        expect("a removal stays", zap_dev_is_removed(&live));
    }
    {   // meanwhile: a late Basic report brought the identity this attempt missed
        ZapDevice no_id = iv;
        no_id.model_id[0] = no_id.manufacturer_name[0] = '\0';
        no_id.interview_state = static_cast<uint8_t>(InterviewState::IDENTITY_PENDING);
        no_id.support_state = static_cast<uint8_t>(SupportState::UNKNOWN);
        ZapDevice live = before();
        std::strcpy(live.model_id, "TS0202");
        live.interview_state = static_cast<uint8_t>(InterviewState::IDENTITY_READY);
        live.support_state = static_cast<uint8_t>(SupportState::MATCHED);
        interview_merge(&live, no_id);
        expect("the late identity stays", std::strcmp(live.model_id, "TS0202") == 0);
        expect("  and its states", live.interview_state == static_cast<uint8_t>(InterviewState::IDENTITY_READY) &&
                                   live.support_state == static_cast<uint8_t>(SupportState::MATCHED));
    }
    {   // a record that never had an address takes the interview's
        ZapDevice live = before();
        live.nwk_addr = 0;
        interview_merge(&live, iv);
        expect("an empty address is filled", live.nwk_addr == 0x1111);
    }

    {   // Re-interview of a Hue bulb (endpoints 11 and 242) that is off at the wall: every query times out.
        ZapDevice bulb = before();
        bulb.endpoint_count = 2; bulb.endpoints[0] = 11; bulb.endpoints[1] = 242;
        bulb.clusters[0][0] = 0x0006; bulb.clusters_out[0][0] = 0x0019; bulb.clusters_out[1][0] = 0x0021;
        std::strcpy(bulb.model_id, "9290022166");

        ZapDevice work = bulb;
        interview_endpoints(&work, false, nullptr, 0);
        ZapDevice live = bulb;
        interview_merge(&live, work);
        expect("no answer: the endpoints stay", live.endpoint_count == 2 && live.endpoints[0] == 11 && live.endpoints[1] == 242);
        expect("  and their clusters", live.clusters[0][0] == 0x0006 && live.clusters_out[0][0] == 0x0019 &&
                                       live.clusters_out[1][0] == 0x0021);

        // The list came, in another order and with a new endpoint; only the new one's descriptor was read.
        const uint8_t eps[] = {242, 11, 12};
        const uint16_t in[] = {0x0000, 0x0300};
        work = bulb;
        interview_endpoints(&work, true, eps, 3);
        interview_clusters(&work, 2, in, 2, nullptr, 0);
        expect("the device's list replaces the old one", work.endpoint_count == 3 && work.endpoints[0] == 242 &&
                                                         work.endpoints[1] == 11 && work.endpoints[2] == 12);
        expect("  an endpoint whose descriptor failed keeps its clusters", work.clusters[1][0] == 0x0006 &&
               work.clusters_out[1][0] == 0x0019 && work.clusters[0][0] == 0 && work.clusters_out[0][0] == 0x0021);
        expect("  a new one gets what was read", work.clusters[2][1] == 0x0300 && work.clusters_out[2][0] == 0);

        // A descriptor that was read replaces the whole list of its endpoint, and an endpoint that went takes its own along.
        const uint8_t one[] = {11};
        const uint16_t now_in[] = {0x0008};
        work = bulb;
        interview_endpoints(&work, true, one, 1);
        interview_clusters(&work, 0, now_in, 1, nullptr, 0);
        expect("a descriptor that was read replaces the clusters", work.clusters[0][0] == 0x0008 && work.clusters_out[0][0] == 0);
        expect("an endpoint that is gone leaves nothing", work.endpoint_count == 1 && work.endpoints[1] == 0 &&
                                                          work.clusters_out[1][0] == 0);

        ZapDevice fresh = before();   // a new device that sleeps through the query
        interview_endpoints(&fresh, false, nullptr, 0);
        expect("nothing known and no answer: endpoint 1", fresh.endpoint_count == 1 && fresh.endpoints[0] == 1);
    }

    {   // C11: back after leaving (factory reset, paired again): configured again, and an IAS zone re-enrolled at its
        // next frame -- its CIE address went with the reset, and the identity is known, so no interview runs.
        ZapDevice d{};
        d.endpoint_count = 1; d.endpoints[0] = 1; d.clusters[0][2] = 0x0500;
        d.configure_state = static_cast<uint8_t>(ConfigureState::DONE); d.configure_attempts = 3;
        rejoined_after_leave(&d);
        expect("rejoined after a leave: configure again", d.configure_state == static_cast<uint8_t>(ConfigureState::PENDING) &&
               d.configure_attempts == 0);
        expect("  an IAS zone re-enrolled at its next frame", (d.flags & ZAP_DEV_FIX_CIE) != 0);
        ZapDevice plug{};
        plug.endpoint_count = 1; plug.endpoints[0] = 1; plug.clusters[0][0] = 0x0006; plug.clusters_out[0][0] = 0x0500;
        rejoined_after_leave(&plug);
        expect("  not a device that only sends to IAS (output cluster)", (plug.flags & ZAP_DEV_FIX_CIE) == 0);
    }

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\ninterview merge OK\n", g_fail);
    return g_fail;
}
