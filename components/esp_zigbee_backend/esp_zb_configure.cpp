// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_configure -- the configure half of P2. Bindings, reporting and
// declarative config steps for the esp-zigbee backend.
//
// WHY THIS EXISTS
// ---------------
// The interview tells us WHAT a device is. Configure is what makes it
// actually talk: without a binding the device has no reason to send its
// reports to us, and without Configure Reporting a mains-powered device
// reports on its own (usually never) cadence. A thermostat or metering plug
// that is interviewed but not configured looks paired and does nothing.
//
// zhc_adapter owns the policy: `zhac_adapter_configure()` resolves the
// PreparedDefinition and walks its `bindings[]`, `reports[]` and
// `config_steps[]`, firing one registered transport per entry. This file is
// only those transports. That is the same split the ZNP path uses
// (zhc_configure_bridge.cpp), so every one of the 6,235 definitions gets
// identical treatment on both radios -- which is the entire point of §6.6's
// parity requirement.
//
// The difference from the ZNP bridge is that it delegates to zcl_commands.cpp,
// which builds ZNP AF_DATA_REQUEST frames. Here the ZCL frames are built
// directly and handed to esp_zb_af_send(), because APS is the only transport
// this backend has.
//
// BLOCKING IS INTENTIONAL
// -----------------------
// run_configure expects a synchronous bool per entry, and the ZDO bind API is
// asynchronous. Configure only ever runs from the interview task (it is
// invoked at the end of an interview), so blocking that one task on a
// semaphore is safe and keeps the step walker's contract intact. One static
// wait slot is sufficient for the same reason the interview has one.
#include "sdkconfig.h"

#if CONFIG_ZHAC_ESP_ZIGBEE

#include "esp_zb_interview.h"   // esp_zb_af_send
#include "esp_zb_lock.h"
#include "esp_zb_zcl_frame.h"

#include "esp_log.h"
#include "ezbee/zdo/zdo_bind_mgmt.h"
#include "ezbee/zdo/zdo_type.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "zap_common.h"
#include "esp_zb_req_gen.h"
#include "zcl_seq.h"
#include "zhc_adapter.h"
#include "zigbee_mgr.h"      // zigbee_mgr_coordinator_ieee
#include "zigbee_pool.h"

#include <cstdio>
#include <cstring>

static const char* TAG = "esp_zb_cfg";

namespace {

// Largest ZCL body we build here. Config-step payloads are small (Tuya magic
// packets, IAS CIE writes); 128 covers every def in the library with room.
constexpr size_t kZclMax = 128;

// z2m waits 10 s for a ZDO answer; a sleepy TRV polls every few seconds when
// awake, and 5 s lost binds that 10 s lands.
constexpr uint32_t kBindTimeoutMs = 10000;

SemaphoreHandle_t s_bind_sem = nullptr;
// One bind/unbind at a time from start to answer: the configure worker, the
// web UI and the cloud all bind, and they share the one result slot below
// (review F06). Held across the wait, never together with the stack lock.
SemaphoreHandle_t s_bind_op  = nullptr;
ReqGen            s_bind_gen;          // a reply after its timeout is not the next bind's
bool              s_bind_ok  = false;
uint8_t           s_bind_status = 0xFF;   // ZDP status of the last response, 0xFF = none

// The answer to one Configure Reporting at a time (research 2026-11-18 A5).
// Armed under the stack lock and fed on the stack task with it held, like the
// groups query, so no answer lands between draining and arming.
SemaphoreHandle_t s_rep_sem     = nullptr;
SemaphoreHandle_t s_rep_op      = nullptr;   // one request from send to answer
uint16_t          s_rep_nwk     = 0;         // 0 = nobody waiting
uint16_t          s_rep_cluster = 0;
uint16_t          s_rep_attr    = 0;
uint8_t           s_rep_tsn     = 0;
int               s_rep_status  = -1;

// Resolve a device's current short address. Snapshot rather than holding a
// pool pointer -- pool_remove()'s swap-with-last can retarget the slot.
bool nwk_of(uint64_t ieee, uint16_t* out) {
    ZapDevice snap{};
    if (!zigbee_pool_snapshot(ieee, &snap)) return false;
    *out = snap.nwk_addr;
    return snap.nwk_addr != 0;
}

void on_bind_result(const ezb_zdp_bind_req_result_t* r, void* ctx) {
    if (!s_bind_gen.current(ctx)) return;   // its waiter gave up
    s_bind_status = (r && r->error == 0 && r->rsp) ? static_cast<uint8_t>(r->rsp->status) : 0xFF;
    s_bind_ok = s_bind_status == static_cast<uint8_t>(EZB_ZDP_STATUS_SUCCESS);
    xSemaphoreGive(s_bind_sem);
}

bool do_bind_owned(uint16_t nwk, uint64_t src_ieee, uint8_t src_ep, uint16_t cluster,
                   uint64_t dst_ieee, uint8_t dst_ep, bool unbind);

// Shared by bind and unbind -- the request structs are the same type.
// `acked` (optional): the device answered SUCCESS, read under the bind lock (a rejection also returns true).
bool do_bind(uint16_t nwk, uint64_t src_ieee, uint8_t src_ep, uint16_t cluster,
             uint64_t dst_ieee, uint8_t dst_ep, bool unbind, bool* acked = nullptr) {
    if (acked) *acked = false;
    if (!s_bind_sem || !s_bind_op) return false;
    if (xSemaphoreTake(s_bind_op, pdMS_TO_TICKS(2 * kBindTimeoutMs)) != pdTRUE) {
        ESP_LOGW(TAG, "%s 0x%04x: another bind did not finish", unbind ? "unbind" : "bind", nwk);
        return false;
    }
    const bool ok = do_bind_owned(nwk, src_ieee, src_ep, cluster, dst_ieee, dst_ep, unbind);
    if (acked) *acked = ok && s_bind_ok;   // not sent (no lock) leaves s_bind_ok from the previous bind
    xSemaphoreGive(s_bind_op);
    return ok;
}

bool do_bind_owned(uint16_t nwk, uint64_t src_ieee, uint8_t src_ep, uint16_t cluster,
                   uint64_t dst_ieee, uint8_t dst_ep, bool unbind) {
    ezb_zdo_bind_req_t req{};
    req.dst_nwk_addr           = nwk;
    req.field.src_addr.u64     = src_ieee;
    req.field.src_ep           = src_ep;
    req.field.cluster_id       = cluster;
    req.field.dst_addr_mode    = 0x03;   // 64-bit address + endpoint present
    req.field.dst_addr.extended_addr.u64 = dst_ieee;
    req.field.dst_ep           = dst_ep;
    req.cb                     = on_bind_result;

    int e = -1;
    {
        // Lock only around the request: the bind result arrives via a
        // callback on the stack task, which needs the lock to run. Claim the
        // slot under it (esp_zb_req_gen.h).
        zb_lock::Guard g;
        if (g) {
            xSemaphoreTake(s_bind_sem, 0);       // drain a stale post
            s_bind_ok = false;
            s_bind_status = 0xFF;
            req.user_ctx = s_bind_gen.begin();
            e = static_cast<int>(unbind ? ezb_zdo_unbind_req(&req)
                                        : ezb_zdo_bind_req(&req));
        }
    }
    const bool got = e == 0 && xSemaphoreTake(s_bind_sem, pdMS_TO_TICKS(kBindTimeoutMs)) == pdTRUE;
    s_bind_gen.expire();                     // a later reply is nobody's
    if (e != 0) {
        ESP_LOGW(TAG, "%s req failed to send (%d)", unbind ? "unbind" : "bind",
                 (int)e);
        return false;
    }
    if (!got) {
        ESP_LOGW(TAG, "%s 0x%04x ep %u cluster 0x%04x timed out",
                 unbind ? "unbind" : "bind", nwk, src_ep, cluster);
        return false;   // asleep or out of reach: worth another try when it wakes
    }
    if (!s_bind_ok && s_bind_status != 0xFF) {
        // The device answered and said no (binding table full, cluster not
        // there). Retrying cannot change that, and the ZNP path never even
        // waits for this answer -- so a rejected bind must not abort the
        // configure that follows (Tuya magic packet, operation-mode write):
        // that is what made a TS004F knob stay silent on this backend while
        // it worked on the P4. Warn and carry on.
        ESP_LOGW(TAG, "%s 0x%04x ep %u cluster 0x%04x rejected by the device "
                      "(ZDP status 0x%02x) -- continuing",
                 unbind ? "unbind" : "bind", nwk, src_ep, cluster, s_bind_status);
        return true;
    }
    return s_bind_ok;
}

// The ZR-01 repair's unbind of a stale bind: sent and not waited for. Most
// devices answer NO_ENTRY, and waiting (up to kBindTimeoutMs) before every
// bind ate a sleepy device's short awake window and held the one configure
// worker. Its answer goes to a callback that ignores it.
void unbind_no_wait(uint16_t nwk, uint64_t src_ieee, uint8_t src_ep, uint16_t cluster,
                    uint64_t dst_ieee, uint8_t dst_ep) {
    ezb_zdo_bind_req_t req{};
    req.dst_nwk_addr           = nwk;
    req.field.src_addr.u64     = src_ieee;
    req.field.src_ep           = src_ep;
    req.field.cluster_id       = cluster;
    req.field.dst_addr_mode    = 0x03;   // 64-bit address + endpoint present
    req.field.dst_addr.extended_addr.u64 = dst_ieee;
    req.field.dst_ep           = dst_ep;
    req.cb                     = [](const ezb_zdp_bind_req_result_t*, void*) {};
    zb_lock::Guard g;
    if (g) (void)ezb_zdo_unbind_req(&req);
}

// Set by the one-time ZR-01 repair (esp_zigbee_backend.cpp): this device's
// binds were made to the radio's factory address.
bool fix_binds(uint64_t ieee) {
    uint8_t flags = 0;
    zigbee_pool_with_device(ieee, [](ZapDevice* d, void* c) {
        *static_cast<uint8_t*>(c) = d->flags;
    }, &flags);
    return flags & ZAP_DEV_FIX_BINDS;
}

// ── Transports registered with zhc_adapter ────────────────────────────────

// Bind the device's (ep, cluster) to the hub's endpoint `dst` (a definition's bind_dst_endpoint: EER53000 11; the
// default endpoint 1 otherwise).
bool bind_to_hub(uint64_t ieee, uint8_t ep, uint16_t cluster, uint8_t dst) {
    uint16_t nwk = 0;
    if (!nwk_of(ieee, &nwk)) {
        ESP_LOGW(TAG, "bind: unknown ieee %016llx", (unsigned long long)ieee);
        return false;
    }
    const uint64_t coord = zigbee_mgr_coordinator_ieee();
    if (coord == 0) {
        ESP_LOGW(TAG, "bind: coordinator ieee not known yet");
        return false;
    }
    // A bind made before review 2026-10-24 ZR-01 points at the radio's factory
    // address, which no node has. Drop it first (that frees a slot on devices
    // with small tables); its answer does not matter.
    if (const uint64_t stale = esp_zb_stale_bind_target(); stale && stale != coord && fix_binds(ieee)) {
        unbind_no_wait(nwk, ieee, ep, cluster, stale, 1);
    }
    // Destination: the coordinator's endpoint 1 -- the endpoint reports land on -- unless the definition names
    // another one this firmware registers (11, W6-H4; 110).
    // The stack refused endpoint 11 / 110 at boot (esp_zigbee_backend.cpp): bind where the hub listens (W6-H4 fix 2).
    if ((dst == 11 && !esp_zb_endpoint11_registered()) || (dst == 110 && !esp_zb_endpoint110_registered())) {
        ESP_LOGW(TAG, "bind %016llx ep %u cluster 0x%04x: hub endpoint %u is not registered -- bound to endpoint 1",
                 (unsigned long long)ieee, ep, cluster, dst);
        dst = 1;
    }
    bool acked = false;
    const bool ok = do_bind(nwk, ieee, ep, cluster, coord, dst, /*unbind=*/false, &acked);
    ESP_LOGI(TAG, "bind %016llx ep %u cluster 0x%04x -> coordinator ep %u: %s",
             (unsigned long long)ieee, ep, cluster, dst, ok ? "ok" : "FAILED");
    // A device configured before (EER53000 before W6-H4) is bound to endpoint 1 too: drop that bind, or every report
    // comes twice (W6-H4 fix 2). Only once the new bind is in, so the device is never left without one (fix 3); a
    // rejected bind keeps the old one. The unbind's answer does not matter.
    if (dst != 1 && acked) unbind_no_wait(nwk, ieee, ep, cluster, coord, 1);
    return ok;
}

bool cfg_bind(uint64_t ieee, uint8_t ep, uint16_t cluster) { return bind_to_hub(ieee, ep, cluster, 1); }

bool cfg_bind_to(uint64_t ieee, uint8_t ep, uint16_t cluster, uint8_t dst) {
    return bind_to_hub(ieee, ep, cluster, dst ? dst : 1);
}

bool cfg_report(uint64_t ieee, uint8_t ep, uint16_t cluster, uint16_t attr_id,
                uint8_t attr_type, uint16_t min_interval, uint16_t max_interval,
                uint32_t reportable_change, uint16_t manu) {
    uint16_t nwk = 0;
    if (!nwk_of(ieee, &nwk)) return false;

    const uint8_t tsn = zcl_seq_next();
    uint8_t f[kZclMax];
    const size_t p = zhc_zcl::configure_report(
        f, sizeof(f), tsn, attr_id, attr_type,
        min_interval, max_interval, reportable_change, manu);
    if (p == 0) {
        ESP_LOGW(TAG, "report: unsupported attr type 0x%02x on cluster 0x%04x "
                      "attr 0x%04x", attr_type, cluster, attr_id);
        return false;
    }

    // A converter answering an inbound frame sends on the stack task, where
    // the answer could only be fed after this returns: send and do not wait.
    if (xTaskGetCurrentTaskHandle() == zb_lock::stack_task()) return esp_zb_af_send(nwk, ep, cluster, f, p);

    // Like z2m, wait for the device's answer (research 2026-11-18 A5): a
    // refusal or no answer fails this report. run_configure then stops the
    // configure (the retry queue runs it again) unless the definition marks
    // the report optional, as z2m's converters catch it.
    if (xSemaphoreTake(s_rep_op, pdMS_TO_TICKS(2 * kBindTimeoutMs)) != pdTRUE) {
        ESP_LOGW(TAG, "report 0x%04x: another report setup did not finish", nwk);
        return false;
    }
    bool armed = false;
    {
        zb_lock::Guard g;
        if (g) {
            xSemaphoreTake(s_rep_sem, 0);   // drain a stale post
            s_rep_status = -1;
            s_rep_tsn = tsn;
            s_rep_cluster = cluster;
            s_rep_attr = attr_id;
            s_rep_nwk = nwk;
            armed = true;
        }
    }
    // Sent outside the lock: esp_zb_af_send may sleep while the stack's
    // buffers drain, and the stack task needs the lock to drain them.
    const bool sent = armed && esp_zb_af_send(nwk, ep, cluster, f, p);
    const bool got = sent && xSemaphoreTake(s_rep_sem, pdMS_TO_TICKS(kBindTimeoutMs)) == pdTRUE;
    { zb_lock::Guard g; s_rep_nwk = 0; }   // a late answer is nobody's
    const int status = s_rep_status;
    xSemaphoreGive(s_rep_op);

    const bool ok = got && status == 0;
    char res[24] = "ok";
    if (!sent)       std::snprintf(res, sizeof(res), "FAILED to send");
    else if (!got)   std::snprintf(res, sizeof(res), "no answer");
    else if (!ok)    std::snprintf(res, sizeof(res), "refused (0x%02x)", status);
    if (ok) {
        ESP_LOGI(TAG, "report %016llx ep %u cluster 0x%04x attr 0x%04x min=%us max=%us chg=%lu: ok",
                 (unsigned long long)ieee, ep, cluster, attr_id, min_interval, max_interval,
                 (unsigned long)reportable_change);
    } else {
        ESP_LOGW(TAG, "report %016llx ep %u cluster 0x%04x attr 0x%04x min=%us max=%us chg=%lu: %s",
                 (unsigned long long)ieee, ep, cluster, attr_id, min_interval, max_interval,
                 (unsigned long)reportable_change, res);
    }
    return ok;
}

// Also the reply path (C9): a definition answering the device from its decoder
// calls this on the stack task, where esp_zb_af_send never blocks (it skips its
// buffer wait and the lock guard is a no-op there); from the configure worker
// it may wait for buffers as before.
bool cfg_cmd(uint64_t /*ieee*/, uint16_t nwk, uint8_t ep, uint16_t cluster,
             uint8_t cmd_id, const uint8_t* payload, uint8_t payload_len,
             uint8_t flags, uint16_t manu, uint8_t tsn) {
    uint8_t f[kZclMax];
    const uint8_t seq = (flags & 0x10) ? tsn : zcl_seq_next();   // kStepFlagReplyTsn: the answered frame's
    const size_t p = zhc_zcl::cluster_command(f, sizeof(f), seq,
                                              cmd_id, payload, payload_len, flags, manu);
    if (p == 0) return false;
    // From the hub's endpoint 11 (EER53000's read responses, W6-H4 fix 1 / fix 2 / fix 3).
    return esp_zb_af_send_from(nwk, ep, cluster, f, p, (flags & ZHAC_CMD_FLAG_SRC_EP11) ? 11 : 1);
}

bool cfg_read(uint64_t /*ieee*/, uint16_t nwk, uint8_t ep, uint16_t cluster,
              const uint8_t* attr_ids_le, uint8_t attr_count, uint16_t manu) {
    uint8_t f[kZclMax];
    const size_t p = zhc_zcl::read_attributes(f, sizeof(f), zcl_seq_next(),
                                              attr_ids_le, attr_count, manu);
    if (p == 0) return false;
    return esp_zb_af_send(nwk, ep, cluster, f, p);
}

bool cfg_write(uint64_t /*ieee*/, uint16_t nwk, uint8_t ep, uint16_t cluster,
               uint16_t attr_id, uint8_t attr_type, const uint8_t* val,
               uint8_t len, uint16_t manu) {
    // manu != 0 builds a manufacturer-specific frame. Required for lumi 0xFCC0
    // writes, which Aqara hardware silently rejects when sent profile-wide.
    uint8_t f[kZclMax];
    const size_t p = zhc_zcl::write_attribute(f, sizeof(f), zcl_seq_next(),
                                              attr_id, attr_type, val, len, manu);
    if (p == 0) return false;
    return esp_zb_af_send(nwk, ep, cluster, f, p);
}

void cfg_sleep(uint16_t wait_ms) {
    vTaskDelay(pdMS_TO_TICKS(wait_ms));
}

}  // namespace

// Fed every inbound ZCL frame by the APS hook, on the stack task with the
// lock held. Consumes only the answer cfg_report() is waiting for.
bool esp_zb_cfg_feed_zcl(uint16_t nwk, uint16_t cluster_id, uint8_t /*src_ep*/,
                         const uint8_t* zcl, uint8_t zcl_len) {
    if (s_rep_nwk == 0 || nwk != s_rep_nwk || cluster_id != s_rep_cluster) return false;
    const int status = zhc_zcl::configure_report_status(zcl, zcl_len, s_rep_tsn, s_rep_attr);
    if (status < 0) return false;
    s_rep_status = status;
    s_rep_nwk = 0;                       // answered: nothing may overwrite it now
    xSemaphoreGive(s_rep_sem);
    return true;
}

void esp_zb_configure_register() {
    if (!s_bind_sem) s_bind_sem = xSemaphoreCreateBinary();
    if (!s_bind_op)  s_bind_op  = xSemaphoreCreateMutex();
    if (!s_rep_sem)  s_rep_sem  = xSemaphoreCreateBinary();
    if (!s_rep_op)   s_rep_op   = xSemaphoreCreateMutex();
    if (!s_bind_sem || !s_bind_op || !s_rep_sem || !s_rep_op) {
        ESP_LOGE(TAG, "sem alloc failed -- bindings will not be created");
        return;
    }
    zhac_adapter_register_configure(&cfg_bind, &cfg_report);
    zhac_adapter_register_configure_bind_to(&cfg_bind_to);
    zhac_adapter_register_configure_ex(&cfg_cmd, &cfg_read, &cfg_sleep);
    zhac_adapter_register_configure_write(&cfg_write);
    ESP_LOGI(TAG, "configure transports registered (bind/report/cmd/read/write)");
}

// ZDO bind/unbind for the SPA's Bind tab. Same transport as cfg_bind, but the
// destination is caller-chosen rather than always the coordinator.
bool esp_zb_zdo_bind(uint16_t src_nwk, uint64_t src_ieee, uint8_t src_ep,
                     uint16_t cluster, uint64_t dst_ieee, uint8_t dst_ep,
                     bool unbind) {
    return do_bind(src_nwk, src_ieee, src_ep, cluster, dst_ieee, dst_ep, unbind);
}

#endif  // CONFIG_ZHAC_ESP_ZIGBEE
