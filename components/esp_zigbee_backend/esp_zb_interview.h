// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_interview -- Phase 2 join handling for the esp-zigbee backend.
//
// Internal seam between esp_zigbee_backend.cpp (stack lifecycle, APS ingress)
// and the interview engine. Not a public component header: nothing outside
// this component should call these.
#pragma once

#include <cstddef>
#include <cstdint>

// Create the join queue and the interview task. Call once, after the pool and
// zap_store are up and the coordinator has a PAN.
void zb_interview_init();

// Queue a device for an interview. Safe to call from the stack's signal
// context -- it only posts to a queue. Duplicate announces for a device
// already queued or in progress are dropped by the task, not here.
// `front`: to the head of the join queue (an announce, the owner's add by
// address: the device is awake now), else to the tail (an adoption).
void zb_interview_enqueue(uint64_t ieee, uint16_t nwk, bool front);

// Re-interview (the device page's button): the interview runs again, at the head
// of the join queue, and the device is configured again after it. The values it
// no longer has (its definition changed) are forgotten. Returns false, with nothing
// changed, if the device is unknown, one of the hub's own, or the queue is full.
bool zb_interview_trigger(uint64_t ieee);

// Handle a device announcement. Decides between the rejoin fast path (device
// already fully interviewed -- just refresh its address) and a full interview.
// Routers announce on every power cycle, so this is the difference between a
// mains outage costing one pool update per device and costing a full 4-stage
// ZDO interview per device, serialised on one radio. An IEEE the pool does not
// have must pass the admission gate (esp_zb_admit.h, review ZR-02).
void zb_interview_on_announce(uint64_t ieee, uint16_t nwk);

// Feed the admission gate: the trust centre let this device in
// (DEVICE_AUTHORIZED, or a DEVICE_UPDATE it accepted), and permit-join opened
// for `seconds` or closed (0). Safe from any task.
void zb_interview_on_authorised(uint64_t ieee);
void zb_interview_on_permit_join(uint32_t seconds);

// Soft-remove: the device told us it is leaving (or was told to). Keeps the
// record so friendly name, interview state and shadow survive a rejoin.
void zb_interview_on_leave(uint64_t ieee);

// Hard-remove: user-initiated delete. Drops the pool entry and the adapter's
// cached definition. Does NOT send the ZDO leave -- the caller does that.
bool zb_interview_forget(uint64_t ieee);

// Feed every inbound ZCL frame to the interview engine so it can catch the
// Basic-cluster Read Attributes Response it is waiting for.
//
// Returns true only when the frame was consumed as an interview response. The
// caller still forwards everything to the adapter regardless -- a device may
// report Basic attributes unprompted, and ZHAC observes rather than swallows.
bool zb_interview_feed_zcl(uint16_t nwk, uint16_t cluster_id, uint8_t src_ep,
                           const uint8_t* zcl, uint8_t zcl_len);

// A frame from a device the stack knows but the pool does not (NVS wiped, or
// it joined while ZHAC was down): create the pool entry and queue an
// interview, when the admission gate lets it in. Joined devices never
// announce again, so this is the only way back. No-op for a device already
// in the pool.
void zb_interview_adopt(uint64_t ieee, uint16_t nwk);

// Any frame from a device, on the Zigbee stack task. The device under
// interview is awake right now (a sleepy end-device), so its retry loop fires
// the next attempt at once instead of finishing its 30 s sleep. A pool device
// never interviewed (interview NONE: an imported record without endpoints or
// identity, R2) gets its interview queued at the tail, at most once per 10
// minutes and only while the join queue keeps 4 slots free for announces and
// Re-interview (esp_zb_iv_requeue.h). Every other device costs one pool lookup
// in place.
void zb_interview_note_traffic(uint64_t ieee);

// Register the configure transports (bind / report / cmd / read / write) with
// zhc_adapter. Call once at init, before any interview can complete.
void esp_zb_configure_register();

// ZDO bind/unbind with a caller-chosen destination, for the SPA's Bind tab.
// cfg_bind() above always targets the coordinator; this does not.
bool esp_zb_zdo_bind(uint16_t src_nwk, uint64_t src_ieee, uint8_t src_ep,
                     uint16_t cluster, uint64_t dst_ieee, uint8_t dst_ep,
                     bool unbind);

// Fed every inbound ZCL frame; consumes only the Configure Reporting answer
// (0x07, or a Default Response to 0x06) that cfg_report() is waiting for.
bool esp_zb_cfg_feed_zcl(uint16_t nwk, uint16_t cluster_id, uint8_t src_ep,
                         const uint8_t* zcl, uint8_t zcl_len);

// Fed every inbound ZCL frame; consumes only a Get Group Membership Response
// that a zigbee_zcl_get_group_membership() call is actively waiting for.
bool zb_groups_feed_zcl(uint16_t nwk, uint16_t cluster_id, uint8_t src_ep,
                        const uint8_t* zcl, uint8_t zcl_len);

// Defined in esp_zigbee_backend.cpp -- raw ZCL out over APS. Declared here so
// the interview engine can send its Basic-cluster reads without duplicating
// the apsde request plumbing.
bool esp_zb_af_send(uint16_t nwk_addr, uint8_t dst_ep, uint16_t cluster_id,
                    const uint8_t* zcl_data, size_t zcl_len);
// The same from the hub's endpoint `src_ep` (0 = 1): a reply a converter sends from endpoint 11 (Schneider EER53000's
// read responses, kStepFlagSrcEndpoint11; W6-H4 fix 1).
// The stack took the hub's endpoint 11 at boot (register_coordinator_endpoint; W6-H4 fix 2).
bool esp_zb_endpoint11_registered();
// The same for endpoint 110 (Terncy's led_feedback_mode writes go from it, z2m srcEndpoint 110).
bool esp_zb_endpoint110_registered();
bool esp_zb_af_send_from(uint16_t nwk_addr, uint8_t dst_ep, uint16_t cluster_id,
                         const uint8_t* zcl_data, size_t zcl_len, uint8_t src_ep);

// Defined in esp_zigbee_backend.cpp: the radio's factory address when the
// network runs under a different (pinned) one, else 0. Binds made to it before
// review 2026-10-24 ZR-01 point at no node; configure removes them once.
uint64_t esp_zb_stale_bind_target();
