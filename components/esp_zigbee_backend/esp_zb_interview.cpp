// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_interview -- Phase 2. Turning a device announcement into a usable
// ZapDevice.
//
// WHAT AN INTERVIEW IS HERE
// -------------------------
// The rest of ZHAC reads the result:
//
//   Node_Desc_req      -> logical device type + manufacturer code
//   Active_EP_req      -> endpoint list                     -> TOPOLOGY_READY
//   Simple_Desc_req/ep -> in/out cluster lists, registered with the adapter
//   Basic 0x0000 read  -> manufacturerName + modelIdentifier -> IDENTITY_READY
//   zhac_adapter_has_def()                                   -> support_state
//   persist + EventType::DEVICE_JOIN
//
// Those two identity strings are the whole point: they are what selects one of
// the 6,235 device definitions. Without them a device decodes as nothing.
//
// WHY A TASK AND NOT A CALLBACK CHAIN
// -----------------------------------
// esp-zigbee's ZDO API is asynchronous -- every request takes a completion
// callback. Expressing a 4-stage, per-endpoint, retrying sequence as nested
// callbacks would spread one logical operation across a dozen entry points
// with no obvious place to keep retry state. Instead each request is issued
// and then awaited on a semaphore from a dedicated task, which reads top to
// bottom. The callbacks do nothing
// but copy their result into a slot and post the semaphore.
//
// Only one interview runs at a time, so a single set of result slots is safe.
// That is also correct behaviour: interviewing two devices at once on a
// single-radio coordinator just makes both slower and more likely to time out.
#include "sdkconfig.h"

#include "esp_zb_interview.h"
#include "esp_zigbee_backend.h"   // esp_zigbee_backend_wall_clock_s
#include "esp_zb_linkstat.h"
#include "esp_zb_lock.h"
#include "esp_zb_admit.h"
#include "esp_zb_forget_log.h"
#include "esp_zb_interview_merge.h"
#include "esp_zb_ias_enroll.h"
#include "esp_zb_iv_requeue.h"
#include "esp_zb_req_gen.h"

#include "device_shadow.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "event_bus.h"
#include "ezbee/zdo/zdo_dev_srv_disc.h"
#include "ezbee/zdo/zdo_type.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "zhac_task.h"
#include "task_stacks.h"
#include "zap_common.h"
#include "zap_store.h"
#include "esp_zb_zcl_frame.h"
#include "zhc_adapter.h"
#include "zigbee_interview_utils.h"
#include "zigbee_configure_queue.h"
#include "zigbee_mgr.h"   // zigbee_pool_remove
#include "zcl_seq.h"
#include "zigbee_pool.h"

#include <atomic>
#include <cstdlib>
#include <cstring>

static const char* TAG = "esp_zb_iv";

namespace {

struct JoinReq {
    uint64_t ieee;
    uint16_t nwk;
    uint8_t  attempts_done;   // > 0 when re-queued after yielding to a peer
    bool     on_frame;        // queued by a frame (zb_interview_note_traffic): void once the device is identified
    uint32_t seq;             // queue counter when first queued (esp_zb_forget_log.h)
};

// Queue counter and recent deletes: a delete cancels the requests queued
// before it, not a new join after it (review F15).
std::atomic<uint32_t> s_join_seq{0};
ForgetLog             s_forgotten;
portMUX_TYPE          s_forget_mux = portMUX_INITIALIZER_UNLOCKED;

bool forgotten(const JoinReq& r) {
    taskENTER_CRITICAL(&s_forget_mux);
    const bool c = s_forgotten.cancelled(r.ieee, r.seq);
    taskEXIT_CRITICAL(&s_forget_mux);
    return c;
}

// Which unknown devices may join the pool (review ZR-02, esp_zb_admit.h). Fed
// by the trust-centre signals and permit-join, asked from the stack task.
AdmitGate    s_admit;
portMUX_TYPE s_admit_mux = portMUX_INITIALIZER_UNLOCKED;

// An announce or a frame (`via`) from an IEEE the pool does not have. A
// refusal is logged at most once a minute, with how many there were (a
// forgotten device keeps sending).
bool admit_new(uint64_t ieee, const char* via) {
    const int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_admit_mux);
    const AdmitGate::Verdict v = s_admit.admit(ieee, now);
    taskEXIT_CRITICAL(&s_admit_mux);
    if (v == AdmitGate::Verdict::ADMIT) return true;
    static int64_t  s_log_us  = -60 * 1000000LL;
    static uint32_t s_refused = 0;
    s_refused++;
    if (now - s_log_us > 60 * 1000000LL) {
        s_log_us = now;
        ESP_LOGW(TAG, "%s from unknown %016llx not admitted: %s (%u refused)", via, (unsigned long long)ieee,
                 v == AdmitGate::Verdict::CAPPED ? "too many new devices in 10 min"
                                                 : "not let in by the trust centre, permit-join closed",
                 (unsigned)s_refused);
        s_refused = 0;
    }
    return false;
}

QueueHandle_t     s_join_q   = nullptr;
SemaphoreHandle_t s_step_sem = nullptr;
ReqGen            s_step_gen;   // which request the slot belongs to (esp_zb_req_gen.h)

// ── ZDO result slots ─────────────────────────────────────────────────────
// Written by the stack's callback, read by the interview task after taking
// s_step_sem. Single-interview-at-a-time makes one set sufficient.
bool     s_step_ok = false;
uint8_t  s_ep_list[8];
uint8_t  s_ep_count = 0;
uint16_t s_in_clusters[ZAP_CLUSTERS_PER_EP];
uint16_t s_out_clusters[ZAP_CLUSTERS_PER_EP];
uint8_t  s_n_in = 0, s_n_out = 0;
uint16_t s_profile_id = 0, s_device_id = 0;
uint8_t  s_logical_type = 0;
uint16_t s_node_mfg_code = 0;

// ── Basic-read sniffing ──────────────────────────────────────────────────
// The Basic cluster read goes out as a raw ZCL frame over APS, so its reply
// arrives through the normal APS indication path rather than a ZDO callback.
// s_basic_nwk is the "armed" flag: non-zero means the interview task is
// waiting for a Basic response from that short address.
volatile uint16_t s_basic_nwk = 0;
volatile uint16_t s_sniff_cluster = 0x0000;   // the cluster whose read answer is awaited: Basic, or ssIasZone (C11)
volatile uint8_t  s_sniff_ep  = 0;            // the read's endpoint and TSN (ssIasZone checks both: zhc_zcl::sniff_accepts)
volatile uint8_t  s_sniff_tsn = 0;
SemaphoreHandle_t s_basic_sem = nullptr;
uint8_t           s_basic_buf[128];
uint8_t           s_basic_len = 0;

// Device being interviewed right now, 0 = idle. Read by zb_interview_enqueue
// to drop repeat announces: a joining device often announces several times
// while the interview is still running, and each of those would otherwise
// occupy a queue slot and trigger a full redundant re-interview afterwards.
volatile uint64_t s_active_ieee = 0;
// Given from the APS hook (and from a rejoin announce) whenever a frame
// arrives from the device under interview: a sleepy end-device is awake right
// then, so the retry loop stops sleeping and fires the next attempt at once.
// Same shape as the ZNP path's s_wake_sem.
SemaphoreHandle_t s_wake_sem = nullptr;
// Set when a DIFFERENT device is queued while an attempt runs: that device just
// announced, so it is awake now, and the running attempt (up to ~40 s of
// timeouts on a sleeping device) must stop within a step slice so the
// announcer is interviewed while it still listens. Without this a re-paired
// remote waited behind every other sleepy device's retries and was asleep
// again by its turn -- "no manufacturer, no model" after several re-pairs.
volatile bool s_preempt = false;
// The attempt that runs is the last one: an announce of its device cannot count on a next attempt to use the new
// address, so the first one queues a new interview (zb_interview_enqueue takes the flag).
std::atomic<bool> s_last_attempt{false};

// The device under interview sent something: wake its retry loop. True when it is that device.
bool wake_if_active(uint64_t ieee) {
    if (ieee == 0 || ieee != s_active_ieee) return false;
    if (s_wake_sem) xSemaphoreGive(s_wake_sem);
    return true;
}

// A record's interview state and short address, read in place under the pool lock: no record copy per frame. iv 0xFF:
// not in the pool, or removed.
struct IvSeen { uint8_t iv = 0xFF; uint16_t nwk = 0; };
IvSeen iv_seen(uint64_t ieee) {
    IvSeen s;
    zigbee_pool_with_device(ieee, [](ZapDevice* d, void* c) {
        if (!zap_dev_is_removed(d)) *static_cast<IvSeen*>(c) = IvSeen{d->interview_state, d->nwk_addr};
    }, &s);
    return s;
}

// Which unidentified devices a frame queued an interview for (esp_zb_iv_requeue.h), and whether a full queue was
// said: the Zigbee stack task only (zb_interview_note_traffic).
IvRequeue s_requeue;
static_assert(IvRequeue::kNone == static_cast<uint8_t>(InterviewState::NONE) &&
              IvRequeue::kIdentityPending == static_cast<uint8_t>(InterviewState::IDENTITY_PENDING));
bool      s_requeue_full_said = false;

constexpr uint32_t kSliceMs = 200;
constexpr uint32_t kZdoTimeoutMs   = 5000;
constexpr uint32_t kBasicTimeoutMs = 5000;

// Sleepy end-devices (Aqara buttons, contact sensors) only wake briefly.
// Matches the ZNP path's budget: 10 attempts, 30 s apart, covers typical
// 2-5 minute Xiaomi wake cycles. Mains devices finish on attempt 1.
constexpr int      kMaxAttempts    = 10;
constexpr uint32_t kRetryDelayMs   = 30000;
// Sleepy end-devices (Tuya remotes such as the MiBoxer FUT089Z, Xiaomi
// sensors) wake for a few hundred ms after a button press and poll their
// parent then. One 5 s read every 30 s leaves nothing queued for them most of
// the time; five back-to-back reads keep a frame pending for ~25 s per
// endpoint, so a press inside that window is answered (ZNP path: 5 x 5 s).
constexpr int      kBasicReadsPerEp = 5;
constexpr uint32_t kBasicRetryGapMs = 400;
void step_done(bool ok) {
    s_step_ok = ok;
    xSemaphoreGive(s_step_sem);
}

// Claim the slot for a new request: drop a stale post and start a new
// generation. Call with the stack lock held (see esp_zb_req_gen.h).
void* step_begin() {
    xSemaphoreTake(s_step_sem, 0);
    return s_step_gen.begin();
}

bool step_wait(uint32_t timeout_ms) {
    // Wait in slices so a newcomer's announce can cut a hopeless wait short.
    BaseType_t got = pdFALSE;
    for (uint32_t waited = 0; waited < timeout_ms && got != pdTRUE; waited += kSliceMs) {
        got = xSemaphoreTake(s_step_sem, pdMS_TO_TICKS(kSliceMs));
        if (got != pdTRUE && s_preempt) break;
    }
    // Done with this request either way: a reply that turns up later must not
    // complete the next one.
    s_step_gen.expire();
    return got == pdTRUE && s_step_ok;
}

// ── ZDO callbacks: copy into the slot, post, return ───────────────────────

void on_node_desc(const ezb_zdo_node_desc_req_result_t* r, void* ctx) {
    if (!s_step_gen.current(ctx)) return;   // its waiter gave up
    if (!r || r->error != 0 || !r->rsp || r->rsp->status != EZB_ZDP_STATUS_SUCCESS) {
        step_done(false);
        return;
    }
    // Logical type is the low 3 bits of node_flags: 0 = coordinator,
    // 1 = router, 2 = end device. Same field the ZNP path masked with 0x07.
    s_logical_type  = static_cast<uint8_t>(r->rsp->node_desc.node_flags & 0x07);
    s_node_mfg_code = r->rsp->node_desc.manufacturer_code;
    step_done(true);
}

void on_active_ep(const ezb_zdo_active_ep_req_result_t* r, void* ctx) {
    if (!s_step_gen.current(ctx)) return;   // its waiter gave up
    if (!r || r->error != 0 || !r->rsp || r->rsp->status != EZB_ZDP_STATUS_SUCCESS ||
        !r->rsp->active_ep_list) {
        step_done(false);
        return;
    }
    s_ep_count = r->rsp->active_ep_count;
    if (s_ep_count > sizeof(s_ep_list)) s_ep_count = sizeof(s_ep_list);
    std::memcpy(s_ep_list, r->rsp->active_ep_list, s_ep_count);
    step_done(s_ep_count > 0);
}

void on_simple_desc(const ezb_zdo_simple_desc_req_result_t* r, void* ctx) {
    if (!s_step_gen.current(ctx)) return;   // its waiter gave up
    if (!r || r->error != 0 || !r->rsp || r->rsp->status != EZB_ZDP_STATUS_SUCCESS) {
        step_done(false);
        return;
    }
    const ezb_af_simple_desc_t& d = r->rsp->desc;
    s_profile_id = d.app_profile_id;
    s_device_id  = d.app_device_id;
    s_n_in  = d.app_input_cluster_count;
    s_n_out = d.app_output_cluster_count;
    if (s_n_in  > ZAP_CLUSTERS_PER_EP) s_n_in  = ZAP_CLUSTERS_PER_EP;
    if (s_n_out > ZAP_CLUSTERS_PER_EP) s_n_out = ZAP_CLUSTERS_PER_EP;

    // One flat array: inputs first, outputs from app_input_cluster_count.
    // Note the truncation above applies to what we STORE; the offset into the
    // source list must still use the device's real input count.
    if (d.app_cluster_list) {
        for (uint8_t i = 0; i < s_n_in; i++) s_in_clusters[i] = d.app_cluster_list[i];
        for (uint8_t i = 0; i < s_n_out; i++) {
            s_out_clusters[i] = d.app_cluster_list[d.app_input_cluster_count + i];
        }
    } else {
        s_n_in = s_n_out = 0;
    }
    step_done(true);
}

// ── ZDO request wrappers ──────────────────────────────────────────────────

bool req_node_desc(uint16_t nwk) {
    ezb_zdo_node_desc_req_t req{};
    req.dst_nwk_addr = nwk;
    req.field.nwk_addr_of_interest = nwk;
    req.cb = on_node_desc;
    {
        // Lock only around the request; the result is posted by a callback on
        // the stack task, which needs the lock back before step_wait can end.
        zb_lock::Guard g;
        if (!g) return false;
        req.user_ctx = step_begin();
        if (ezb_zdo_node_desc_req(&req) != 0) { s_step_gen.expire(); return false; }
    }
    return step_wait(kZdoTimeoutMs);
}

bool req_active_ep(uint16_t nwk) {
    ezb_zdo_active_ep_req_t req{};
    req.dst_nwk_addr = nwk;
    req.field.nwk_addr_of_interest = nwk;
    req.cb = on_active_ep;
    {
        // Lock only around the request; the result is posted by a callback on
        // the stack task, which needs the lock back before step_wait can end.
        zb_lock::Guard g;
        if (!g) return false;
        req.user_ctx = step_begin();
        if (ezb_zdo_active_ep_req(&req) != 0) { s_step_gen.expire(); return false; }
    }
    return step_wait(kZdoTimeoutMs);
}

bool req_simple_desc(uint16_t nwk, uint8_t ep) {
    ezb_zdo_simple_desc_req_t req{};
    req.dst_nwk_addr = nwk;
    req.field.nwk_addr_of_interest = nwk;
    req.field.endpoint = ep;
    req.cb = on_simple_desc;
    {
        // Lock only around the request; the result is posted by a callback on
        // the stack task, which needs the lock back before step_wait can end.
        zb_lock::Guard g;
        if (!g) return false;
        req.user_ctx = step_begin();
        if (ezb_zdo_simple_desc_req(&req) != 0) { s_step_gen.expire(); return false; }
    }
    return step_wait(kZdoTimeoutMs);
}

// ── Basic-cluster identity read ───────────────────────────────────────────

// Profile-wide Read Attributes on cluster 0x0000 (zhc_zcl::read_attributes).
//   [0] frame control 0x10 -- profile-wide, client->server, no mfg code,
//       default response off (herdsman's interview reads; C9 review M5)
//   [1] transaction sequence number
//   [2] command 0x00 = Read Attributes
//   [3..] attribute ids, little endian
// Set when the stack would not even queue a Basic read (buffer pool spent by
// frames still pending for the sleeping device): more reads only make it
// worse, the queued one is waiting for the device's next poll.
bool s_basic_send_failed = false;

bool read_basic_once(uint16_t nwk, uint8_t ep, uint8_t tsn) {
    static const uint8_t kAttrs[] = {
        0x01, 0x00,   // 0x0001 applicationVersion (definition matching, zhac_adapter_set_app_version)
        0x04, 0x00,   // 0x0004 manufacturerName
        0x05, 0x00,   // 0x0005 modelIdentifier
        0x07, 0x00,   // 0x0007 powerSource -- ignored by the helper, harmless
    };
    uint8_t frame[3 + sizeof(kAttrs)];
    zhc_zcl::read_attributes(frame, sizeof(frame), tsn, kAttrs, sizeof(kAttrs) / 2, 0);

    s_basic_len = 0;
    xSemaphoreTake(s_basic_sem, 0);
    s_sniff_cluster = 0x0000;
    s_sniff_ep  = ep;
    s_sniff_tsn = tsn;
    s_basic_nwk = nwk;              // arm the sniffer before sending (last: it is the armed flag)

    const bool sent = esp_zb_af_send(nwk, ep, 0x0000, frame, sizeof(frame));
    s_basic_send_failed = !sent;
    if (!sent) {
        s_basic_nwk = 0;
        return false;
    }
    bool got = false;
    for (uint32_t waited = 0; waited < kBasicTimeoutMs && !got; waited += kSliceMs) {
        got = xSemaphoreTake(s_basic_sem, pdMS_TO_TICKS(kSliceMs)) == pdTRUE;
        if (!got && s_preempt) break;
    }
    s_basic_nwk = 0;
    return got && s_basic_len > 0;
}

// Pull Basic attr 0x0007 (powerSource, ENUM8) out of a Read Attributes
// Response. zigbee_parse_basic_identity extracts model / manufacturer /
// manufacturer-code but not this one, so it stayed 0 ("unknown") on every
// device and the UI showed "Power Source: —" for a battery sensor that had
// just told us it runs on a battery.
//
// Record layout after the 3-byte header: attr_id(2 LE) | status(1) |
// [type(1) | value(N)] -- type+value present only when status == SUCCESS.
// Walk it rather than assuming attribute order; devices reorder freely.
uint8_t parse_power_source(const uint8_t* d, uint8_t len) {
    if (!d || len < 3) return 0;
    size_t p = ((d[0] & 0x04) ? 5u : 3u);   // skip header (+2 if manuf-specific)
    while (p + 3 <= len) {
        const uint16_t attr = static_cast<uint16_t>(d[p]) |
                              static_cast<uint16_t>(d[p + 1] << 8);
        const uint8_t status = d[p + 2];
        p += 3;
        if (status != 0x00) continue;       // failed read: no type/value follows
        if (p >= len) break;
        const uint8_t type = d[p++];
        uint8_t vlen = 0;
        switch (type) {
            case 0x30: case 0x20: case 0x18: case 0x10: vlen = 1; break;
            case 0x31: case 0x21: case 0x29: case 0x19: vlen = 2; break;
            case 0x23: case 0x2B: vlen = 4; break;
            case 0x42:                       // char string: length-prefixed
                if (p >= len) return 0;
                vlen = d[p] == 0xFF ? 1 : static_cast<uint8_t>(1 + d[p]);   // 0xFF: no value, nothing follows
                break;
            default: return 0;               // unknown width -> cannot walk on
        }
        if (p + vlen > len) break;
        if (attr == 0x0007 && vlen >= 1) return d[p];
        p += vlen;
    }
    return 0;
}

// Probe endpoints that advertise Basic first (shared helper), then the rest.
bool read_basic(ZapDevice* work, uint16_t nwk) {
    uint8_t order[8];
    const uint8_t n = zigbee_interview_build_basic_probe_order(*work, order, sizeof(order));
    for (uint8_t i = 0; i < n; i++) {
        bool got = false;
        for (int r = 0; r < kBasicReadsPerEp && !got && !s_preempt && !s_basic_send_failed; r++) {
            if (r) vTaskDelay(pdMS_TO_TICKS(kBasicRetryGapMs));
            got = read_basic_once(nwk, order[i], zcl_seq_next());
        }
        if (!got) continue;
        // manufacturer_code from the Basic read wins over the node descriptor's
        // only when the read actually carried it; seed with what we have.
        uint16_t mfg_code = work->manufacturer_code;
        const bool any = zigbee_parse_basic_identity(
            s_basic_buf, s_basic_len,
            work->model_id, sizeof(work->model_id),
            work->manufacturer_name, sizeof(work->manufacturer_name),
            &mfg_code);
        if (const uint8_t ps = parse_power_source(s_basic_buf, s_basic_len)) {
            work->power_source = ps;
        }
        // z2m fingerprints may name it (HOBEIAN ZG-101Z: 145); kept with the device's values (W6-B2 H6).
        zhac_adapter_set_app_version(work->ieee_addr, zigbee_parse_app_version(s_basic_buf, s_basic_len));
        if (any) {
            work->manufacturer_code = mfg_code;
            if (work->model_id[0] || work->manufacturer_name[0]) return true;
        }
    }
    return false;
}

// ── IAS zone enrolment (C11, esp_zb_ias_enroll.h) ─────────────────────────
// One read of iasCieAddr + zoneState through the same sniffer as the Basic read; only its own answer (TSN and
// endpoint) counts. Another device's announce ends the wait only after kIasPreemptGraceMs: an awake device answers
// well inside that, so its enrolment is not cut short (review M-4); a sleeping one is given up for the announcer.
constexpr uint32_t kIasPreemptGraceMs = 1000;
zhc_ias::State read_ias_once(uint16_t nwk, uint8_t ep) {
    uint8_t frame[8];
    const uint8_t tsn = zcl_seq_next();
    const size_t n = zhc_zcl::read_ias_state(frame, sizeof(frame), tsn);
    s_basic_len = 0;
    xSemaphoreTake(s_basic_sem, 0);
    s_sniff_cluster = 0x0500;
    s_sniff_ep  = ep;
    s_sniff_tsn = tsn;
    s_basic_nwk = nwk;
    bool got = n && esp_zb_af_send(nwk, ep, 0x0500, frame, n);
    if (got) {
        got = false;
        for (uint32_t waited = 0; waited < kBasicTimeoutMs && !got; waited += kSliceMs) {
            got = xSemaphoreTake(s_basic_sem, pdMS_TO_TICKS(kSliceMs)) == pdTRUE;
            if (!got && s_preempt && waited + kSliceMs >= kIasPreemptGraceMs) break;
        }
    }
    s_basic_nwk = 0;
    s_sniff_cluster = 0x0000;
    zhc_zcl::IasState st{};
    if (!got || !zhc_zcl::parse_ias_state(s_basic_buf, s_basic_len, &st)) return zhc_ias::State{false, 0, 0};
    return zhc_ias::State{true, st.cie, st.zone_state};
}

// zigbee-herdsman's interview enrolment on every endpoint with an ssIasZone input cluster (zhc_ias::enroll_all): a
// zone sends its Zone Enroll Request only once its CIE address is written, so a sensor with no binding (LPC-V1,
// ZigUSB_C6) never enrolled. True when the device goes to the repair at its next frame (FIX_CIE) instead of failing
// the interview as herdsman does: a zone that did not end enrolled (asleep, no answer, never enrolled), or no identity
// yet (`awake` false: the Basic read went unanswered, nothing is sent now).
bool enroll_ias(const ZapDevice& work, uint64_t ieee, uint16_t nwk, bool awake) {
    const uint64_t coord = zigbee_mgr_coordinator_ieee();
    return zhc_ias::enroll_all(work, coord, awake, [&](uint8_t ep) {
        const zhc_ias::Result r = zhc_ias::enroll(coord,
            [&] { return read_ias_once(nwk, ep); },
            [&] {
                uint8_t f[16];
                const size_t n = zhc_zcl::write_cie_address(f, sizeof(f), zcl_seq_next(), coord);
                return n && esp_zb_af_send(nwk, ep, 0x0500, f, n);
            },
            [&] {
                uint8_t f[8];
                const size_t n = zhc_zcl::zone_enroll_response(f, sizeof(f), zcl_seq_next(), zhc_ias::kZoneId);
                return n && esp_zb_af_send(nwk, ep, 0x0500, f, n);
            },
            // Not cut by another device's announce: only an unanswered read gives up (read_ias_once, M-4).
            [](uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); return true; });
        static const char* const kWhat[] = {"already enrolled", "enrolled", "did not enrol -- again at its next frame",
                                            "no answer -- enrolled at its next frame", "not sent -- at its next frame"};
        ESP_LOGI(TAG, "%016llx ep %u IAS zone: %s%s", (unsigned long long)ieee, ep, kWhat[static_cast<int>(r)],
                 r == zhc_ias::Result::NoAnswer && s_preempt ? " (another device announced)" : "");
        return r;
    }, [] { return static_cast<bool>(s_preempt); });
}

// The zone's status as it is now (zoneStatus): a zone notifies only a change, so a smoke or door sensor would show
// nothing until its first one. The answer goes through the decoder like any frame; a definition that reads only the
// notification (as z2m's does then) ignores it. Not waited for.
void read_zone_status(uint16_t nwk, uint8_t ep) {
    uint8_t f[8];
    const size_t n = zhc_zcl::read_zone_status(f, sizeof(f), zcl_seq_next());
    if (n) esp_zb_af_send(nwk, ep, 0x0500, f, n);
}

// ── The interview ─────────────────────────────────────────────────────────

// Merge what the interview read into the live pool slot under the lock
// (esp_zb_interview_merge.h).
struct CommitCtx {
    const ZapDevice* src;
    bool             nwk_changed;
};

void commit_fn(ZapDevice* live, void* ctx) {
    auto* c = static_cast<CommitCtx*>(ctx);
    const uint16_t old_nwk = live->nwk_addr;
    interview_merge(live, *c->src);
    c->nwk_changed = (old_nwk != live->nwk_addr);
}

bool do_interview(uint64_t ieee, uint16_t nwk) {
    ZapDevice work{};
    if (!zigbee_pool_snapshot(ieee, &work)) {
        ESP_LOGW(TAG, "%016llx vanished from pool before interview",
                 (unsigned long long)ieee);
        return false;
    }
    work.nwk_addr  = nwk;
    if (const uint32_t t = esp_zigbee_backend_wall_clock_s()) work.last_seen = t;

    // 1. Node descriptor -- logical type + manufacturer code. Not fatal:
    //    plenty of devices answer Active_EP but stall on Node_Desc.
    if (req_node_desc(nwk)) {
        work.device_type       = s_logical_type;
        work.manufacturer_code = s_node_mfg_code;
    } else {
        ESP_LOGD(TAG, "%016llx node_desc failed (non-fatal)",
                 (unsigned long long)ieee);
    }

    // 2. Active endpoints. Sleepy battery devices (MiBoxer FUT089Z, Xiaomi sensors) miss the wake window for this ZDO
    //    step even when their ZCL path works: go on with the endpoints the record has, or, as z2m and the ZNP path do,
    //    with endpoint 1 when it has none, instead of burning the attempt.
    const bool got_eps = req_active_ep(nwk);
    interview_endpoints(&work, got_eps, s_ep_list, s_ep_count);
    if (!got_eps) {
        ESP_LOGW(TAG, "%016llx active_ep failed -- going on with %u endpoint(s), first %u",
                 (unsigned long long)ieee, work.endpoint_count, work.endpoints[0]);
    }

    // 3. Simple descriptor per endpoint -> cluster lists. Not fatal: an asleep device costs one more timeout.
    for (uint8_t i = 0; i < work.endpoint_count && i < 8; i++) {
        const uint8_t ep = work.endpoints[i];
        if (!req_simple_desc(nwk, ep)) {
            ESP_LOGW(TAG, "%016llx ep %u simple_desc failed",
                     (unsigned long long)ieee, ep);
            continue;
        }
        interview_clusters(&work, i, s_in_clusters, s_n_in, s_out_clusters, s_n_out);

        // Feeds the adapter's cluster-aware fallback, so standard ZCL devices
        // with no library definition still expose something usable.
        zhac_adapter_register_endpoint(ieee, ep, s_profile_id, s_device_id,
                                       s_in_clusters, s_n_in,
                                       s_out_clusters, s_n_out);
    }
    work.interview_state = static_cast<uint8_t>(InterviewState::TOPOLOGY_READY);

    // 4. Identity. This is the step that decides whether the device is usable,
    //    and the step sleepy devices fail -- hence the retry loop around the
    //    whole interview rather than around individual requests.
    // Identity may already be there from the late path (a Basic report seen
    // by the APS hook) or an earlier attempt. Reading it again only queues
    // more frames for a sleeping device, and a miss used to downgrade a
    // MATCHED device to UNKNOWN. Keep what we have.
    // A known device is read again when the hub keeps no applicationVersion for it (a re-interview of one paired
    // before the version was kept, or an identity from the late path): definition matching needs it (W6-B fix
    // round 2, I-B). Its identity stays whatever that read brings.
    const bool known_identity = work.model_id[0] || work.manufacturer_name[0];
    s_basic_send_failed = false;
    const bool read = interview_reads_basic(known_identity, zhac_adapter_app_version(ieee));
    const bool have_identity = (read && read_basic(&work, nwk)) || known_identity;
    work.interview_state = static_cast<uint8_t>(
        have_identity ? InterviewState::IDENTITY_READY : InterviewState::IDENTITY_PENDING);

    // 5. Definition match.
    if (have_identity) {
        const bool supported = zhac_adapter_has_def(
            ieee,
            work.model_id[0] ? work.model_id : nullptr,
            work.manufacturer_name[0] ? work.manufacturer_name : nullptr);
        work.support_state = static_cast<uint8_t>(
            supported ? SupportState::MATCHED : SupportState::UNMATCHED);

        // Definitions may pin power source for devices that misreport it
        // (z2m's forcePowerSource).
        const uint8_t override_ps = zhac_adapter_power_source_override(
            work.model_id[0] ? work.model_id : nullptr,
            work.manufacturer_name[0] ? work.manufacturer_name : nullptr);
        if (override_ps) work.power_source = override_ps;
    } else {
        work.support_state = static_cast<uint8_t>(SupportState::UNKNOWN);
    }

    // Into the pool before the zones enrol: a zone may send its status the moment it is enrolled, and the frame of a
    // device without a model is not decoded (a new smoke sensor showed its battery only).
    CommitCtx c{&work, false};
    if (!zigbee_pool_with_device(ieee, commit_fn, &c)) return false;
    if (c.nwk_changed) zigbee_pool_mark_dirty();   // nwk index must be rebuilt
    // What the adapter looked up while the model was unknown goes, the meter's polls included. The identity task does the
    // same when it is the first to store the model; here it was this task.
    if (have_identity && !known_identity) zhac_adapter_invalidate_def_cache(ieee);

    // 6. IAS zones: write the CIE address and auto-enroll, as herdsman's interview (C11). Once the device answered
    //    (it is awake); one that does not end enrolled, or has no identity yet, gets the same at its next frame.
    if (enroll_ias(work, ieee, nwk, have_identity)) {
        zigbee_pool_with_device(ieee, [](ZapDevice* d, void*) { d->flags |= ZAP_DEV_FIX_CIE; }, nullptr);
    } else {
        zhc_ias::for_each_zone(work, [&](uint8_t ep) { read_zone_status(nwk, ep); });
    }
    zigbee_pool_snapshot(ieee, &work);             // the merged record: log and persist that

    ESP_LOGI(TAG, "interview %016llx nwk 0x%04x: '%s' / '%s' eps=%u iv=%u sup=%u",
             (unsigned long long)ieee, nwk,
             work.manufacturer_name, work.model_id,
             work.endpoint_count, work.interview_state, work.support_state);

    // Persist outside the visitor -- mark_dirty can write flash on overflow,
    // and the pool mutex must not be held across that. Only once the identity
    // is known (review ZR-02): an address that never answers the Basic read
    // stays in RAM until a reboot instead of filling the store.
    if (have_identity) zap_store_mark_dirty(&work, ZAP_PERSIST_HIGH);

    // Configure: bindings + reporting + config_steps. Without this the device
    // is identified but inert -- nothing has told it to send its reports here.
    // Only meaningful once identity is known, since the definition (and hence
    // its bindings[]/reports[]) is selected by model+manufacturer.
    //
    // Enqueued rather than run inline. A single attempt at the end of the
    // interview is exactly the wrong moment for a battery device: it has often
    // gone back to sleep by then, every bind silently fails, and nothing ever
    // tries again -- the device sits MATCHED with no bindings and no reports.
    // The queue owns the retry schedule (1/5/30/120/600 s) and the
    // ConfigureState/attempts bookkeeping that used to be duplicated here.
    if (have_identity) {
        zigbee_configure_enqueue(ieee);
    }
    return have_identity;
}

// Insert the device if new, or refresh its short address if it rejoined.
// Returns false only if the pool is full.
bool pool_upsert(uint64_t ieee, uint16_t nwk) {
    zigbee_pool_lock();
    ZapDevice* d = pool_find_by_ieee(ieee);
    bool created = false;
    if (!d) {
        d = pool_add();
        if (!d) {
            zigbee_pool_unlock();
            ESP_LOGE(TAG, "pool full -- cannot admit %016llx",
                     (unsigned long long)ieee);
            return false;
        }
        std::memset(d, 0, sizeof(*d));
        d->ieee_addr       = ieee;
        d->protocol        = PROTO_ZIGBEE;
        d->interview_state = static_cast<uint8_t>(InterviewState::NONE);
        d->support_state   = static_cast<uint8_t>(SupportState::UNKNOWN);
        d->configure_state = static_cast<uint8_t>(ConfigureState::PENDING);
        created = true;
    }
    const bool nwk_changed = (d->nwk_addr != nwk);
    d->nwk_addr  = nwk;
    if (const uint32_t t = esp_zigbee_backend_wall_clock_s()) d->last_seen = t;
    zigbee_pool_unlock();
    if (nwk_changed) zigbee_pool_mark_dirty();
    // R8: a new pairing. The announces that follow during its interview are not rejoins (esp_zb_linkstat_rejoin).
    if (created) esp_zb_linkstat_joined(ieee);
    return true;
}

void task_interview(void*) {
    JoinReq req{};
    for (;;) {
        if (xQueueReceive(s_join_q, &req, portMAX_DELAY) != pdTRUE) continue;
        if (req.ieee == 0) continue;
        if (forgotten(req)) {
            ESP_LOGI(TAG, "%016llx was deleted -- queued interview dropped", (unsigned long long)req.ieee);
            continue;
        }
        // A frame's request: void once another one (an adoption, an announce, the button) identified the device, or it
        // went; else at the address the pool has now (it may have waited minutes, and pool_upsert writes this one).
        if (req.on_frame) {
            const IvSeen s = iv_seen(req.ieee);
            if (!IvRequeue::unidentified(s.iv) || s.nwk == 0) continue;
            req.nwk = s.nwk;
            req.attempts_done = IvRequeue::attempts_done(s.iv, kMaxAttempts);
        }
        const bool one_more = req.attempts_done == kMaxAttempts - 1 && req.on_frame;   // its ten attempts were through

        if (!pool_upsert(req.ieee, req.nwk)) continue;
        s_last_attempt = false;
        s_active_ieee = req.ieee;
        s_preempt = false;

        bool ok = false;
        bool yielded = false;
        for (int attempt = req.attempts_done + 1; attempt <= kMaxAttempts && !ok; attempt++) {
            if (forgotten(req)) break;   // deleted while we waited for it to wake
            // The flag first, then the address: an announce writes the pool, then asks for the flag, so its address is
            // read here or it queues a new interview.
            s_last_attempt = attempt == kMaxAttempts;
            if (const IvSeen s = iv_seen(req.ieee); s.nwk != 0) req.nwk = s.nwk;
            ok = do_interview(req.ieee, req.nwk);
            if (ok) break;

            // Re-read the short address: a sleepy device may have rejoined
            // under a new one between attempts, and retrying the old address
            // would fail forever.
            ZapDevice snap{};
            if (zigbee_pool_snapshot(req.ieee, &snap)) {
                if (snap.nwk_addr) req.nwk = snap.nwk_addr;
                if (snap.interview_state ==
                    static_cast<uint8_t>(InterviewState::FAILED)) {
                    // Active_EP failed outright; still worth another window.
                }
            }
            if (attempt < kMaxAttempts) {
                // A peer announced meanwhile: it is awake NOW and this device
                // is not. Go back into the queue with the attempts kept and let
                // the peer be interviewed first -- one sleepy remote must not
                // block every other join for five minutes.
                if (uxQueueMessagesWaiting(s_join_q) > 0) {
                    const JoinReq back{req.ieee, req.nwk, static_cast<uint8_t>(attempt), false, req.seq};
                    if (xQueueSend(s_join_q, &back, 0) == pdTRUE) {
                        ESP_LOGI(TAG, "%016llx yields to a queued peer after %d/%d%s -- "
                                      "back in the queue",
                                 (unsigned long long)req.ieee, attempt, kMaxAttempts,
                                 s_preempt ? " (its announce cut this attempt short)" : "");
                        yielded = true;
                        break;
                    }
                }
                ESP_LOGI(TAG, "%016llx identity incomplete -- retry %d/%d in %us (or on wake)",
                         (unsigned long long)req.ieee, attempt + 1, kMaxAttempts,
                         (unsigned)(kRetryDelayMs / 1000));
                xSemaphoreTake(s_wake_sem, 0);   // drain a stale post
                if (xSemaphoreTake(s_wake_sem, pdMS_TO_TICKS(kRetryDelayMs)) == pdTRUE) {
                    ESP_LOGI(TAG, "%016llx is awake -- retrying now",
                             (unsigned long long)req.ieee);
                }
            }
        }
        if (yielded || (one_more && !ok)) {   // still unidentified: already announced as such after its ten attempts
            s_active_ieee = 0;
            continue;
        }
        if (!ok) {
            ESP_LOGW(TAG, "%016llx interview incomplete after %d attempts -- "
                          "device is in the pool but has no identity",
                     (unsigned long long)req.ieee, kMaxAttempts);
        }

        // Announce either way. An unidentified device must still appear in the
        // UI: that is how an operator learns it needs attention, and it is what
        // /api/device/reinterview acts on.
        Event ev{};
        ev.type = EventType::DEVICE_JOIN;
        const uint64_t ieee = req.ieee;
        std::memcpy(ev.data, &ieee, sizeof(ieee));
        event_bus_publish(ev);

        s_active_ieee = 0;
    }
}

}  // namespace

// ── Public seam ───────────────────────────────────────────────────────────

void zb_interview_init() {
    if (s_join_q) return;
    s_step_sem  = xSemaphoreCreateBinary();
    s_basic_sem = xSemaphoreCreateBinary();
    s_wake_sem  = xSemaphoreCreateBinary();
    s_join_q    = zhac_queue_create(16, sizeof(JoinReq));
    if (!s_step_sem || !s_basic_sem || !s_wake_sem || !s_join_q) {
        ESP_LOGE(TAG, "alloc failed -- joins will not be interviewed");
        return;
    }
    if (zhac_task_create(task_interview, "TaskZbIv", zhac::stack::kZbInterview,
                    nullptr, 4, nullptr) != pdPASS) {
        ESP_LOGE(TAG, "TaskZbIv create failed -- joins will not be interviewed");
        return;
    }
    ESP_LOGI(TAG, "join handling ready (queue=16, %d attempts x %us)",
             kMaxAttempts, (unsigned)(kRetryDelayMs / 1000));
}

// A device the stack knows (it is joined, the address map resolves it) but
// the pool does not: ZHAC forgot it -- NVS wiped, or it joined while the
// firmware was down. Joined devices do not announce again, so without this a
// forgotten mains device is never interviewed and shows as "not in the pool"
// forever. The ZNP path adopts such devices from their first frame; same here.
// The address map also learns from announces anyone can send, so a new IEEE
// passes the admission gate first (ZR-02): a forgotten device that does not
// rejoin is adopted while permit-join is open.
void zb_interview_adopt(uint64_t ieee, uint16_t nwk) {
    if (ieee == 0 || nwk == 0) return;
    ZapDevice snap{};
    if (zigbee_pool_snapshot(ieee, &snap)) return;   // known: nothing to do
    if (!admit_new(ieee, "frame")) return;
    if (!pool_upsert(ieee, nwk)) return;             // pool full: logged there
    ESP_LOGI(TAG, "%016llx at nwk 0x%04x is joined but unknown -- adopting it, interview queued",
             (unsigned long long)ieee, nwk);
    zb_interview_enqueue(ieee, nwk, false);   // back: an adoption has no wake window to catch
}

void zb_interview_enqueue(uint64_t ieee, uint16_t nwk, bool front) {
    if (!s_join_q || ieee == 0) return;
    if (s_active_ieee == ieee && !s_last_attempt.exchange(false)) {
        // Already being interviewed. Every attempt takes the short address
        // from the pool, so a rejoin under a new address is picked up without
        // re-queueing -- unless the last attempt runs. Then this announce
        // queues a new interview and cuts that attempt short; the rest of a
        // burst comes back here.
        ESP_LOGD(TAG, "announce for %016llx ignored -- interview in progress",
                 (unsigned long long)ieee);
        return;
    }
    const JoinReq r{ieee, nwk, 0, false, ++s_join_seq};
    if (s_active_ieee != 0) s_preempt = true;   // someone is awake now: stop waiting on the sleeper (or the old address)
    // front: an announce (and the owner's add-by-address) is a wake window open right now: it goes next, not behind the
    // frame-queued attempts that fill the queue after an import.
    const BaseType_t sent = front ? xQueueSendToFront(s_join_q, &r, 0) : xQueueSend(s_join_q, &r, 0);
    if (sent != pdTRUE) {
        ESP_LOGW(TAG, "join queue full -- dropping announce for %016llx",
                 (unsigned long long)ieee);
    }
}

// ── Lifecycle: announce / leave / forget ──────────────────────────────────

namespace {

// Clear the soft-removed flag and refresh the address, in one locked pass.
struct RejoinCtx {
    uint16_t nwk;
    uint32_t now;
    bool     nwk_changed;
    bool     was_removed;
    ZapDevice snap;
};

void rejoin_fn(ZapDevice* d, void* ctx) {
    auto* c = static_cast<RejoinCtx*>(ctx);
    c->nwk_changed = (d->nwk_addr != c->nwk);
    c->was_removed = zap_dev_is_removed(d);
    if (c->was_removed) rejoined_after_leave(d);   // configure again; an IAS zone re-enrolled (C11)
    d->flags      &= static_cast<uint8_t>(~ZAP_DEV_REMOVED);
    d->nwk_addr    = c->nwk;
    if (c->now) d->last_seen = c->now;
    c->snap        = *d;
}

void leave_fn(ZapDevice* d, void* ctx) {
    zap_dev_mark_removed(d);
    *static_cast<ZapDevice*>(ctx) = *d;
}

}  // namespace

void zb_interview_on_announce(uint64_t ieee, uint16_t nwk) {
    if (ieee == 0) return;

    RejoinCtx c{};
    c.nwk = nwk;
    c.now = esp_zigbee_backend_wall_clock_s();

    if (zigbee_pool_with_device(ieee, rejoin_fn, &c)) {
        // An announce is a frame from the device, which never reaches the
        // decoder: it answers the availability ping and brings an offline
        // device back at once (a light switched back on at the wall), as
        // zigbee2mqtt counts it. The pool lock is released by now.
        zhac_adapter_heard(ieee);
        // R8: rejoins in the last 24 hours, for the weak-link flags. After a Leave the entry is only soft-removed, so a
        // re-pair arrives here: it is a new pairing (its first announces are not rejoins, its old counters are gone).
        if (c.was_removed) esp_zb_linkstat_joined(ieee);
        esp_zb_linkstat_rejoin(ieee);
        // Known device. A full re-interview is only warranted when we never
        // got its identity -- routers announce on every power cycle, and
        // re-running four ZDO round-trips per device across a mains outage
        // would serialise the whole network behind the radio for minutes.
        if (c.nwk_changed) zigbee_pool_mark_dirty();   // nwk index is stale

        if (c.snap.interview_state ==
            static_cast<uint8_t>(InterviewState::IDENTITY_READY)) {
            ESP_LOGI(TAG, "rejoin %016llx nwk 0x%04x%s (identity known -- "
                          "no re-interview)",
                     (unsigned long long)ieee, nwk,
                     c.was_removed ? ", un-removed" : "");
            zap_store_mark_dirty(&c.snap, ZAP_PERSIST_LOW);
            // z2m onEvent "deviceAnnounce": what the definition sends then (a
            // keypad's hub mode, a thermostat's time; C9). On this stack task the
            // sends never block.
            zhac_adapter_announced(ieee, nwk, c.snap.model_id, c.snap.manufacturer_name);
            // A rejoin is a wake window: finish a configure that never landed
            // (sleepy device, binds timed out) -- the ZNP path's rejoin fast-path
            // does the same. The queue skips devices already DONE.
            if (c.snap.configure_state != static_cast<uint8_t>(ConfigureState::DONE) &&
                c.snap.support_state == static_cast<uint8_t>(SupportState::MATCHED)) {
                zigbee_configure_enqueue(ieee);
            }
            Event ev{};
            ev.type = EventType::DEVICE_JOIN;
            std::memcpy(ev.data, &ieee, sizeof(ieee));
            event_bus_publish(ev);
            return;
        }
        // Known but never identified -- a rejoin is exactly the wake window
        // the retry loop was waiting for. Queued below, not by the frame path.
        zap_store_mark_dirty(&c.snap, ZAP_PERSIST_LOW);
        wake_if_active(ieee);
    } else if (!admit_new(ieee, "announce")) {
        return;   // anyone can announce any address (ZR-02)
    }
    zb_interview_enqueue(ieee, nwk, true);   // front: the device is awake now
}

void zb_interview_on_authorised(uint64_t ieee) {
    const int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_admit_mux);
    s_admit.authorised(ieee, now);
    taskEXIT_CRITICAL(&s_admit_mux);
}

void zb_interview_on_permit_join(uint32_t seconds) {
    const int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_admit_mux);
    s_admit.permit_join(seconds, now);
    taskEXIT_CRITICAL(&s_admit_mux);
}

void zb_interview_on_leave(uint64_t ieee) {
    if (ieee == 0) return;
    // Soft-remove. The record stays in pool + NVS so friendly name, interview
    // state and shadow cache survive until the device rejoins (flag cleared in
    // zb_interview_on_announce) or the user hard-deletes it. Same contract as
    // the ZNP path's ZDO_LEAVE_IND handler.
    ZapDevice snap{};
    if (zigbee_pool_with_device(ieee, leave_fn, &snap)) {
        // Persist OUTSIDE the visitor: mark_dirty can write flash synchronously
        // when the dirty table is full, and that must not run under the pool
        // mutex.
        zap_store_mark_dirty(&snap, ZAP_PERSIST_LOW);
        ESP_LOGI(TAG, "device left: %016llx (soft-remove)",
                 (unsigned long long)ieee);
    } else {
        ESP_LOGI(TAG, "leave from unknown device %016llx -- ignored",
                 (unsigned long long)ieee);
    }
    Event ev{};
    ev.type = EventType::DEVICE_LEAVE;
    std::memcpy(ev.data, &ieee, sizeof(ieee));
    event_bus_publish(ev);
}

bool zb_interview_forget(uint64_t ieee) {
    if (ieee == 0) return false;
    taskENTER_CRITICAL(&s_forget_mux);
    s_forgotten.forget(ieee, s_join_seq.load());   // what is queued for it now is void
    taskEXIT_CRITICAL(&s_forget_mux);
    const bool gone = zigbee_pool_remove(ieee);   // also invalidates the def cache
    zhac_adapter_fallback_clear(ieee);            // and the cluster fallback data
    zap_store_delete_device(ieee);
    if (gone) {
        ESP_LOGI(TAG, "device forgotten: %016llx", (unsigned long long)ieee);
        Event ev{};
        ev.type = EventType::DEVICE_LEAVE;
        std::memcpy(ev.data, &ieee, sizeof(ieee));
        event_bus_publish(ev);
    }
    return gone;
}

// Forgets the values the device no longer has: its definition gave the key up, and it has not come since the hub started
// (`ts` is 0 after a restore). A definition changes with the firmware, so such a value (`state` on a Moes BHT-002, now
// `system_mode`) never comes again, and rules would read it for good. What the definition still names stays: a sleepy
// sensor's last state, or a setting only the hub holds, would not come back by itself.
static void forget_outdated_values(const ZapDevice& d) {
    uint16_t n = 0;
    ShadowAttr* a = device_shadow_copy_attrs(d.ieee_addr, &n);
    for (uint16_t i = 0; a && i < n; i++) {
        if (a[i].ts != 0 || zhac_adapter_key_known(d.ieee_addr, d.model_id, d.manufacturer_name, a[i].key)) continue;
        device_shadow_remove_attr(d.ieee_addr, a[i].key);
    }
    free(a);
}

bool zb_interview_trigger(uint64_t ieee) {
    ZapDevice snap{};
    if (!zigbee_pool_snapshot(ieee, &snap) || snap.protocol != PROTO_ZIGBEE) {   // the hub's own have no radio
        ESP_LOGW(TAG, "reinterview: %016llx is no Zigbee device in the pool",
                 (unsigned long long)ieee);
        return false;
    }
    if (!s_join_q) return false;
    const JoinReq r{ieee, snap.nwk_addr, 0, false, ++s_join_seq};
    // front: the owner woke the device for this (Re-interview); it goes next, not behind frame-queued attempts. And,
    // as for an announce, the attempt running on another device stops within a step slice, while this one is awake
    // (set before the send: the task clears it at each dequeue, so a later set would cut this request's own attempt).
    if (s_active_ieee != 0 && s_active_ieee != ieee) s_preempt = true;
    if (xQueueSendToFront(s_join_q, &r, 0) != pdTRUE) return false;
    // Only now: a refused press changes nothing. Configured again once the interview is through (its round trips take far
    // longer than these lines), by the definition it has now, which also asks for its values (a Tuya device sends them
    // all then); the worker skips a device that is DONE.
    zigbee_pool_with_device(ieee, [](ZapDevice* d, void*) { configure_again(d); }, nullptr);
    forget_outdated_values(snap);
    return true;
}

void zb_interview_note_traffic(uint64_t ieee) {
    if (wake_if_active(ieee) || ieee == 0 || !s_join_q) return;
    // Never interviewed (an imported record without endpoints or identity, R2), or it slept through its interview: joined
    // devices do not announce again, so this frame is the sign it is there and awake. Unlike an announce it does not cut
    // the running interview short (s_preempt): after an import many such devices talk at once, and each would cap every
    // wait at one slice.
    const IvSeen s = iv_seen(ieee);
    // One that slept through its interview waits for an idle task: a queued peer makes the running interview yield, and
    // that may be a new pairing. No stamp taken: a later frame tries again.
    if (s.iv == IvRequeue::kIdentityPending && (s_active_ieee != 0 || uxQueueMessagesWaiting(s_join_q) > 0)) return;
    const int64_t now = esp_timer_get_time();
    // Back of the queue, and only while it keeps its headroom (IvRequeue::kHeadroom) for announces and Re-interview.
    const int free_slots = static_cast<int>(uxQueueSpacesAvailable(s_join_q));
    if (s.nwk == 0 || !s_requeue.due(ieee, s.iv, now, free_slots)) return;
    const JoinReq r{ieee, s.nwk, 0, true, ++s_join_seq};
    if (xQueueSend(s_join_q, &r, 0) != pdTRUE) {
        if (!s_requeue_full_said)
            ESP_LOGW(TAG, "join queue full -- %016llx (not identified yet) is queued at a later frame", (unsigned long long)ieee);
        s_requeue_full_said = true;
        return;
    }
    s_requeue_full_said = false;
    s_requeue.queued(ieee, now);
    ESP_LOGI(TAG, "%016llx at nwk 0x%04x is not identified yet -- interview queued at its frame", (unsigned long long)ieee, s.nwk);
}

bool zb_interview_feed_zcl(uint16_t nwk, uint16_t cluster_id, uint8_t src_ep,
                           const uint8_t* zcl, uint8_t zcl_len) {
    // Basic: a Read Attributes Response or a Report (both carry the identity); ssIasZone: this read's answer only.
    const zhc_zcl::Sniff want{s_basic_nwk, s_sniff_cluster, s_sniff_ep, s_sniff_tsn};
    if (!zhc_zcl::sniff_accepts(want, nwk, cluster_id, src_ep, zcl, zcl_len)) return false;

    s_basic_len = (zcl_len > sizeof(s_basic_buf))
                      ? static_cast<uint8_t>(sizeof(s_basic_buf))
                      : zcl_len;
    std::memcpy(s_basic_buf, zcl, s_basic_len);
    xSemaphoreGive(s_basic_sem);
    return true;
}
