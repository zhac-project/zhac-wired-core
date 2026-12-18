// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zigbee_backend -- esp-zigbee-lib (v2.x) as ZHAC's radio layer.
//
// THE LOAD-BEARING IDEA
// ---------------------
// ZHAC's product is "dumb stack on the radio, device intelligence on the host":
// 6,235 device definitions decode raw ZCL in embedded-zhc. That only works if
// something hands us the raw APS payload. esp-zigbee-lib does, via
// ezb_apsde_data_indication_handler_register() -- the callback receives the
// ASDU bytes plus src address, endpoints, cluster, profile and LQI, and its
// return value decides whether the stack also processes the frame.
//
// That callback maps onto zhac_adapter_try_decode() parameter-for-parameter,
// which is why this backend is thin. Returning false lets the stack continue
// handling the frame normally (ZDO, ZCL foundation) even when we decoded it --
// deliberately conservative: ZHAC observes, it does not swallow.
//
// BOTH SKUs, ONE FILE
// -------------------
// The only difference is where the PHY is, and that is a config field:
//   esp32s31 -> ESP_ZIGBEE_RADIO_MODE_NATIVE    (own 802.15.4)
//   esp32p4  -> ESP_ZIGBEE_RADIO_MODE_UART_RCP  (C6 running stock ot_rcp)
// Everything above is identical, which was the entire argument for keeping
// both SKUs in one repo.
#include "esp_zigbee_backend.h"
#include "esp_zb_boot_guard.h"
#include "esp_zb_configure_kick.h"
#include "esp_zb_ias_enroll.h"
#include "esp_zb_bcast_budget.h"
#include "esp_zb_send_retry.h"
#include "esp_zb_tx_track.h"
#include "nvs_raw.h"
#include "esp_zb_interview.h"
#include "zb_import_stage.h"
#include "zb_install_code.h"
#include <ctime>
#include "sdkconfig.h"

#if CONFIG_ZHAC_ESP_ZIGBEE

// The native radio answers a sleepy child's data request with "frame pending" only for children in its pending
// table, which esp-zigbee-lib fills while a frame is queued for the child. A table smaller than the child limit
// overflows when enough children have a frame queued at once; the stack then answers every request "pending" and
// each sleepy child stays awake until its poll times out. sdkconfig.defaults.esp32s31 sets it to the child limit.
// (The P4 board's table is in the C6's ot_rcp image, not here.)
#if CONFIG_ZB_RADIO_NATIVE && defined(CONFIG_IEEE802154_PENDING_TABLE_SIZE)
#if CONFIG_IEEE802154_PENDING_TABLE_SIZE < CONFIG_ZHAC_ZB_MAX_CHILDREN
#error "IEEE802154_PENDING_TABLE_SIZE is below ZHAC_ZB_MAX_CHILDREN: raise it in sdkconfig.defaults.esp32s31, delete any old local sdkconfig"
#endif
#endif

#include "device_backend.h"
#include "device_shadow.h"   // device_shadow_remove (network reset)
#include "esp_attr.h"     // __NOINIT_ATTR
#include "esp_log.h"
#include "esp_system.h"   // esp_restart
#include "esp_timer.h"
#include "event_bus.h"
#include "esp_zb_lock.h"
#include "esp_zb_linkstat.h"
#include "esp_zb_lqi.h"
#include "esp_zb_zcl_frame.h"
#include "esp_zigbee.h"
#include "ezbee/aps.h"
#include "ezbee/app_signals.h"
#include "ezbee/bdb.h"
#include "ezbee/nwk.h"
#include "ezbee/secur.h"
#include "ezbee/error.h"
#include "ezbee/af.h"
#include "zigbee_mgr.h"
#include "ezbee/zcl/cluster/basic_desc.h"
#include "ezbee/zcl/cluster/groups.h"
#include "ezbee/zcl/cluster/groups_desc.h"
#include "ezbee/zcl/cluster/ota_upgrade_desc.h"
#include "ezbee/platform/radio.h"
#include "driver/gpio.h"   // the RCP reset line
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "zhac_task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "task_stacks.h"
#include "zap_common.h"
#include "zap_store.h"
#include "zhc_adapter.h"
#include "zigbee_interview_utils.h"   // zigbee_parse_app_version
#include "zigbee_diagnostics.h"
#include "zigbee_configure_queue.h"
#include "zigbee_identity.h"
#include "zigbee_pool.h"
#include "zcl_seq.h"

// Defined in zhac-components' zhc_shadow_bridge.cpp; declared in no header.
extern "C" void zhc_shadow_bridge_register(void);

#include <atomic>
#include <cstring>
#include <memory>
#include <new>

static const char* TAG = "esp_zb";

static bool s_running = false;
// Set from on_app_signal: true once a PAN exists (formed now, or resumed from
// the dataset). Opening the network before this fails inside the stack.
static bool s_formed  = false;

// Defined below, used by zb_init() above its definition.
static bool zb_network_ready();

// A mainloop exit below this uptime is treated as a startup failure and does
// NOT trigger a reboot -- see task_zigbee().
static constexpr int kMainloopRebootMinUptimeS = 60;

// ── Raw APS ingress: the make-or-break path (gate G2) ────────────────────
//
// Every inbound application frame lands here with its ASDU intact. We look the
// device up in the pool for the identity strings the definition matcher needs
// (modelId + manufacturerName), tell the adapter the (ieee, nwk) tuple so
// converters that reply have a destination, then decode.
// zigbee_identity_on_af_incoming() takes a ZNP AF_INCOMING_MSG payload, not a
// raw ASDU -- it reads cluster at [2], src nwk at [4], data_len at [16], body
// from [17]. Everything BEHIND that entry point (the worker task, pool update,
// re-match, persist) is transport-neutral and well tested, so rather than
// duplicate that logic we hand it a synthetic header.
//
// Only the four fields it actually reads are filled; the rest stay zero. If
// that layout ever changes upstream this breaks silently, which is why the
// better fix is a transport-neutral entry point in zhac-components -- raised,
// not done here, because this SKU cannot modify that repo.
static void feed_late_identity(uint16_t nwk, uint16_t cluster_id,
                               const uint8_t* zcl, uint16_t zcl_len) {
    if (cluster_id != 0x0000 || !zcl || zcl_len == 0) return;
    if (zcl_len > 200) return;                 // keep the frame off the stack

    uint8_t af[17 + 200] = {};
    af[2]  = static_cast<uint8_t>(cluster_id & 0xFF);
    af[3]  = static_cast<uint8_t>((cluster_id >> 8) & 0xFF);
    af[4]  = static_cast<uint8_t>(nwk & 0xFF);
    af[5]  = static_cast<uint8_t>((nwk >> 8) & 0xFF);
    af[16] = static_cast<uint8_t>(zcl_len);
    std::memcpy(af + 17, zcl, zcl_len);
    zigbee_identity_on_af_incoming(af, static_cast<uint8_t>(17 + zcl_len));
}

// Tuya end-devices (MiBoxer FUT089Z, TS0044, TS011F, TS0001, ...) read genTime
// attribute 0x0007 (LocalTime) from the coordinator right after joining and
// keep asking until they get a real value; the remotes gate their button
// reporting on it. Nothing on our endpoint serves the Time cluster, so answer
// here as herdsman does (zhac_adapter_gen_time_read_rsp): every genTime
// attribute asked for from the hub clock and time zone, LocalTime with the
// zone and DST (C9 review M8); all UNSUPPORTED_ATTRIBUTE before NTP.
static void respond_gen_time(uint16_t nwk, uint8_t dst_ep, const uint8_t* zcl, uint16_t len) {
    uint8_t body[96];   // header + the ten genTime attributes
    const size_t n = nwk ? zhac_adapter_gen_time_read_rsp(zcl, len, body, sizeof(body)) : 0;
    if (n == 0) return;
    const bool sent = esp_zb_af_send(nwk, dst_ep, 0x000A, body, n);
    ESP_LOGI(TAG, "genTime read-resp -> nwk 0x%04x ep %u, %u bytes%s%s", nwk, dst_ep, (unsigned)n,
             time(nullptr) > 946684800 ? "" : " (clock not synced: UNSUPPORTED)", sent ? "" : " SEND FAILED");
}

// Does this device switch its radio off between polls? The adapter holds
// writes and Tuya queries for such devices and resends them when they next
// transmit (zhac_adapter_register_sleepy). For the coordinator's own children
// the neighbour table knows (rx_on_when_idle). A device parented by a router
// is not in it; there a battery power source (ZCL powerSource 0x03, bit 7 =
// backup battery) stands in.
bool esp_zb_is_sleepy(uint64_t ieee) {
    {
        zb_lock::Guard g;
        if (g) {
            ezb_nwk_info_iterator_t it = EZB_NWK_INFO_ITERATOR_INIT;
            ezb_nwk_neighbor_info_t nb{};
            while (ezb_nwk_get_next_neighbor(&it, &nb) == EZB_ERR_NONE) {
                if (nb.ieee_addr.u64 == ieee) return nb.rx_on_when_idle == 0;
            }
        }
    }
    ZapDevice d{};
    return zigbee_pool_snapshot(ieee, &d) && (d.power_source & 0x7F) == 0x03;
}

// Short addresses get reused. The pool learns them from announces, the stack's
// own address map from every frame -- the map is authoritative.
static void pool_set_nwk(uint64_t ieee, uint16_t nwk) {
    zigbee_pool_with_device(ieee, [](ZapDevice* d, void* c) {
        d->nwk_addr = *static_cast<uint16_t*>(c);
    }, &nwk);
    zigbee_pool_mark_dirty();
}

// ── Coordinator endpoint + group membership ─────────────────────────────
// A hardware zone-remote (MiBoxer FUT089Z: zones -> groups 101..108) is
// groupcast-only and not bindable, so its presses reach this coordinator only
// while endpoint 1 is a member of those groups. The stack's Groups server on
// EP1 keeps the APS group table; a self-addressed Add Group is the public way
// to fill it. The TI ZNP path has no equivalent (NATIVE_ZCL_GROUPS_DESIGN.md,
// Part B) -- this is the esp-zigbee "rank 1" path from that document.
static constexpr uint16_t kDefaultGroups[] = {101, 102, 103, 104, 105, 106, 107, 108};

// coord-endpoints begin (cut out by test/host/coord_endpoints)
static bool s_ep11_registered = false;
bool esp_zb_endpoint11_registered() { return s_ep11_registered; }
static bool s_ep110_registered = false;
bool esp_zb_endpoint110_registered() { return s_ep110_registered; }

// A fallback gives an endpoint up: the descriptor taken off the device is the caller's again and is freed (af.h: not while it is
// on a device). ponytail: whether ezb_af_free_endpoint_desc also frees the cluster descriptors hung on the endpoint is the closed
// libesp-zigbee-core's business; at worst the one Basic cluster (tens of bytes) stays, once, and only on a stack that refuses.
static void drop_endpoint(ezb_af_device_desc_t dev, uint8_t ep_id) {
    const ezb_af_ep_desc_t d = ezb_af_device_remove_endpoint_desc(dev, ep_id);
    if (d != EZB_INVALID_AF_EP_DESC) ezb_af_free_endpoint_desc(d);
}

static void register_coordinator_endpoint() {
    ezb_af_ep_config_t cfg{};
    cfg.ep_id              = 1;
    cfg.app_profile_id     = EZB_AF_HA_PROFILE_ID;
    cfg.app_device_id      = 0x0005;   // configuration tool, as the ZNP registers
    cfg.app_device_version = 0;
    ezb_af_device_desc_t dev = ezb_af_create_device_desc();
    ezb_af_ep_desc_t     ep  = ezb_af_create_endpoint_desc(&cfg);
    if (dev == EZB_INVALID_AF_DEVICE_DESC || ep == EZB_INVALID_AF_EP_DESC) {
        ESP_LOGW(TAG, "coordinator endpoint: descriptor alloc failed -- no group membership");
        return;
    }
    ezb_af_endpoint_add_cluster_desc(ep, ezb_zcl_basic_create_cluster_desc(nullptr, EZB_ZCL_CLUSTER_SERVER));
    // Server keeps the APS group table; client is what lets EP1 SEND Add Group
    // (the request is refused without it). One descriptor per role: a combined
    // role mask with a NULL config faulted inside the library on the bench.
    ezb_zcl_groups_cluster_server_config_t grp_cfg{};
    grp_cfg.name_support = 0;   // no group names
    ezb_af_endpoint_add_cluster_desc(ep, ezb_zcl_groups_create_cluster_desc(&grp_cfg, EZB_ZCL_CLUSTER_SERVER));
    ezb_af_endpoint_add_cluster_desc(ep, ezb_zcl_groups_create_cluster_desc(nullptr, EZB_ZCL_CLUSTER_CLIENT));
    // Device firmware updates (research 2026-11-18 C2, esp_zb_ota.cpp): one image at a time.
    ezb_zcl_ota_upgrade_cluster_server_config_t ota_cfg{};
    ota_cfg.ota_upgrade_file_table_size = 1;
    ezb_af_endpoint_add_cluster_desc(ep, ezb_zcl_ota_upgrade_create_cluster_desc(&ota_cfg, EZB_ZCL_CLUSTER_SERVER));
    ezb_af_device_add_endpoint_desc(dev, ep);
    // Endpoint 11, Home Automation, the same device id: the hub's source endpoint for the frames a converter sends
    // from it (z2m srcEndpoint 11: Schneider EER53000's queued settings; z-stack and herdsman register endpoint 11
    // too). Basic server only, a cluster endpoint 1 answers as well: nothing new is taken in. Endpoint 1 keeps the
    // groups, OTA and every frame the hub sends by default; when the stack refuses endpoint 11, endpoint 1 is
    // registered alone, as before (W6-H4).
    // Endpoint 110, the same: z2m's srcEndpoint 110 (Terncy's led_feedback_mode writes). Taken in last, dropped first:
    // a stack that refuses all three keeps 1 + 11, then 1 alone.
    bool ep11 = false, ep110 = false;
    if (ezb_af_dev_get_max_endpoint_num() < 3) {
        const ezb_err_t m = ezb_af_dev_set_max_endpoint_num(3);
        ESP_LOGI(TAG, "coordinator: room for 3 endpoints: %s (%d)", m == 0 ? "ok" : "FAILED", (int)m);
    }
    ezb_af_ep_config_t cfg11 = cfg;
    cfg11.ep_id = 11;
    ezb_af_ep_desc_t ep_11 = ezb_af_create_endpoint_desc(&cfg11);
    if (ep_11 != EZB_INVALID_AF_EP_DESC) {
        ezb_af_endpoint_add_cluster_desc(ep_11, ezb_zcl_basic_create_cluster_desc(nullptr, EZB_ZCL_CLUSTER_SERVER));
        ep11 = ezb_af_device_add_endpoint_desc(dev, ep_11) == 0;
        if (!ep11) ezb_af_free_endpoint_desc(ep_11);   // never added: still ours
    }
    ezb_af_ep_config_t cfg110 = cfg;
    cfg110.ep_id = 110;
    ezb_af_ep_desc_t ep_110 = ezb_af_create_endpoint_desc(&cfg110);
    if (ep_110 != EZB_INVALID_AF_EP_DESC) {
        ezb_af_endpoint_add_cluster_desc(ep_110, ezb_zcl_basic_create_cluster_desc(nullptr, EZB_ZCL_CLUSTER_SERVER));
        ep110 = ezb_af_device_add_endpoint_desc(dev, ep_110) == 0;
        if (!ep110) ezb_af_free_endpoint_desc(ep_110);   // never added: still ours
    }
    ezb_err_t e = ezb_af_device_desc_register(dev);
    if (e != 0 && ep110) {
        ESP_LOGW(TAG, "coordinator endpoints 1 + 11 + 110 refused (%d) -- without endpoint 110", (int)e);
        drop_endpoint(dev, 110);
        ep110 = false;
        e = ezb_af_device_desc_register(dev);
    }
    if (e != 0 && ep11) {
        ESP_LOGW(TAG, "coordinator endpoints 1 + 11 refused (%d) -- endpoint 1 alone", (int)e);
        drop_endpoint(dev, 11);
        ep11 = false;
        e = ezb_af_device_desc_register(dev);
    }
    s_ep11_registered = e == 0 && ep11 && ezb_af_get_simple_desc(11);
    s_ep110_registered = e == 0 && ep110 && ezb_af_get_simple_desc(110);
    ESP_LOGI(TAG, "coordinator endpoint 1 (Basic + Groups + OTA server): %s (%d); endpoint 11 (Basic): %s; endpoint 110 (Basic): %s",
             e == 0 ? "registered" : "FAILED", (int)e, s_ep11_registered ? "registered" : "not registered",
             s_ep110_registered ? "registered" : "not registered");
}
// coord-endpoints end

// The stack's own Groups server calls this to add an endpoint to a group (it
// is what an incoming Add Group ends in): exported by libesp-zigbee-core but
// not in any header. Argument order read from the library's call site: the
// group id, then the endpoint (checked against 1..254 in the prologue). A
// self-addressed ZCL Add Group does not loop back on this stack, so this is
// the one working way to make endpoint 1 a group member.
extern "C" int aps_group_table_add(uint16_t group_id, uint8_t endpoint);

bool esp_zb_coordinator_join_group(uint16_t group_id) {
    zb_lock::Guard g;
    if (!g) return false;
    const int e = aps_group_table_add(group_id, 1);
    if (e != 0) ESP_LOGW(TAG, "coordinator join group %u: aps_group_table_add -> %d", group_id, e);
    return e == 0;
}

static void join_default_groups() {
    unsigned ok = 0;
    for (uint16_t g : kDefaultGroups) ok += esp_zb_coordinator_join_group(g) ? 1 : 0;
    ESP_LOGI(TAG, "coordinator endpoint 1 joined %u/%u groups (%u..%u, zone remotes)", ok,
             (unsigned)(sizeof(kDefaultGroups) / sizeof(kDefaultGroups[0])),
             kDefaultGroups[0], kDefaultGroups[sizeof(kDefaultGroups) / sizeof(kDefaultGroups[0]) - 1]);
}


// The joins and the read-back run on their own task: app_main's stack is
// 4 KB and the ZCL request builder plus a blocking membership query overran
// it (FreeRTOS assert in the stdout mutex right after "joining groups").
static void group_join_task(void*) {
    vTaskDelay(pdMS_TO_TICKS(1500));   // let the stack settle after formation
    join_default_groups();
    vTaskDelete(nullptr);
}
static void spawn_group_join_task() {
    if (xTaskCreate(group_join_task, "zb_groups", 6144, nullptr, 3, nullptr) != pdPASS)
        ESP_LOGW(TAG, "group join task create failed -- zone remotes will not be heard");
}

// ── ZCL Default Response + retry guard ─────────────────────────────────
// Tuya sleepy remotes (TS0044, TS004F, FUT089Z) resend a command when no ZCL
// Default Response comes back -- on the bench one press of a TS0044 arrived
// as two "1_single" actions 300 ms apart and toggled a relay twice. The ZNP
// path answers every unicast command (zigbee_send_default_response); this
// backend consumed all ZCL frames and answered nothing. Same rule here: reply
// to every unicast command whose frame control did not opt out, never to a
// response, and drop an identical resend that slips through anyway.
static void send_default_response_if_needed(uint16_t nwk, uint8_t src_ep, uint16_t cluster,
                                            const uint8_t* zcl, uint16_t len) {
    zhc_zcl::Header h;
    if (nwk == 0 || !zhc_zcl::parse_header(zcl, len, &h) || !zhc_zcl::wants_default_response(cluster, h)) return;
    const uint8_t in_fc = h.fc;
    const bool    mfg   = h.mfg;
    const uint8_t tsn   = h.tsn;
    const uint8_t cmd   = h.cmd;
    uint8_t out[8];
    size_t  n  = 0;
    uint8_t fc = 0x10;                                          // no response to this response
    if (!(in_fc & 0x08)) fc |= 0x08;                            // flip direction
    if (mfg) fc |= 0x04;
    out[n++] = fc;
    if (mfg) { out[n++] = zcl[1]; out[n++] = zcl[2]; }
    out[n++] = tsn;
    out[n++] = 0x0B;                                            // Default Response
    out[n++] = cmd;
    out[n++] = 0x00;                                            // SUCCESS
    esp_zb_af_send(nwk, src_ep ? src_ep : 1, cluster, out, n);
}

static void coordinator_repair_on_frame(uint64_t ieee, uint16_t nwk, ZapDevice& dev);

// IAS Zone auto-enroll, as the ZNP path does (zigbee_mgr.cpp
// zcl_maybe_respond_ias_enroll): a motion/contact/leak sensor that is not
// enrolled sends Zone Enroll Request and reports nothing until it is answered.
// IAS_CIE_Address goes first for the few (Develco, Heiman) that insist on it;
// writing it again is harmless. The response as zigbee-herdsman answers the
// request: the request's TSN, zone id 23, no default response (C11). True when
// the frame was such a request.
static bool respond_ias_enroll(uint16_t nwk, uint8_t src_ep, uint16_t cluster,
                               const uint8_t* zcl, uint16_t len) {
    if (nwk == 0 || !zhc_zcl::is_zone_enroll_request(cluster, zcl, len)) return false;
    const uint8_t ep = src_ep ? src_ep : 1;
    uint8_t f[16];
    if (const uint64_t coord = zigbee_mgr_coordinator_ieee()) {
        const size_t n = zhc_zcl::write_cie_address(f, sizeof(f), zcl_seq_next(), coord);
        esp_zb_af_send(nwk, ep, 0x0500, f, n);
    }
    zhc_zcl::Header h{};
    zhc_zcl::parse_header(zcl, len, &h);   // is_zone_enroll_request parsed it already
    const size_t n = zhc_zcl::zone_enroll_response(f, sizeof(f), h.tsn, zhc_zcl::kIasZoneId);
    const bool ok = esp_zb_af_send(nwk, ep, 0x0500, f, n);
    ESP_LOGI(TAG, "ias_zone enroll: nwk=0x%04x ep=%u %s", nwk, ep, ok ? "responded" : "response NOT sent");
    return true;
}

// An identical cluster-specific command (same source, cluster, TSN) inside
// 1.5 s is the device's retry, not a second press.
static bool zcl_is_retry(uint16_t nwk, uint16_t cluster, const uint8_t* zcl, uint16_t len) {
    zhc_zcl::Header h;
    if (!zhc_zcl::parse_header(zcl, len, &h) || !h.cluster_specific) return false;   // commands only
    const uint8_t tsn = h.tsn;
    struct Seen { uint16_t nwk, cluster; uint8_t tsn; int64_t us; };
    static Seen s_seen[8];
    static uint8_t s_next = 0;
    const int64_t now = esp_timer_get_time();
    for (const Seen& e : s_seen) {
        if (e.nwk == nwk && e.cluster == cluster && e.tsn == tsn && now - e.us < 1500 * 1000LL) return true;
    }
    s_seen[s_next] = Seen{nwk, cluster, tsn, now};
    s_next = static_cast<uint8_t>((s_next + 1) % 8);
    return false;
}

static bool on_apsde_indication_inner(const ezb_apsde_data_ind_t* ind) {
    if (!ind || !ind->asdu || ind->asdu_length == 0) return false;
    // ZDO answers (profile 0x0000: Bind_rsp 0x8021, Simple_Desc_rsp 0x8004, ...)
    // reach this hook too. The interview engine gets them through its ZDO
    // callbacks; feeding them to the ZCL decoder only produced
    // "decode_frame failed cluster=0x8021" noise and fake unhandled entries.
    if (ind->profile_id == 0x0000) return false;
    // Groupcast destination: the decoder synthesises `zone` from it (FUT089Z 101..108).
    const uint16_t group_id = (ind->dst_address.addr_mode == EZB_ADDR_MODE_GROUP)
                                  ? ind->dst_address.u.group_addr.group : 0;
    if (group_id) {
        // Rare and diagnostic: proves the coordinator's group membership works.
        ESP_LOGI(TAG, "groupcast to group %u: cluster 0x%04x from %s 0x%04x, %u bytes", group_id,
                 ind->cluster_id, ind->src_address.addr_mode == EZB_ADDR_MODE_EXT ? "ieee" : "nwk",
                 ind->src_address.addr_mode == EZB_ADDR_MODE_EXT
                     ? (unsigned)(ind->src_address.u.extended_addr.u64 & 0xFFFF)
                     : (unsigned)ind->src_address.u.short_addr,
                 (unsigned)ind->asdu_length);
    }

    // Source may arrive short or extended; the pool is keyed by IEEE.
    // One record for the pool lookups below, static: this callback runs only
    // on the stack task, and the decode further down needs that task's stack
    // (review ZR-04). Read only after a lookup that found something.
    static ZapDevice snap;
    uint64_t ieee = 0;
    uint16_t nwk  = 0;
    if (ind->src_address.addr_mode == EZB_ADDR_MODE_EXT) {
        // ezb_extaddr_t is a packed union struct, not a raw byte array.
        ieee = ind->src_address.u.extended_addr.u64;
        if (zigbee_pool_snapshot(ieee, &snap)) nwk = snap.nwk_addr;
    } else {
        nwk = ind->src_address.u.short_addr;
        if (zigbee_pool_snapshot_by_nwk(nwk, &snap)) {
            ieee = snap.ieee_addr;
            // A stale pool entry can still hold the address a newly joined
            // device now uses; every frame from the newcomer would then decode
            // under the old device and the newcomer would look silent.
            ezb_extaddr_t ext{};
            if (ezb_address_extended_by_short(nwk, &ext) == 0 && ext.u64 != 0 &&
                ext.u64 != ieee) {
                pool_set_nwk(ieee, 0);   // the old holder no longer has it
                if (zigbee_pool_snapshot(ext.u64, &snap)) {
                    pool_set_nwk(ext.u64, nwk);
                    ESP_LOGW(TAG, "nwk 0x%04x is %016llx, not %016llx -- pool refreshed",
                             nwk, (unsigned long long)ext.u64, (unsigned long long)ieee);
                    ieee = ext.u64;
                } else {
                    ESP_LOGW(TAG, "nwk 0x%04x is %016llx (not in the pool), not %016llx "
                                  "-- stale address cleared", nwk,
                             (unsigned long long)ext.u64, (unsigned long long)ieee);
                    ieee = 0;
                }
            }
        } else {
            // Short address the pool does not know: a sleepy device rejoined
            // through a router without an announce we saw, or came back under
            // a new address. The stack's address map knows the IEEE; refresh
            // the pool so the frame decodes under the right device instead of
            // vanishing into the unhandled counter.
            ezb_extaddr_t ext{};
            if (ezb_address_extended_by_short(nwk, &ext) == 0 && ext.u64 != 0 &&
                !zigbee_pool_snapshot(ext.u64, &snap)) {
                // Joined (the stack resolves it) but not ours: adopt it. The
                // pool entry appears now, so this frame and the next ones
                // decode under the right device; the interview fills identity.
                // The admission gate may refuse it (ZR-02): then it stays unknown.
                zb_interview_adopt(ext.u64, nwk);
                if (zigbee_pool_snapshot(ext.u64, &snap)) ieee = snap.ieee_addr;
            } else if (ezb_address_extended_by_short(nwk, &ext) == 0 && ext.u64 != 0 &&
                       zigbee_pool_snapshot(ext.u64, &snap)) {
                ieee = ext.u64;
                pool_set_nwk(ieee, nwk);
                ESP_LOGI(TAG, "%016llx now at nwk 0x%04x (pool had 0x%04x) -- address refreshed",
                         (unsigned long long)ieee, nwk, snap.nwk_addr);
            }
        }
    }

    // Unless the device's definition answers its time read itself (z2m
    // customReadResponse: SWV-ZF2; C9), from the decoder below.
    if (ind->cluster_id == 0x000A &&
        !(ieee && snap.ieee_addr == ieee &&
          zhac_adapter_answers_read(ieee, snap.model_id, snap.manufacturer_name, 0x000A))) {
        respond_gen_time(nwk, ind->src_endpoint, ind->asdu, ind->asdu_length);
    }
    if (group_id == 0) {
        // An enroll request is answered by the Enroll Response, not a Default
        // Response, and carries nothing to decode (ZNP path: same).
        if (respond_ias_enroll(nwk, ind->src_endpoint, ind->cluster_id, ind->asdu, ind->asdu_length))
            return false;
        send_default_response_if_needed(nwk, ind->src_endpoint, ind->cluster_id, ind->asdu, ind->asdu_length);
        if (zcl_is_retry(nwk, ind->cluster_id, ind->asdu, ind->asdu_length)) {
            // Published once; but its answer may be what was lost (a Salus syncRequest, a keypad's arm frame):
            // herdsman hands every frame to the converters, so the definition runs again for its replies.
            ESP_LOGD(TAG, "retry of a command from nwk 0x%04x cluster 0x%04x: replies only", nwk, ind->cluster_id);
            if (ieee && snap.ieee_addr == ieee && snap.model_id[0]) {
                zhac_adapter_set_runtime_addr(ieee, nwk);
                zhac_adapter_replay(ieee, snap.model_id, snap.manufacturer_name[0] ? snap.manufacturer_name : nullptr,
                                    group_id, ind->cluster_id, ind->src_endpoint, 0, ind->asdu, ind->asdu_length);
            }
            return false;
        }
    }

    if (ieee == 0) {
        // Frame from a device not in the pool: nothing to match a definition
        // against yet. Record it so /api/diagnostics/unhandled shows it rather
        // than it vanishing. The raw frame goes in: zb_diag_frame_id parses its
        // header (a manufacturer-specific one is 5 bytes) and files it under its
        // real attribute or command id.
        const size_t zcl_len = ind->asdu ? ind->asdu_length : 0;
        zb_diag_record_unhandled(ind->cluster_id, ind->asdu, zcl_len, 0);
        // Say so, rate-limited: a device that talks but is not in the pool was
        // invisible in the log, which reads exactly like a device that is silent.
        static int64_t s_unknown_log_us = 0;
        const int64_t now_us = esp_timer_get_time();
        if (now_us - s_unknown_log_us > 10 * 1000000LL) {
            s_unknown_log_us = now_us;
            const ZbFrameId fid = zb_diag_frame_id(ind->asdu, zcl_len);
            ESP_LOGI(TAG, "frame from a source not in the pool: nwk 0x%04x cluster 0x%04x %s 0x%04x",
                     nwk, ind->cluster_id, fid.is_cmd ? "cmd" : "attr", fid.id);
        }
        return false;
    }

    // Link quality. Every APS indication carries it and nothing else on this
    // backend ever wrote it, so the UI showed lqi 0 for every device forever.
    // The number comes from RSSI: the radio's own LQI byte sits near 10 whatever
    // the signal (esp_zb_lqi.h). RSSI 0 / 127 means the stack had no reading.
    // A non-zero raw LQI still gates the last_seen refresh, as before.
    // Cheap in-place update under the pool's own visitor lock.
    const bool    have_rssi = ind->rssi < 0;
    const uint8_t lqi       = have_rssi ? zhc_zb::lqi_from_rssi(ind->rssi) : 0;
    if (ieee != 0 && ind->lqi != 0) {
        struct LqiCtx { bool have; uint8_t lqi; uint32_t now; };
        LqiCtx lc{have_rssi, lqi, esp_zigbee_backend_wall_clock_s()};
        zigbee_pool_with_device(ieee, [](ZapDevice* d, void* c) {
            auto* x = static_cast<LqiCtx*>(c);
            if (x->have) d->link_quality = x->lqi;
            if (x->now) d->last_seen = x->now;
        }, &lc);
    }
    // The link statistics keep the reading whatever the raw LQI byte says (R8).
    if (ieee && ind->rssi < 0) esp_zb_linkstat_rx(ieee, ind->rssi);

    // Give the interview engine first sight of the frame. It only consumes
    // Basic-cluster replies it is actively waiting for; everything continues
    // to the adapter either way.
    zb_interview_note_traffic(ieee);   // awake now: retry the interview at once
    zb_interview_feed_zcl(nwk, ind->cluster_id, ind->src_endpoint,
                          ind->asdu, static_cast<uint8_t>(ind->asdu_length));
    zb_groups_feed_zcl(nwk, ind->cluster_id, ind->src_endpoint, ind->asdu,
                       static_cast<uint8_t>(ind->asdu_length));
    esp_zb_cfg_feed_zcl(nwk, ind->cluster_id, ind->src_endpoint, ind->asdu,
                        static_cast<uint8_t>(ind->asdu_length));
    feed_late_identity(nwk, ind->cluster_id, ind->asdu, ind->asdu_length);
    // Basic's applicationVersion, from whatever Basic answer or report comes by (the interview's own read, a late
    // one): definition matching keeps it (W6-B fix round 2, I-B; -1 = not in this frame, ignored).
    if (ind->cluster_id == 0x0000 && ind->asdu && ind->asdu_length <= 0xFF)
        zhac_adapter_set_app_version(ieee, zigbee_parse_app_version(ind->asdu, static_cast<uint8_t>(ind->asdu_length)));

    // Identity strings for the matcher, straight from the pool snapshot (the
    // static record above; every use below is behind `have`).
    ZapDevice& dev = snap;
    const bool have = zigbee_pool_snapshot(ieee, &dev);
    const char* model = (have && dev.model_id[0]) ? dev.model_id : nullptr;
    const char* manuf = (have && dev.manufacturer_name[0]) ? dev.manufacturer_name : nullptr;

    zhac_adapter_set_runtime_addr(ieee, nwk);

    const bool decoded = zhac_adapter_try_decode(
        ieee, model, manuf,
        group_id,
        ind->cluster_id, ind->src_endpoint, lqi,
        ind->asdu, ind->asdu_length);

    if (!decoded) zb_diag_record_unhandled(ind->cluster_id, ind->asdu, ind->asdu ? ind->asdu_length : 0, ieee);

    // The decoder found a definition for this device, so its identity is
    // complete and supported whatever the pool says. A pool entry can lag
    // (identity came through the late path while an interview attempt was
    // still failing and wrote UNKNOWN over it -- a Saswell TRV sat at
    // "iv=2 sup=0" forever, and the configure kick below never fired).
    // Heal it here: the kick and the rejoin fast-path both key on MATCHED.
    if (decoded && have &&
        (dev.support_state != static_cast<uint8_t>(SupportState::MATCHED) ||
         dev.interview_state != static_cast<uint8_t>(InterviewState::IDENTITY_READY))) {
        zigbee_pool_with_device(ieee, [](ZapDevice* d, void*) {
            d->interview_state = static_cast<uint8_t>(InterviewState::IDENTITY_READY);
            d->support_state   = static_cast<uint8_t>(SupportState::MATCHED);
        }, nullptr);
        zigbee_pool_mark_dirty();
        ESP_LOGI(TAG, "%016llx decodes with a definition but the pool said iv=%u sup=%u -- marked identified+matched",
                 (unsigned long long)ieee, dev.interview_state, dev.support_state);
        dev.support_state = static_cast<uint8_t>(SupportState::MATCHED);
    }

    // An awake device whose configure never completed: queue it again while it
    // listens, rate-limited and capped (esp_zb_configure_kick.h).
    static ConfigureKick s_kick;
    if (have && s_kick.due(ieee, dev.support_state == static_cast<uint8_t>(SupportState::MATCHED),
                           dev.configure_state == static_cast<uint8_t>(ConfigureState::DONE),
                           dev.configure_attempts, esp_timer_get_time())) {
        ESP_LOGI(TAG, "%016llx is awake and not configured -- running configure now",
                 (unsigned long long)ieee);
        zigbee_configure_enqueue(ieee);
    }

    if (have && (dev.flags & (ZAP_DEV_FIX_BINDS | ZAP_DEV_FIX_CIE)))
        coordinator_repair_on_frame(ieee, nwk, dev);

    return false;
}

// The stack sees ZDO (profile 0), the Groups cluster and OTA Upgrade (the
// server on endpoint 1 answers devices' firmware queries, esp_zb_ota.cpp);
// everything else is consumed here. With endpoint 1 registered (Basic + Groups,
// for group membership) the stack's ZCL engine would otherwise process every
// device report against an endpoint that declares none of those clusters -- on
// the bench that ended in a ZBOSS assert ten seconds after boot. ZHAC decodes
// for its own shadow; the devices get no other ZCL replies from the stack,
// exactly as before the endpoint existed.
static bool from_self(const ezb_address_t& src);   // tx-delivery, below

void esp_zb_ota_on_frame(const ezb_apsde_data_ind_t* ind);   // esp_zb_ota.cpp
void esp_zb_ota_attach(void);

static bool on_apsde_indication(const ezb_apsde_data_ind_t* ind) {
    if (!ind) return false;
    if (ind->profile_id == 0x0000) return false;          // ZDO: the stack's
    const bool mine = from_self(ind->src_address);
    if (!mine) on_apsde_indication_inner(ind);            // not the hub's own groupcast (B5)
    if (ind->cluster_id == 0x0019) {                      // OTA Upgrade: the stack's server answers (C2)
        if (!mine) esp_zb_ota_on_frame(ind);
        return false;
    }
    return ind->cluster_id != 0x0004;                     // Groups: the stack's too
}

// ── Egress: adapter-encoded ZCL out over APS ─────────────────────────────
//
// Delivery (research 2026-11-18 B1): every frame sent here is kept in s_tx
// until the stack confirms it. The first failure of a frame to a device that
// keeps its receiver on looks the device's address up again (ZDO NWK_addr_req,
// broadcast) and resends the frame once, to the new address when it moved --
// what zigbee-herdsman does. Nobody answering the lookup is as good as an
// unanswered ping: the device goes offline (zhac_adapter_unreachable). A sleepy
// device is only logged: the adapter already holds its writes for its next
// wake. Lookups share the broadcast budget with the collection groupcasts.
// tx-delivery begin (cut out by test/host/tx_delivery)
namespace {
EXT_RAM_BSS_ATTR tx_track::Table s_tx;    // ~2.4 KB in PSRAM
BroadcastBudget  s_bcast;
portMUX_TYPE     s_tx_mux = portMUX_INITIALIZER_UNLOCKED;
EXT_RAM_BSS_ATTR tx_track::Frame s_stage;    // af_send's copy for s_tx, under s_tx_mux (not on every sender's stack)
EXT_RAM_BSS_ATTR tx_track::Frame s_resend;   // on_nwk_addr only (stack task)

uint32_t ms_now() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }
}  // namespace

static bool af_send(uint16_t nwk_addr, uint8_t dst_ep, uint16_t cluster_id,
                    const uint8_t* zcl_data, size_t zcl_len, bool resend, uint16_t profile_id = 0x0104,
                    uint8_t src_ep = 1);

// Non-static: esp_zb_interview.cpp sends its Basic-cluster reads through this
// rather than duplicating the apsde plumbing (declared in esp_zb_interview.h).
bool esp_zb_af_send(uint16_t nwk_addr, uint8_t dst_ep, uint16_t cluster_id,
                    const uint8_t* zcl_data, size_t zcl_len) {
    return af_send(nwk_addr, dst_ep, cluster_id, zcl_data, zcl_len, false);
}
bool esp_zb_af_send_from(uint16_t nwk_addr, uint8_t dst_ep, uint16_t cluster_id,
                         const uint8_t* zcl_data, size_t zcl_len, uint8_t src_ep) {
    return af_send(nwk_addr, dst_ep, cluster_id, zcl_data, zcl_len, false, 0x0104, src_ep ? src_ep : 1);
}
// The same with the frame's APS profile (a converter's TzDispatchResult::profile_id, Shelly Gen4 RPC 0xC001; W6-B2 H3)
// and the hub's endpoint it goes from (TzDispatchResult::src_endpoint, Schneider EER53000 11; W6-H4); 0 = 0x0104 / 1.
static bool esp_zb_af_send_profile(uint16_t nwk_addr, uint8_t dst_ep, uint16_t cluster_id,
                                   const uint8_t* zcl_data, size_t zcl_len, uint16_t profile_id, uint8_t src_ep = 0) {
    return af_send(nwk_addr, dst_ep, cluster_id, zcl_data, zcl_len, false, profile_id ? profile_id : 0x0104,
                   src_ep ? src_ep : 1);
}

// The lookup after a failed send ended (stack task).
static void on_nwk_addr(const ezb_zdo_nwk_addr_req_result_t* r, void* ctx) {
    const uint32_t token = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ctx));
    uint64_t ieee = 0;
    bool again = false;
    taskENTER_CRITICAL(&s_tx_mux);
    const bool mine = s_tx.take(token, &s_resend, &ieee, &again);
    taskEXIT_CRITICAL(&s_tx_mux);
    if (!mine) return;
    const bool answered = r && r->error == 0 && r->rsp && r->rsp->status == 0 &&
                          r->rsp->ieee_addr_remote_dev.u64 == ieee;
    if (!answered) {
        // Only the stack's timeout means nobody answered. An error within
        // milliseconds means the broadcast never went out (its tables full
        // after a power cut, the channel busy): no verdict (review P4 #2).
        if (r && r->error == EZB_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "%016llx did not take cluster 0x%04x and nobody answered for its address -- offline",
                     (unsigned long long)ieee, s_resend.cluster);
            zhac_adapter_unreachable(ieee);
        } else {
            ESP_LOGW(TAG, "%016llx did not take cluster 0x%04x -- address not looked up (error 0x%x)",
                     (unsigned long long)ieee, s_resend.cluster, r ? (unsigned)r->error : 0u);
        }
        return;
    }
    const uint16_t nwk = r->rsp->nwk_addr_remote_dev;
    if (nwk != s_resend.nwk) {
        pool_set_nwk(ieee, nwk);
        ESP_LOGI(TAG, "%016llx moved from 0x%04x to 0x%04x", (unsigned long long)ieee, s_resend.nwk, nwk);
    }
    if (!again) {   // a Toggle or a step (it may have run, only its acks lost), or out of date
        ESP_LOGI(TAG, "%016llx: cluster 0x%04x not sent again", (unsigned long long)ieee, s_resend.cluster);
        return;
    }
    af_send(nwk, s_resend.ep, s_resend.cluster, s_resend.data, s_resend.len, true, s_resend.profile,
            s_resend.src_ep ? s_resend.src_ep : 1);
}

// The stack's APSDE-DATA.confirm for a frame sent by af_send (stack task).
static void on_apsde_confirm(const ezb_apsde_data_confirm_t* c) {
    if (!c || c->dst_address.addr_mode != EZB_ADDR_MODE_SHORT) return;   // groupcasts are not tracked
    const uint16_t nwk = c->dst_address.u.short_addr;
    // The device the hub addressed: the pool's, also when the stack's own
    // address map no longer has that address.
    ZapDevice d{};
    const uint64_t ieee = zigbee_pool_snapshot_by_nwk(nwk, &d) ? d.ieee_addr : 0;
    // R8 link statistics: every confirm of a send is one delivery, kept or lost. A device that sleeps between polls is
    // not counted when a send fails (it is not listening by design), nor is one the hub already shows as offline (the
    // offline mark says it, a failure rate on top says nothing new); an ok confirm never asks.
    const bool sleepy = ieee && c->status != 0 && esp_zb_is_sleepy(ieee);
    const bool uncounted = sleepy || (ieee && c->status != 0 && zhac_adapter_device_offline(ieee));
    if (ieee && !uncounted) esp_zb_linkstat_delivery(ieee, c->status == 0);
    uint32_t token = 0;
    taskENTER_CRITICAL(&s_tx_mux);
    const tx_track::Verdict v = s_tx.confirm(nwk, c->cluster_id, c->asdu, c->asdu_length, c->status, &token);
    taskEXIT_CRITICAL(&s_tx_mux);
    if (v == tx_track::Verdict::kNone) return;
    if (v == tx_track::Verdict::kFailed) {
        ESP_LOGW(TAG, "%016llx (0x%04x) did not take cluster 0x%04x, also after its address was looked up "
                      "again (status 0x%02x)", (unsigned long long)ieee, nwk, c->cluster_id, c->status);
        return;
    }
    bool asked = false;
    if (ieee && !sleepy) {
        taskENTER_CRITICAL(&s_tx_mux);
        const bool budget = s_bcast.take(ms_now());
        if (budget) s_tx.looking_up(token, ieee);
        taskEXIT_CRITICAL(&s_tx_mux);
        if (budget) {
            ezb_zdo_nwk_addr_req_t req{};
            req.dst_nwk_addr = 0xFFFD;                       // every device that keeps its receiver on
            req.field.ieee_addr_of_interest.u64 = ieee;
            req.field.request_type = 0;                      // that device only
            req.cb = on_nwk_addr;
            req.user_ctx = reinterpret_cast<void*>(static_cast<uintptr_t>(token));
            asked = ezb_zdo_nwk_addr_req(&req) == 0;
        }
    }
    if (asked) return;
    taskENTER_CRITICAL(&s_tx_mux);
    s_tx.take(token, nullptr, nullptr);
    taskEXIT_CRITICAL(&s_tx_mux);
    if (sleepy) {
        ESP_LOGD(TAG, "%016llx (0x%04x, asleep) did not take cluster 0x%04x (status 0x%02x)",
                 (unsigned long long)ieee, nwk, c->cluster_id, c->status);
    } else {
        ESP_LOGW(TAG, "0x%04x (%016llx) did not take cluster 0x%04x (status 0x%02x)%s", nwk,
                 (unsigned long long)ieee, c->cluster_id, c->status,
                 ieee ? " -- address not looked up (broadcast budget spent, or the stack refused)" : " (not in the pool)");
    }
}

static bool af_send(uint16_t nwk_addr, uint8_t dst_ep, uint16_t cluster_id,
                    const uint8_t* zcl_data, size_t zcl_len, bool resend, uint16_t profile_id, uint8_t src_ep) {
    if (!zcl_data || zcl_len == 0) return false;
    // esp-zigbee takes at most 82 bytes in one APS frame without APS security or fragmentation (its
    // aps_get_max_asdu; over it, the request fails with APS status 0xA0, ASDU_TOO_LONG); the hub sends no
    // fragmented frames, as z2m. Refused here, said plainly (SLS W6-B fix round 1).
    constexpr size_t kMaxAsdu = 82;
    if (zcl_len > kMaxAsdu) {
        ESP_LOGW(TAG, "frame to 0x%04x cluster 0x%04x not sent: %u bytes, one Zigbee frame carries %u at most",
                 nwk_addr, cluster_id, static_cast<unsigned>(zcl_len), static_cast<unsigned>(kMaxAsdu));
        return false;
    }

    ezb_apsde_data_req_t req{};
    req.dst_address.addr_mode   = EZB_ADDR_MODE_SHORT;
    req.dst_address.u.short_addr = nwk_addr;
    req.src_endpoint = src_ep;       // 1, or a converter's (EER53000: 11; Terncy: 110; registered at start; W6-H4)
    req.dst_endpoint = dst_ep ? dst_ep : 1;
    req.cluster_id   = cluster_id;
    req.profile_id   = profile_id;   // Home Automation unless a converter names another (Shelly RPC 0xC001)
    req.radius       = 0;
    req.tx_options   = EZB_APSDE_TX_OPT_ACK_TX;
    req.asdu_length  = static_cast<uint16_t>(zcl_len);
    req.asdu         = const_cast<uint8_t*>(zcl_data);

    uint32_t token = 0;
    if (zcl_len <= tx_track::kFrameMax) {
        const uint32_t now = ms_now();
        taskENTER_CRITICAL(&s_tx_mux);
        s_stage.nwk = nwk_addr;
        s_stage.ep = req.dst_endpoint;
        s_stage.cluster = cluster_id;
        s_stage.len = static_cast<uint8_t>(zcl_len);
        s_stage.profile = profile_id;
        s_stage.src_ep = src_ep;
        std::memcpy(s_stage.data, zcl_data, zcl_len);
        token = s_tx.sent(s_stage, resend, now);   // before the request: its confirm can come first
        taskEXIT_CRITICAL(&s_tx_mux);
    }
    auto untrack = [token] {   // no request, no confirm
        taskENTER_CRITICAL(&s_tx_mux);
        s_tx.cancel(token);
        taskEXIT_CRITICAL(&s_tx_mux);
    };

    // EZB_ERR_NO_MEM (1) means the stack's buffer pool is spent: frames queued
    // for sleeping children hold a buffer each until delivered or expired
    // (~8 s). A sleepy thermostat under interview + configure hit this on
    // every bind, read and DATA_QUERY, so nothing reached it even when awake.
    // From a task, wait for the pool to drain a little instead of failing
    // at once; from the stack's own callback context never block.
    // (esp_zb_send_retry.h; host test send_retry). A definition's reply from the decode runs here on the stack task.
    constexpr int kLockFailed = -1;
    const int err = zb_send::request_with_retry(
        xTaskGetCurrentTaskHandle() == zb_lock::stack_task(),
        [&req]() -> int {
            zb_lock::Guard g;
            return g ? static_cast<int>(ezb_apsde_data_request(&req)) : kLockFailed;
        },
        [](unsigned ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }, static_cast<int>(EZB_ERR_NO_MEM));
    if (err == kLockFailed) {
        untrack();
        return false;
    }
    if (err != 0) {
        untrack();
        ESP_LOGW(TAG, "apsde_data_request to 0x%04x cluster 0x%04x failed (%d)%s",
                 nwk_addr, cluster_id, (int)err,
                 err == EZB_ERR_NO_MEM ? " -- stack buffers full (frames pending for sleeping children)" : "");
        return false;
    }
    return true;
}

// A collection whose members are exactly a native ZCL group switches with one
// groupcast instead of a frame per member (research 2026-11-18 B5). It travels
// as a network-wide broadcast, so it spends the broadcast budget; there is no
// APS ACK for it, and its confirm is not tracked (on_apsde_confirm).
bool esp_zb_groupcast_onoff(uint16_t group_id, uint8_t cmd) {
    if (group_id == 0 || cmd > 2) return false;
    taskENTER_CRITICAL(&s_tx_mux);
    const bool budget = s_bcast.take(ms_now());
    taskEXIT_CRITICAL(&s_tx_mux);
    if (!budget) {
        ESP_LOGI(TAG, "groupcast to group %u: broadcast budget spent -- one command per member", group_id);
        return false;
    }
    uint8_t f[3] = {0x11, zcl_seq_next(), cmd};   // cluster command, to the server, no default response
    ezb_apsde_data_req_t req{};
    req.dst_address.addr_mode          = EZB_ADDR_MODE_GROUP;
    req.dst_address.u.group_addr.group = group_id;
    req.dst_address.u.group_addr.bcast = 0xFFFD;   // the devices that keep their receiver on
    req.src_endpoint = 1;
    req.cluster_id   = 0x0006;
    req.profile_id   = 0x0104;
    req.asdu_length  = sizeof(f);
    req.asdu         = f;
    ezb_err_t err = 0;
    {
        zb_lock::Guard g;
        if (!g) return false;
        err = ezb_apsde_data_request(&req);
    }
    if (err != 0) {
        ESP_LOGW(TAG, "groupcast to group %u failed (%d) -- one command per member", group_id, (int)err);
        return false;
    }
    ESP_LOGI(TAG, "groupcast to group %u: genOnOff command %u", group_id, cmd);
    return true;
}

// A frame the hub sent itself. The stack hands a groupcast to endpoint 1 too
// when it is in the group (aps_send_msg_task -> aps_send_msg_loopback), and it
// is in every group a device joined (esp_zb_groups.cpp). From 0x0000 it would
// decode under a pool device whose address is not known (0), or the address
// map would offer the hub itself for adoption.
static bool from_self(const ezb_address_t& src) {
    if (src.addr_mode == EZB_ADDR_MODE_SHORT) return src.u.short_addr == 0x0000;
    const uint64_t coord = zigbee_mgr_coordinator_ieee();
    return src.addr_mode == EZB_ADDR_MODE_EXT && coord != 0 && src.u.extended_addr.u64 == coord;
}
// tx-delivery end

// Commands the adapter encodes carry a placeholder TSN (0). The ZNP bridge
// numbers them; this path sent them as they came, so every library command
// from this hub had TSN 0 -- and a Tuya device takes a frame with the TSN of
// the one before for a resend of it. Number them from the shared counter.
// Replies built in this file (genTime, default responses) must keep the
// request's TSN and call esp_zb_af_send directly.
// Returns the TSN it put on the air (zcl_seq_next(): 1..255), or 0 when the frame did not go out. The
// adapter keeps it with a held write: the device's Write Attributes Response echoes it (zhac_af_send_fn_t).
static uint8_t esp_zb_adapter_send(uint16_t nwk_addr, uint8_t dst_ep, uint16_t cluster_id,
                                   const uint8_t* zcl_data, size_t zcl_len, uint16_t profile_id, uint8_t src_ep) {
    uint8_t f[128];
    if (!zcl_data || zcl_len > sizeof(f)) return 0;
    const size_t tsn_at = (zcl_data[0] & 0x04) ? 3 : 1;   // manufacturer code sits before it
    if (zcl_len < tsn_at + 2) return 0;                    // TSN and command id
    std::memcpy(f, zcl_data, zcl_len);
    const uint8_t tsn = zcl_seq_next();
    f[tsn_at] = tsn;
    return esp_zb_af_send_profile(nwk_addr, dst_ep, cluster_id, f, zcl_len, profile_id, src_ep) ? tsn : 0;
}

// ── Coordinator address pin ──────────────────────────────────────────────
//
// Joined devices know the coordinator by its IEEE address: it is the trust
// centre address, and their report bindings point at it. The stack takes it
// from the radio's MAC, so the same network moved to another board (S31 ->
// P4), or a P4 board with a replaced C6, would come up under a new address
// and the devices' reports would go nowhere. The address the network first
// ran with is therefore kept in NVS and set again before every start.
static constexpr char kPinNs[]  = "zb_coord";   // also in ws_bridge.cpp erase_storage_keeping_pin()
static constexpr char kPinKey[] = "ieee";
// Set once the ZR-01 repair has marked the devices. A device-store flag, not
// an NVS key of its own: it must roll back, move and reset with the records
// that carry the repair's per-device flags.
static constexpr char kRepairFlag[] = "coord_rebind";

// The address the network runs under, for everything that names the
// coordinator to a device (binds, IAS CIE, the Bind tab). It used to be read
// from the radio, which is the factory EUI-64: on a pinned network that is a
// node nobody knows (review 2026-10-24 ZR-01). Set where the stack's address
// is known, under its lock; read lock-free from any task.
static std::atomic<uint64_t> s_coord_ieee{0};
// The radio's factory address when it differs from the network's: binds made
// before the fix point there. 0 otherwise.
static std::atomic<uint64_t> s_stale_bind_target{0};

uint64_t esp_zigbee_backend_coordinator_pin(void) {
    uint64_t pin = 0;
    nvs_handle_t h;
    const esp_err_t e = nvs_open(kPinNs, NVS_READONLY, &h);
    if (e == ESP_OK) {
        if (nvs_get_u64(h, kPinKey, &pin) != ESP_OK) pin = 0;
        nvs_close(h);
        return pin;
    }
    if (e != ESP_ERR_NVS_NOT_INITIALIZED) return 0;   // mounted, no pin yet
    const esp_partition_t* p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS,
                                                        NVS_DEFAULT_PART_NAME);
    const std::unique_ptr<uint8_t[]> page(new (std::nothrow) uint8_t[nvs_raw::kPage]);
    const bool found = p && page && nvs_raw::find_u64(
        [](void* ctx, size_t off, void* dst, size_t n) {
            return esp_partition_read(static_cast<const esp_partition_t*>(ctx), off, dst, n) == ESP_OK;
        },
        const_cast<void*>(static_cast<const void*>(p)), p->size, page.get(), kPinNs, kPinKey, &pin);
    ESP_LOGW(TAG, "NVS is not mounted: coordinator address %s in its partition", found ? "read" : "NOT found");
    return found ? pin : 0;
}

static void coordinator_address_apply() {
    const uint64_t pinned = esp_zigbee_backend_coordinator_pin();
    if (pinned) {
        ezb_extaddr_t a{};
        a.u64 = pinned;
        ezb_nwk_set_extended_address(&a);
    }
    ezb_extaddr_t cur{};
    ezb_nwk_get_extended_address(&cur);
    s_coord_ieee.store(cur.u64);
    ESP_LOGI(TAG, "coordinator ieee %016llx (%s)", (unsigned long long)cur.u64,
             pinned ? "pinned" : "radio MAC");
}

// Once a network runs (formed or resumed): pin its address if none is yet.
static void coordinator_address_remember() {
    ezb_extaddr_t cur{};
    ezb_nwk_get_extended_address(&cur);
    s_coord_ieee.store(cur.u64);
    nvs_handle_t h;
    if (nvs_open(kPinNs, NVS_READWRITE, &h) != ESP_OK) return;
    uint64_t v = 0;
    if (nvs_get_u64(h, kPinKey, &v) != ESP_OK) {
        if (nvs_set_u64(h, kPinKey, cur.u64) == ESP_OK) nvs_commit(h);
    }
    nvs_close(h);
}

// A network restored from a full backup (research 2026-11-18 C1) sends above this NWK frame counter. Raised on the
// stack's task or under the SDK lock once the network runs (this lib's setter only stores the value, in any state);
// a counter already past it stays.
static std::atomic<uint32_t> s_min_nwk_fc{0};

static void nwk_frame_counter_raise() {
    const uint32_t min = s_min_nwk_fc.load();
    const uint32_t cur = ezb_nwk_get_frame_counter();
    if (min == 0 || cur >= min) return;
    ezb_nwk_set_frame_counter(min);
    ESP_LOGW(TAG, "NWK frame counter %lu -> %lu (network restored from a backup)", (unsigned long)cur,
             (unsigned long)min);
}

void esp_zigbee_backend_set_min_nwk_frame_counter(uint32_t min) { s_min_nwk_fc.store(min); }

uint32_t esp_zigbee_backend_nwk_frame_counter(void) {
    if (!s_running) return 0;
    zb_lock::Guard g;
    return g ? ezb_nwk_get_frame_counter() : 0;
}

uint16_t esp_zigbee_backend_pan_id(void) {
    if (!s_running) return 0;
    zb_lock::Guard g;
    return g && zb_network_ready() ? ezb_nwk_get_panid() : 0;
}

bool esp_zigbee_backend_network_params(zbstage::Stage* out, uint32_t* nwk_fc) {
    if (!out || !nwk_fc || !s_running) return false;
    zb_lock::Guard g;
    if (!g || !zb_network_ready()) return false;
    ezb_extaddr_t a{};
    ezb_extpanid_t x{};
    ezb_nwk_get_extended_address(&a);
    ezb_nwk_get_extended_panid(&x);
    zbstage::Stage s{};
    s.coordinator_ieee = zbstage::eui64_from_le(a.u8);
    s.pan_id = ezb_nwk_get_panid();
    s.ext_pan = zbstage::eui64_from_le(x.u8);
    s.channel = ezb_nwk_get_current_channel();
    const bool ok = ezb_secur_get_network_key(s.key) == EZB_ERR_NONE;
    if (ok) {
        *out = s;
        *nwk_fc = ezb_nwk_get_frame_counter();
    }
    zbstage::wipe(&s, sizeof s);
    return ok;
}

// Install codes (R7): the trust centre learns the code of a device that is not on the network yet, so its join is
// protected by it (esp-zigbee-lib 2.1.0 ezb_secur_ic_add; the string variants are gone). `code` is the key and its
// CRC as printed, 8/10/14/18 bytes (zb_install_code.h checked them). Whether the stack keeps the table across a
// restart is not confirmed: the caller adds the code shortly before the pairing. The code is never logged.
static_assert(zbic::kType48 == EZB_SECUR_IC_TYPE_48 && zbic::kType64 == EZB_SECUR_IC_TYPE_64 &&
              zbic::kType96 == EZB_SECUR_IC_TYPE_96 && zbic::kType128 == EZB_SECUR_IC_TYPE_128,
              "zbic::kType* must equal ezb_secur_ic_type_e");
InstallCodeAdd esp_zb_add_install_code(uint64_t ieee, const uint8_t* code, size_t len) {
    if (!code || !ieee) return InstallCodeAdd::FAILED;
    const uint8_t type = len == 8 ? zbic::kType48 : len == 10 ? zbic::kType64 : len == 14 ? zbic::kType96 :
                         len == 18 ? zbic::kType128 : 0xFF;
    if (type == 0xFF || !s_running) return InstallCodeAdd::FAILED;
    zb_lock::Guard g;
    if (!g) return InstallCodeAdd::BUSY;
    ezb_extaddr_t a{};
    a.u64 = ieee;
    const ezb_err_t r = ezb_secur_ic_add(&a, type, code);
    if (r != EZB_ERR_NONE) {
        ESP_LOGW(TAG, "install code for 0x%016llX refused by the stack (err %d)", (unsigned long long)ieee, (int)r);
        return InstallCodeAdd::FAILED;
    }
    return InstallCodeAdd::OK;
}

// ── Zigbee network reset (review 2026-10-24 PB-06) ──────────────────────
// Only on the owner's command (zigbee_force_recommission, below): every device
// is forgotten (pool, device store, shadow), and a mark in NVS asks the next
// boot to erase zb_storage (PAN, keys, child table) and the address pin before
// the stack starts, so it forms a new network with new keys. Settings, rules
// and sign-in stay. The mark is kept until the erase worked, so a power cut on
// the way finishes at the next boot.
static constexpr char kResetKey[] = "reset";

// Forget every device: pool, adapter caches, device store, shadow (state and
// options). Returns how many.
uint16_t esp_zigbee_backend_forget_all_devices(void) {
    uint16_t n = 0;
    for (; n <= ZAP_MAX_DEVICES; n++) {   // bound: a record that would not go
        uint64_t ieee = 0;
        zigbee_pool_lock();
        for (uint16_t i = 0; i < pool_count() && !ieee; i++)   // Hub I/O goes with its pin config, not here
            if (pool_all()[i].protocol != PROTO_LOCAL) ieee = pool_all()[i].ieee_addr;
        zigbee_pool_unlock();
        if (!ieee) break;
        zb_interview_forget(ieee);
        device_shadow_remove(ieee);
        // A tick off the CPU after every 16th, as the import's record loop: 200 flash deletes on one task would
        // starve the idle task into the task watchdog.
        if ((n + 1) % 16 == 0) vTaskDelay(1);
    }
    // These devices never went through device_cmd_remove, which drops a device's log of unhandled frames: clear the
    // logs (and the ring) once, so a device that joins again under the same IEEE does not inherit its old entries.
    zb_diag_reset();
    return n;
}

// At boot, after the pool restore and before zb_storage is opened.
static void network_reset_if_marked() {
    uint8_t mark = 0;
    nvs_handle_t h;
    if (nvs_open(kPinNs, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, kResetKey, &mark) != ESP_OK) mark = 0;
        nvs_close(h);
    }
    if (!mark) return;
    // The mark goes first: a mark that cannot be cleared must never erase the
    // network at every boot. A cut right after it loses the reset instead, and
    // the owner runs it again.
    esp_err_t e = nvs_open(kPinNs, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_erase_key(h, kResetKey);
        if (e == ESP_OK) e = nvs_commit(h);
        if (e != ESP_OK) nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "Zigbee network reset: cannot clear its mark (%s) -- nothing erased", esp_err_to_name(e));
        return;
    }
    // Normally no device is left: they were forgotten before the restart. One
    // that came back (a cut before that finished) was on the old network too.
    const uint16_t stale = esp_zigbee_backend_forget_all_devices();
    e = nvs_flash_erase_partition(CONFIG_ZHAC_ZB_STORAGE_PARTITION);
    if (e == ESP_OK && nvs_erase_key(h, kPinKey) == ESP_OK) nvs_commit(h);   // new network, radio's address
    nvs_close(h);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "Zigbee network reset: erasing '%s' failed (%s) -- the old network stays; "
                      "run the reset again", CONFIG_ZHAC_ZB_STORAGE_PARTITION, esp_err_to_name(e));
        return;
    }
    ESP_LOGW(TAG, "Zigbee network reset: the old network is erased (%u stale device record(s) "
                  "dropped) -- a new one is formed now", (unsigned)stale);
}

// ── Network import (R2) ──────────────────────────────────────────────────
// main/zb_import.cpp moves a Zigbee2MQTT / ZHA (or another ZHAC) network onto
// this hub: it replaces the device records with the imported ones, stages the
// network in NVS (zb_import_stage.h) with a mark written last, and restarts.
// This boot, before zb_storage is opened, erases the old network, pins the
// imported coordinator address and keeps the key, PAN, extended PAN and
// channel for the formation (import_params_apply, before the stack starts),
// which then sends above the old coordinator's NWK frame counter. As the reset
// above: the mark goes first, so a cut on the way loses the import instead of
// repeating it at every boot; the owner imports again (the records are the
// imported ones already) or restores the full backup the import asked for.
// The device records are kept: they are the new network's.
static zbstage::Stage s_import{};   // THE KEY: wiped once the stack has it
static bool s_import_pending = false;
// The imported network's frame counter target, kept after the stage goes: raised to at every boot, as a restored
// network's is (backup::boot_fc_target), since a restart before the stack saved a counter past it resumes below it.
static constexpr char kFcFloorKey[] = "min_fc";

// Out of line: zb_init runs on app_main's stack, and an inlined frame would stay
// there through esp_zigbee_init and the start (memory note: app_main stack).
__attribute__((noinline)) static void network_import_if_marked() {
    uint8_t mark = 0;
    uint32_t fc_floor = 0;
    bool stage = false;
    nvs_handle_t h;
    if (nvs_open(zbstage::kNs, NVS_READONLY, &h) == ESP_OK) {   // no namespace: never imported
        if (nvs_get_u8(h, zbstage::kMarkKey, &mark) != ESP_OK) mark = 0;
        if (nvs_get_u32(h, kFcFloorKey, &fc_floor) != ESP_OK) fc_floor = 0;
        size_t len = 0;
        stage = nvs_get_blob(h, zbstage::kStageKey, nullptr, &len) == ESP_OK;   // its size only: is there one
        nvs_close(h);
    }
    if (fc_floor > s_min_nwk_fc.load()) s_min_nwk_fc.store(fc_floor);
    esp_err_t e = ESP_OK;
    switch (zbstage::boot_step(mark != 0, stage)) {
    case zbstage::BootStep::Nothing: return;
    case zbstage::BootStep::DropStage:   // an apply cut between its stage and its mark: the key must not stay at rest
        e = nvs_open(zbstage::kNs, NVS_READWRITE, &h);
        if (e == ESP_OK) {
            e = nvs_erase_key(h, zbstage::kStageKey);
            if (e == ESP_OK) e = nvs_commit(h);
            nvs_close(h);
        }
        ESP_LOGW(TAG, "network import: a staged network without its mark (an import cut short) %s",
                 e == ESP_OK ? "-- dropped" : "could not be dropped");
        return;
    case zbstage::BootStep::Import: break;
    }
    e = nvs_open(zbstage::kNs, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_erase_key(h, zbstage::kMarkKey);
        if (e == ESP_OK) e = nvs_commit(h);
        if (e != ESP_OK) nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "network import: cannot clear its mark (%s) -- nothing changed", esp_err_to_name(e));
        return;
    }
    // Last, on every way out: the stage goes with its mark (from here on the key lives in zb_storage only).
    const auto drop_stage = [&h] {
        if (nvs_erase_key(h, zbstage::kStageKey) == ESP_OK) nvs_commit(h);
        nvs_close(h);
    };
    uint8_t blob[zbstage::kStageLen + 1];   // a byte more: a blob of another length is refused, not cut
    size_t len = sizeof blob;
    const bool staged = nvs_get_blob(h, zbstage::kStageKey, blob, &len) == ESP_OK &&
                        zbstage::decode_stage(blob, len, &s_import);
    zbstage::wipe(blob, sizeof blob);
    if (!staged) {
        drop_stage();
        ESP_LOGE(TAG, "network import: the staged network is missing or damaged -- the old network stays; "
                      "import again, or restore the full backup");
        return;
    }
    e = nvs_flash_erase_partition(CONFIG_ZHAC_ZB_STORAGE_PARTITION);
    if (e != ESP_OK) {
        zbstage::wipe(&s_import, sizeof s_import);
        drop_stage();
        ESP_LOGE(TAG, "network import: erasing '%s' failed (%s) -- the old network stays; import again",
                 CONFIG_ZHAC_ZB_STORAGE_PARTITION, esp_err_to_name(e));
        return;
    }
    // The devices know the coordinator by the old one's address: coordinator_address_apply() sets it from the pin.
    nvs_handle_t p;
    e = nvs_open(kPinNs, NVS_READWRITE, &p);
    if (e == ESP_OK) {
        e = nvs_set_u64(p, kPinKey, s_import.coordinator_ieee);
        if (e == ESP_OK) e = nvs_commit(p);
        nvs_close(p);
    }
    if (e != ESP_OK)
        ESP_LOGE(TAG, "network import: the coordinator address could not be pinned (%s) -- the network forms "
                      "under another one and the devices may not talk to it; import again", esp_err_to_name(e));
    esp_zigbee_backend_set_min_nwk_frame_counter(s_import.min_fc);
    if (nvs_set_u32(h, kFcFloorKey, s_import.min_fc) == ESP_OK) nvs_commit(h);
    s_import_pending = true;
    drop_stage();
    ESP_LOGW(TAG, "network import: the old network is erased -- forming the imported one now (pan 0x%04x, "
                  "channel %u, coordinator %016llx)", (unsigned)s_import.pan_id, (unsigned)s_import.channel,
             (unsigned long long)s_import.coordinator_ieee);
}

// After esp_zigbee_init, before the start: the formation takes the imported
// key, PAN id, extended PAN id and channel (the coordinator address comes from
// the pin). The secondary channel set is that one channel too: a formation
// that fails on it must not move to a channel where no device looks.
static void import_params_apply() {
    ezb_extpanid_t ext{};
    zbstage::eui64_to_le(s_import.ext_pan, ext.u8);
    const uint32_t mask = 1u << s_import.channel;   // 11..26: decode_stage checked it
    const ezb_err_t ek = ezb_secur_set_network_key(s_import.key);
    ezb_nwk_set_panid(s_import.pan_id);
    ezb_set_use_extended_panid(&ext);
    const ezb_err_t ep = ezb_bdb_set_primary_channel_set(mask);
    const ezb_err_t es = ezb_bdb_set_secondary_channel_set(mask);
    zbstage::wipe(&s_import, sizeof s_import);   // the stack holds the key now
    s_import_pending = false;
    if (ek != EZB_ERR_NONE || ep != EZB_ERR_NONE || es != EZB_ERR_NONE)
        ESP_LOGE(TAG, "network import: the stack refused the key (%d) or the channel (%d, %d) -- the network "
                      "formed now is not the imported one; import again", (int)ek, (int)ep, (int)es);
}

// zb_init gave up before the stack took the staged network (zb_storage, the boot guard, esp_zigbee_init): the key
// leaves RAM and the import is lost (its mark is gone, zb_storage erased). Once, and only when one was pending.
static void import_abandon() {
    if (!s_import_pending) return;
    zbstage::wipe(&s_import, sizeof s_import);
    s_import_pending = false;
    ESP_LOGE(TAG, "network import: the radio did not start -- the imported network is not formed; import again");
}

static bool has_server_cluster(const ZapDevice& d, uint16_t cluster) {
    for (uint8_t e = 0; e < d.endpoint_count && e < 8; e++)
        for (uint8_t c = 0; c < ZAP_CLUSTERS_PER_EP; c++)
            if (d.clusters[e][c] == cluster) return true;
    return false;
}

// One-time repair for hubs that ran a pinned network under the old getter
// (ZR-01): every matched device is configured again (binds to the right
// address; the stale ones are removed first, esp_zb_configure.cpp) and IAS
// devices get their CIE address rewritten at their next frame. Runs before
// the stack starts, after the pool restore.
static void coordinator_rebind_once() {
    ezb_extaddr_t mac{};
    ezb_plat_radio_get_macaddr(mac.u8);
    const uint64_t coord = s_coord_ieee.load();
    if (mac.u64 == 0 || coord == 0) {                     // not known yet: next boot
        ESP_LOGW(TAG, "coordinator address check skipped: radio or network address not known yet");
        return;
    }
    if (mac.u64 != coord) s_stale_bind_target.store(mac.u64);
    // Nothing bound to the radio address, or nothing to repair it in (the
    // store shut: next boot), or done already.
    if (mac.u64 == coord || !zap_store_is_ready() || zap_store_flag_get(kRepairFlag)) return;

    // Boot-time pass, run once: its scratch lives on the heap for the call instead of 2 KB of internal .bss for
    // the whole run (research 2026-11-18 A8). Nothing is marked yet, so a failed allocation just waits a boot.
    struct Scratch { uint64_t marked[ZAP_MAX_DEVICES]; ZapDevice snap; };
    const std::unique_ptr<Scratch> scratch(new (std::nothrow) Scratch);
    if (!scratch) {
        ESP_LOGW(TAG, "coordinator address check: no memory -- next boot tries again");
        return;
    }
    uint64_t* const marked = scratch->marked;
    uint16_t n = 0;
    zigbee_pool_lock();
    ZapDevice* all = pool_all();
    for (uint16_t i = 0; i < pool_count() && n < ZAP_MAX_DEVICES; i++) {
        ZapDevice& d = all[i];
        if (zap_dev_is_removed(&d) || d.protocol == PROTO_LOCAL ||   // Hub I/O: no binds
            d.support_state != static_cast<uint8_t>(SupportState::MATCHED)) continue;
        d.configure_state    = static_cast<uint8_t>(ConfigureState::PENDING);
        d.configure_attempts = 0;
        d.flags |= ZAP_DEV_FIX_BINDS;
        if (has_server_cluster(d, 0x0500)) d.flags |= ZAP_DEV_FIX_CIE;
        marked[n++] = d.ieee_addr;
    }
    zigbee_pool_unlock();
    // Saved directly, not through the 64-slot dirty table (more devices would
    // overflow it into immediate saves with extra copies on this stack).
    ZapDevice& snap = scratch->snap;
    bool saved = true;
    for (uint16_t i = 0; i < n; i++)
        if (zigbee_pool_snapshot(marked[i], &snap)) saved = zap_store_save_device(&snap) && saved;
    // The mark only after every device's flags are stored: else the next boot repeats this.
    if (saved) zap_store_flag_set(kRepairFlag);
    ESP_LOGW(TAG, "coordinator address %016llx differs from the radio's %016llx: %u device(s) "
                  "will be configured again as they next talk (binds made to the radio address "
                  "are removed, IAS sensors re-enrolled)%s",
             (unsigned long long)coord, (unsigned long long)mac.u64, (unsigned)n,
             saved ? "" : " -- some could not be saved, repeated next boot");
}

uint64_t esp_zb_stale_bind_target() { return s_stale_bind_target.load(); }

// The parts of that repair that need the device awake, as it is now (a frame
// just came from it). FIX_CIE: write IAS_CIE_Address, then an unsolicited
// enroll response, to every IAS zone endpoint, as zigbee-herdsman does at
// interview (also set by the interview for a zone that did not end enrolled,
// for a device with no identity yet, and on a rejoin after a leave, C11).
// FIX_BINDS ends once configure has run (the stale binds go in cfg_bind). Runs
// on the stack task: the sends never wait, and `dev` (the caller's copy) is
// reused for the save, because this frame path has little stack to spare
// (review ZR-04).
static void coordinator_repair_on_frame(uint64_t ieee, uint16_t nwk, ZapDevice& dev) {
    uint8_t clear = 0;
    if (dev.flags & ZAP_DEV_FIX_CIE) {
        const uint64_t coord = s_coord_ieee.load();
        const zhc_ias::Repair r = zhc_ias::repair_cie(dev,
            [&](uint8_t ep) {
                uint8_t f[16];
                const size_t n = coord ? zhc_zcl::write_cie_address(f, sizeof(f), zcl_seq_next(), coord) : 0;
                return n && esp_zb_af_send(nwk, ep, 0x0500, f, n);
            },
            [&](uint8_t ep) {
                uint8_t f[8];
                const size_t n = zhc_zcl::zone_enroll_response(f, sizeof(f), zcl_seq_next(), zhc_zcl::kIasZoneId);
                return n && esp_zb_af_send(nwk, ep, 0x0500, f, n);
            });
        if (r != zhc_ias::Repair::Retry) clear |= ZAP_DEV_FIX_CIE;   // done, or no IAS endpoint after all
        if (r == zhc_ias::Repair::Done)
            ESP_LOGI(TAG, "%016llx: IAS CIE address set to %016llx on every zone", (unsigned long long)ieee,
                     (unsigned long long)coord);
    }
    if ((dev.flags & ZAP_DEV_FIX_BINDS) &&
        dev.configure_state == static_cast<uint8_t>(ConfigureState::DONE)) clear |= ZAP_DEV_FIX_BINDS;
    if (!clear) return;
    zigbee_pool_with_device(ieee, [](ZapDevice* d, void* c) {
        d->flags &= static_cast<uint8_t>(~*static_cast<const uint8_t*>(c));
    }, &clear);
    dev.flags &= static_cast<uint8_t>(~clear);
    zap_store_mark_dirty(&dev, ZAP_PERSIST_HIGH);   // flushed within 5 s: the dirty table never fills
}

// ── Boot guard: a radio that kills the chip must not kill the hub ─────────
//
// With no radio firmware on the C6 (a new Guition board ships it with
// ESP-Hosted, not ot_rcp) or a mismatched one, OpenThread's spinel driver
// ends the RCP handshake in DieNow() -> abort(), either inside
// esp_zigbee_init() or a little later from the Zigbee task. Unguarded that is
// a boot loop, and the web UI never stays up long enough to say why.
//
// The guard (esp_zb_boot_guard.h, no-init RAM) is armed just before radio
// init and disarmed when the stack reports a network. Three crashes in a row
// while armed make the next boot run without the radio, keeping the device
// pool and UI up and saying so in status; whenever the radio is down, the hub
// restarts later to try again (review 2026-10-24 ZR-05 / PB-03: one crash in
// the first 30 s, often not the radio's, used to leave it radio-less until
// someone reset it).
static __NOINIT_ATTR BootGuard s_guard;
static const char*             s_last_error = nullptr;

static BootGuard::Reset reset_kind() {
    switch (esp_reset_reason()) {
    case ESP_RST_PANIC: case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT:
        return BootGuard::Reset::CRASH;
    case ESP_RST_SW:
        return BootGuard::Reset::RESTART;
    default:
        return BootGuard::Reset::OTHER;
    }
}

// The radio is down for this boot: restart later and try again (10 min, 1 h,
// then every 6 h), so neither a passing fault nor a board without radio
// firmware needs a person -- and the latter does not reboot all day.
static void schedule_radio_retry() {
    static esp_timer_handle_t timer = nullptr;
    esp_timer_create_args_t args{};
    args.callback = [](void*) {
        s_guard.retrying();
        ESP_LOGW(TAG, "restarting to try the radio again");
        esp_restart();   // the stores flush in their shutdown handlers
    };
    args.name = "zb_retry";
    if (!timer && esp_timer_create(&args, &timer) != ESP_OK) return;
    const uint32_t s = s_guard.next_retry_s();
    if (esp_timer_start_once(timer, static_cast<uint64_t>(s) * 1000000ULL) == ESP_OK)
        ESP_LOGW(TAG, "radio down -- the hub restarts in %u min to try it again", (unsigned)(s / 60));
}

// ── Stack lifecycle signals ──────────────────────────────────────────────
//
// This handler is not optional decoration -- it DRIVES commissioning.
// esp_zigbee_start(true) runs BDB *initialisation* only: the stack reads the
// dataset, decides whether a network already exists, and then raises a signal
// asking the application what to do. If nobody answers, the coordinator sits
// there forever with no PAN, and ezb_bdb_open_network() fails with no log of
// its own -- which is exactly how this surfaced: REST returned
// "500 permit_join failed" while the boot log looked perfectly healthy.

// BDB completion signals carry a status; only SUCCESS means there is a
// network. Formation or a resume that failed used to count as formed, and the
// readiness fast path then skipped the PAN check (review F12).
static bool bdb_signal_ok(const ezb_app_signal_t* sig, const char* what) {
    const auto* p = static_cast<const ezb_bdb_signal_simple_params_t*>(ezb_app_signal_get_params(sig));
    if (p && p->status == EZB_BDB_STATUS_SUCCESS) return true;
    ESP_LOGE(TAG, "%s failed: bdb status %u", what, p ? (unsigned)p->status : 0xFFu);
    return false;
}

static bool on_app_signal(const ezb_app_signal_t* app_signal) {
    if (!app_signal) return false;
    const ezb_app_signal_type_t sig = ezb_app_signal_get_type(app_signal);

    switch (sig) {
    case EZB_BDB_SIGNAL_DEVICE_FIRST_START: {
        // Empty dataset -- form a new PAN. First boot after a flash erase.
        ESP_LOGI(TAG, "no network in dataset -- forming");
        const ezb_err_t e =
            ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_FORMATION);
        if (e != 0) {
            ESP_LOGE(TAG, "formation start failed (%d), bdb status %u",
                     (int)e, (unsigned)ezb_bdb_get_commissioning_status());
        }
        return true;
    }

    case EZB_BDB_SIGNAL_DEVICE_REBOOT:
        // Dataset already held a network and the stack came back up on it.
        // No formation needed; joined devices keep their addresses.
        if (!bdb_signal_ok(app_signal, "resuming the network")) return true;
        s_formed = true;
        s_guard.network_up();   // the radio started: later crashes are not its
        coordinator_address_remember();
        nwk_frame_counter_raise();
        ESP_LOGI(TAG, "resumed network: pan 0x%04x channel %u",
                 (unsigned)ezb_nwk_get_panid(),
                 (unsigned)ezb_nwk_get_current_channel());
        return true;

    case EZB_BDB_SIGNAL_FORMATION:
        if (!bdb_signal_ok(app_signal, "network formation")) return true;
        s_formed = true;
        s_guard.network_up();
        coordinator_address_remember();
        // An imported network (R2) is formed, not resumed: its devices dropped
        // every frame below the old coordinator's counter. zb_init raises it
        // too, but only when the PAN came within its wait.
        nwk_frame_counter_raise();
        spawn_group_join_task();   // first formation of this network
        ESP_LOGI(TAG, "network formed: pan 0x%04x channel %u",
                 (unsigned)ezb_nwk_get_panid(),
                 (unsigned)ezb_nwk_get_current_channel());
        return true;

    case EZB_ZDO_SIGNAL_DEVICE_ANNCE: {
        // A device joined (or a known one rejoined) and announced itself.
        // Queue it; the interview task owns everything after this point.
        const auto* p = static_cast<const ezb_zdo_signal_device_annce_params_t*>(
            ezb_app_signal_get_params(app_signal));
        if (p) {
            ESP_LOGI(TAG, "device announce: nwk 0x%04x ieee %016llx caps 0x%02x",
                     (unsigned)p->short_addr,
                     (unsigned long long)p->device_addr.u64,
                     (unsigned)p->capability);
            zb_interview_on_announce(p->device_addr.u64, p->short_addr);
        }
        return true;
    }

    // The trust centre's own word that a device joined (review ZR-02): an
    // announce from an IEEE the pool lacks is admitted only after one of
    // these, or while permit-join is open. Observed, not consumed.
    case EZB_ZDO_SIGNAL_DEVICE_AUTHORIZED: {
        const auto* p = static_cast<const ezb_zdo_signal_device_authorized_params_t*>(
            ezb_app_signal_get_params(app_signal));
        if (p) {
            ESP_LOGI(TAG, "device authorized: ieee %016llx nwk 0x%04x type %u status %u",
                     (unsigned long long)p->device_addr.u64, (unsigned)p->short_addr,
                     (unsigned)p->type, (unsigned)p->status);
            if (p->status == EZB_ZDO_AUTH_STATUS_SUCCESS) zb_interview_on_authorised(p->device_addr.u64);
        }
        return false;
    }

    case EZB_ZDO_SIGNAL_DEVICE_UPDATE: {
        const auto* p = static_cast<const ezb_zdo_signal_device_update_params_t*>(
            ezb_app_signal_get_params(app_signal));
        if (p) {
            ESP_LOGI(TAG, "device update: ieee %016llx nwk 0x%04x status %u tc_action %u",
                     (unsigned long long)p->device_addr.u64, (unsigned)p->short_addr,
                     (unsigned)p->status, (unsigned)p->tc_action);
            if (p->tc_action == EZB_ZDO_TC_ACTION_ACCEPT && p->status != EZB_ZDO_UPDDEV_DEVICE_LEFT)
                zb_interview_on_authorised(p->device_addr.u64);
        }
        return false;
    }

    case EZB_NWK_SIGNAL_PERMIT_JOIN_STATUS: {
        const auto* p = static_cast<const ezb_nwk_signal_permit_join_status_params_t*>(
            ezb_app_signal_get_params(app_signal));
        if (p) zb_interview_on_permit_join(p->duration);
        return false;
    }

    case EZB_ZDO_SIGNAL_LEAVE: {
        // This coordinator left the network. The payload is only the leave
        // type -- reading it as a LEAVE_INDICATION took unrelated bytes for a
        // device to remove (review F11). There is no PAN now: readiness must
        // say so (permit join, OTA health) instead of trusting s_formed.
        const auto* p = static_cast<const ezb_zdo_signal_leave_params_t*>(
            ezb_app_signal_get_params(app_signal));
        s_formed = false;
        ESP_LOGE(TAG, "the coordinator left the network (leave type %u)", p ? (unsigned)p->leave_type : 0xFFu);
        return true;
    }

    case EZB_ZDO_SIGNAL_LEAVE_INDICATION: {
        // A child or neighbour announced that it left.
        const auto* p = static_cast<const ezb_zdo_signal_leave_indication_params_t*>(
            ezb_app_signal_get_params(app_signal));
        if (p) {
            ESP_LOGI(TAG, "leave: nwk 0x%04x ieee %016llx type %u",
                     (unsigned)p->short_addr,
                     (unsigned long long)p->device_addr.u64,
                     (unsigned)p->leave_type);
            zb_interview_on_leave(p->device_addr.u64);
        }
        return true;
    }

    default:
        // INFO, not DEBUG: this is the only evidence that signals are being
        // delivered at all, and ESP_LOGD is compiled out at the default
        // CONFIG_LOG_MAXIMUM_LEVEL=INFO -- so a DEBUG line here is invisible
        // exactly when it matters.
        ESP_LOGI(TAG, "signal %s (0x%04x)", ezb_app_signal_to_string(sig),
                 (unsigned)sig);
        return false;
    }
}

// ── Heartbeat (review 2026-10-24 PB-05) ──────────────────────────────────
// A stamp taken ON the Zigbee task every second, for main/'s supervisor: a
// 1 s esp_timer posts it to the stack's task queue, and a mainloop that is
// stuck never runs it, so the stamp stops. At most one stamp is in the queue.
// esp_zigbee_task_queue_post waits (10 ticks) only when its 8-slot queue is
// full; with one stamp in flight and esp_zigbee_stop its only other user, it
// never is, so the esp_timer task is not held up.
static std::atomic<int64_t> s_hb_us{0};
static std::atomic<bool>    s_hb_pending{false};
static esp_timer_handle_t   s_hb_timer = nullptr;

// How close TaskZigbee came to the end of its stack, where every frame is
// decoded (review ZR-04): checked once a minute from the stamp, which runs on
// that task, and logged at each new low (in 256-byte steps, so a few lines a
// boot; /api/diagnostics names the worst task too).
static void stack_note(int64_t now) {
    static int64_t  s_next_us = 0;
    static uint32_t s_low     = UINT32_MAX;
    if (now < s_next_us) return;
    s_next_us = now + 60 * 1000000LL;
    const uint32_t free_b = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t));
    if (free_b + 256 > s_low) return;
    s_low = free_b;
    if (free_b < 2048)
        ESP_LOGW(TAG, "TaskZigbee stack: %u of %u bytes never used", (unsigned)free_b,
                 (unsigned)zhac::stack::kEspZigbee);
    else
        ESP_LOGI(TAG, "TaskZigbee stack: %u of %u bytes never used", (unsigned)free_b,
                 (unsigned)zhac::stack::kEspZigbee);
}

static void hb_stamp(void*) {
    const int64_t now = esp_timer_get_time();
    s_hb_us.store(now);
    s_hb_pending.store(false);
    stack_note(now);
    if (s_formed) esp_zb_linkstat_poll(now);   // every 30 s: the stack's neighbour, routing and route-record tables (R8); not before a PAN exists
}

static void hb_tick(void*) {
    if (s_hb_pending.exchange(true)) return;   // the last stamp has not run yet
    if (esp_zigbee_task_queue_post(hb_stamp, nullptr) != ESP_OK) s_hb_pending.store(false);
}

static void heartbeat_start() {
    esp_timer_create_args_t args{};
    args.callback = hb_tick;
    args.name     = "zb_heartbeat";
    if (!s_hb_timer && esp_timer_create(&args, &s_hb_timer) != ESP_OK) {
        ESP_LOGW(TAG, "heartbeat timer create failed -- the stack is not watched");
        return;
    }
    esp_timer_start_periodic(s_hb_timer, 1000000);
}

int64_t esp_zigbee_backend_heartbeat_us(void) { return s_hb_us.load(); }

// ── The Zigbee task ──────────────────────────────────────────────────────
// esp_zigbee_launch_mainloop() does not return; it needs its own task.
static void task_zigbee(void*) {
    const int64_t started_us = esp_timer_get_time();
    // Callbacks run on this task with the SDK lock held by the mainloop;
    // zb_lock::Guard is a no-op here (see esp_zb_lock.h).
    zb_lock::set_stack_task(xTaskGetCurrentTaskHandle());
    ESP_LOGI(TAG, "stack mainloop starting");

    // Does not return in normal operation.
    const esp_err_t err = esp_zigbee_launch_mainloop();

    // Getting here means the radio is gone: no joins, no reports, no commands.
    // Nothing in the stack recovers from this by itself, and leaving the
    // firmware "up" with a dead radio is the worst outcome -- REST answers,
    // the SPA renders, and every device silently stops working.
    s_running = false;
    s_formed  = false;
    if (s_hb_timer) esp_timer_stop(s_hb_timer);
    s_hb_us.store(0);   // no stack left to watch
    const int64_t uptime_s = (esp_timer_get_time() - started_us) / 1000000;
    ESP_LOGE(TAG, "stack mainloop EXITED after %llds: %s -- radio is down",
             (long long)uptime_s, esp_err_to_name(err));

    // Reboot to recover, but only if the stack had actually been running for a
    // while. A stack that dies within the first minute would otherwise turn
    // every boot into a reset loop, which is strictly worse than staying up
    // with is_running() == false: that at least leaves REST reachable to say
    // so, and leaves the console usable to diagnose it.
    if (uptime_s >= kMainloopRebootMinUptimeS) {
        ESP_LOGE(TAG, "restarting to recover the radio");
        vTaskDelay(pdMS_TO_TICKS(1000));   // let the log drain
        esp_restart();
    }
    ESP_LOGE(TAG, "died %llds into the run (< %ds) -- NOT restarting now, to avoid "
                  "a boot loop. /api/status reports the radio as down.",
             (long long)uptime_s, kMainloopRebootMinUptimeS);
    s_guard.disarm();
    schedule_radio_retry();   // later, with the boot guard's backoff (PB-03)
    vTaskDelete(nullptr);   // PSRAM-stack task (zhac_task_create): the stack is not
                            // reclaimed on this dead-radio endpoint, and need not be
}

const char* esp_zigbee_backend_last_error(void) { return s_last_error; }

// ── DeviceBackend implementation ─────────────────────────────────────────

static bool zb_init() {
    // The device pool is normally brought up by zigbee_mgr_init(), which is
    // ZNP-bound and therefore not compiled into this SKU. Nothing else calls
    // these, so without them pool_add() would write through a null pool and
    // every join would be lost. Order matters: init (allocates in PSRAM) ->
    // snapshot cb (so deferred flushes can read live state) -> restore.
    zigbee_pool_init();
    zap_store_set_snapshot_cb(zigbee_pool_snapshot);

    // Install the decode -> device_shadow sink. Normally done by
    // zigbee_mgr_init(), which is ZNP-bound and not compiled here. Must happen
    // BEFORE the radio starts: zhac_adapter_try_decode() drops every key it
    // decodes if no sink is registered, so any frame arriving in the gap is
    // logged as "matched" and then silently lost.
    zhc_shadow_bridge_register();
    const uint16_t restored = zigbee_pool_restore_persisted();
    if (restored) {
        ESP_LOGI(TAG, "restored %u device(s) from NVS", (unsigned)restored);
    }

    // After the pool restore, so a radio-less boot still lists the devices.
    //
    // The dataset partition must be an initialised NVS partition BEFORE
    // esp_zigbee_init: ezb_plat_datasets_init calls nvs_open_from_partition()
    // and abort()s on failure. Note esp-zigbee-lib v2.x uses NVS here, unlike
    // v1.x (and IDF's bundled examples) which used a FAT partition.
    //
    // Never erased here (review 2026-10-24 PB-01): it holds the network --
    // PAN, keys, the coordinator's child table -- and wiping it on an init
    // error formed a new network at autostart, orphaning every paired device.
    // An unreadable dataset keeps the radio down and says so instead. Only
    // the owner's network reset erases it, just below (PB-06), and the network
    // import (R2) replaces it.
    network_reset_if_marked();
    network_import_if_marked();
    const esp_err_t nerr = nvs_flash_init_partition(CONFIG_ZHAC_ZB_STORAGE_PARTITION);
    if (nerr != ESP_OK) {
        s_last_error = "zb_storage_error";
        ESP_LOGE(TAG, "zigbee storage partition '%s' unavailable: %s -- radio down, the network "
                      "data is kept (not erased)",
                 CONFIG_ZHAC_ZB_STORAGE_PARTITION, esp_err_to_name(nerr));
        import_abandon();
        return false;
    }

    if (s_guard.on_boot(reset_kind())) {
        s_last_error = "radio_crashed";
        ESP_LOGE(TAG, "the last %u boots died while starting the radio -- running "
                      "WITHOUT Zigbee this boot. On the P4 board this usually means "
                      "the ESP32-C6 has no ot_rcp firmware.", (unsigned)BootGuard::kTrips);
        schedule_radio_retry();
        import_abandon();
        return false;
    }
    s_guard.arm();

    esp_zigbee_config_t cfg{};
    cfg.device_config.device_type         = EZB_NWK_DEVICE_TYPE_COORDINATOR;
    cfg.device_config.install_code_policy = false;
    cfg.device_config.zczr_config.max_children = CONFIG_ZHAC_ZB_MAX_CHILDREN;
    cfg.platform_config.storage_partition_name = CONFIG_ZHAC_ZB_STORAGE_PARTITION;

#if CONFIG_ZB_RADIO_NATIVE
    cfg.platform_config.radio_config.radio_mode = ESP_ZIGBEE_RADIO_MODE_NATIVE;
    ESP_LOGI(TAG, "radio: native 802.15.4");
#else
    cfg.platform_config.radio_config.radio_mode = ESP_ZIGBEE_RADIO_MODE_UART_RCP;
    auto& u = cfg.platform_config.radio_config.radio_uart_config;
    u.port   = static_cast<uart_port_t>(CONFIG_ZHAC_RCP_UART_PORT);
    u.rx_pin = static_cast<gpio_num_t>(CONFIG_ZHAC_RCP_UART_RX_GPIO);
    u.tx_pin = static_cast<gpio_num_t>(CONFIG_ZHAC_RCP_UART_TX_GPIO);
    u.uart_config.baud_rate = 460800;
    u.uart_config.data_bits = UART_DATA_8_BITS;
    u.uart_config.parity    = UART_PARITY_DISABLE;
    u.uart_config.stop_bits = UART_STOP_BITS_1;
    u.uart_config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    u.uart_config.rx_flow_ctrl_thresh = 0;
    u.uart_config.source_clk = UART_SCLK_DEFAULT;
    ESP_LOGI(TAG, "radio: RCP over UART%d (tx=%d rx=%d @460800)",
             CONFIG_ZHAC_RCP_UART_PORT, CONFIG_ZHAC_RCP_UART_TX_GPIO,
             CONFIG_ZHAC_RCP_UART_RX_GPIO);
#if CONFIG_ZHAC_RCP_RESET_GPIO >= 0
    // A wedged C6 survived every P4 restart: its EN line was never driven, so
    // after the radio guard's three trips the hub ran without Zigbee until
    // someone cut the power (research 2026-11-18 A6). Hold EN low for 10 ms,
    // release it (open drain: the board's pull-up, which kept the C6 running
    // while this pin floated, takes it high) and let ot_rcp boot.
    {
        const auto en = static_cast<gpio_num_t>(CONFIG_ZHAC_RCP_RESET_GPIO);
        gpio_config_t io{};
        io.pin_bit_mask = 1ULL << CONFIG_ZHAC_RCP_RESET_GPIO;
        io.mode         = GPIO_MODE_OUTPUT_OD;
        if (gpio_set_level(en, 0) == ESP_OK && gpio_config(&io) == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
            gpio_set_level(en, 1);
            vTaskDelay(pdMS_TO_TICKS(300));
            ESP_LOGI(TAG, "radio: C6 reset through GPIO%d", CONFIG_ZHAC_RCP_RESET_GPIO);
        }
    }
#endif
#endif

    esp_err_t err = esp_zigbee_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_zigbee_init failed: %s", esp_err_to_name(err));
        s_last_error = "radio_init_failed";
        s_guard.disarm();   // a failure, not a crash
        schedule_radio_retry();
        import_abandon();
        return false;
    }

    // Hooks BEFORE start, so nothing is missed between start and registration.
    ezb_apsde_data_indication_handler_register(on_apsde_indication);
    ezb_apsde_data_confirm_handler_register(on_apsde_confirm);   // delivery (B1)
    esp_zb_ota_attach();   // the OTA server's progress (C2)
    const ezb_err_t sig_err = ezb_app_signal_add_handler(on_app_signal);
    if (sig_err != 0) {
        ESP_LOGE(TAG, "app signal handler registration FAILED (%d) -- "
                      "commissioning cannot be driven", (int)sig_err);
    }
    zhac_adapter_register_send(esp_zb_adapter_send);
    zhac_adapter_register_sleepy(esp_zb_is_sleepy);
    coordinator_address_apply();
    coordinator_rebind_once();
    register_coordinator_endpoint();
    if (s_import_pending) import_params_apply();   // the imported network's own channel (R2)
    else ezb_bdb_set_primary_channel_set(CONFIG_ZHAC_ZB_CHANNEL_MASK);

    // autostart=true: run the normal BDB startup. v2.x does NOT auto-run
    // initialisation otherwise, so a reboot would silently not rejoin.
    err = esp_zigbee_start(true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_zigbee_start failed: %s", esp_err_to_name(err));
        s_last_error = "radio_init_failed";
        s_guard.disarm();
        schedule_radio_retry();
        return false;
    }

    // Running before the task exists: the task (higher priority) can run
    // and, if the mainloop returns at once, clear s_running before this
    // function resumes -- setting it afterwards reported a radio with no live
    // task (review F12).
    s_running = true;
    if (zhac_task_create(task_zigbee, "TaskZigbee", zhac::stack::kEspZigbee,
                    nullptr, 5, nullptr) != pdPASS) {
        s_running = false;
        ESP_LOGE(TAG, "TaskZigbee create failed -- stack will not run");
        s_guard.disarm();
        schedule_radio_retry();
        return false;
    }
    heartbeat_start();   // the first stamp lands when the mainloop runs

    // Wait for autostart to produce a PAN, then form explicitly if it did not.
    //
    // esp_zigbee_start(true) is documented to run the whole startup procedure
    // "including formation", and on a fresh coordinator it should. It does not
    // here: the PAN id stays 0xffff and bdb commissioning status stays 0
    // indefinitely (observed over 38 s). No signal is emitted either -- not
    // FORMATION, not DEVICE_FIRST_START, not anything -- because signals are a
    // product of commissioning, and commissioning never began. So there is
    // nothing to wait for and nothing to notice the failure.
    //
    // Kicking NETWORK_FORMATION explicitly fixes it: the PAN appears in ~4 s
    // and the FORMATION signal then arrives normally (pan 0x27bf channel 12 on
    // the bench). The poll-then-kick shape keeps the fast path when a dataset
    // already holds a network, where autostart DOES rejoin on its own.
    for (int i = 0; i < 30 && !zb_network_ready(); i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!zb_network_ready()) {
        ESP_LOGW(TAG, "no PAN after autostart -- forming explicitly");
        int fe = -1;
        {
            zb_lock::Guard g;
            if (g) fe = static_cast<int>(
                ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_FORMATION));
        }
        if (fe != 0) {
            ESP_LOGE(TAG, "formation start failed (%d)", (int)fe);
        } else {
            for (int i = 0; i < 100 && !zb_network_ready(); i++) {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
        }
    } else {
        // Resume path: the dataset already held a PAN and the stack came back
        // up on it. Tempting to do nothing here -- the network exists and
        // frames flow -- but BDB itself never ran, and it refuses to act from
        // that state. ezb_bdb_open_network() returns 3 (EZB_ERR_INV_STATE), so
        // permit_join fails on every boot after the first with a network that
        // looks perfectly healthy.
        //
        // BDB INITIALIZATION is the spec's answer for "device restarted with
        // network parameters already in NVRAM"; it also raises DEVICE_REBOOT.
        int ie = -1;
        {
            zb_lock::Guard g;
            if (g) ie = static_cast<int>(
                ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_INITIALIZATION));
        }
        if (ie != 0) {
            ESP_LOGW(TAG, "bdb initialization failed (%d) -- permit_join may "
                          "refuse until the next reboot", (int)ie);
        }
    }

    // Only start join handling once there is a PAN to join. Configure
    // transports must be registered before any interview can finish, since
    // the interview calls zhac_adapter_configure() on success.
    esp_zb_configure_register();
    zb_interview_init();
    // Late-identity enrichment + deferred configure retries. Both are started
    // by zigbee_mgr_init() on the ZNP path; neither is optional for battery
    // devices, which routinely sleep through the interview's Basic read and
    // through the first configure attempt.
    zigbee_identity_init();
    zigbee_configure_init();

    {
        // Main task, mainloop already running: the getters need the SDK lock.
        zb_lock::Guard g;
        if (!g) {
            ESP_LOGW(TAG, "coordinator state unknown at init: SDK lock timeout");
        } else if (zb_network_ready()) {
            s_formed = true;
            s_guard.network_up();   // also when the signal never came
            nwk_frame_counter_raise();
            ESP_LOGI(TAG, "coordinator up: pan 0x%04x channel %u max_children=%d",
                     (unsigned)ezb_nwk_get_panid(),
                     (unsigned)ezb_nwk_get_current_channel(),
                     CONFIG_ZHAC_ZB_MAX_CHILDREN);
            spawn_group_join_task();
        } else {
            // Honest: the backend is registered and the stack runs, but joins
            // are impossible until a PAN exists. permit_join will say so too.
            ESP_LOGE(TAG, "coordinator has NO network (pan 0x%04x bdb %u) -- "
                          "joins will be refused",
                     (unsigned)ezb_nwk_get_panid(),
                     (unsigned)ezb_bdb_get_commissioning_status());
        }
    }
    return true;
}

static bool zb_is_running() { return s_running; }

// Is there actually a PAN?
//
// s_formed is set from on_app_signal, but that signal only ever fires once
// formation has been STARTED. On this lib build esp_zigbee_start(true) never
// starts it (see zb_init), so for the first ~5 s no signal exists to wait for
// and s_formed alone would leave permit_join refused forever. Asking the stack
// directly is the authoritative check; the signal is the fast path that keeps
// it cheap afterwards.
//
// 0x0000 and 0xffff are both "no network": 0xffff is the broadcast PAN id the
// stack holds before commissioning.
static bool zb_network_ready() {
    if (s_formed) return true;
    zb_lock::Guard g;
    if (!g) return false;
    const ezb_panid_t pan = ezb_nwk_get_panid();
    return pan != 0x0000 && pan != 0xffff;
}

bool esp_zigbee_backend_network_up(void) {
    return s_running && zb_network_ready();
}

static bool zb_start_discovery(uint8_t duration_s) {
    if (!s_running) {
        ESP_LOGW(TAG, "permit_join refused: stack not running");
        return false;
    }
    zb_lock::Guard g;
    if (!g) return false;
    if (!zb_network_ready()) {
        // Distinguishes "still forming" from a genuine stack error. Without
        // this the REST layer's flat 500 was the only symptom.
        ESP_LOGW(TAG, "permit_join refused: no network (pan 0x%04x ch %u bdb %u)",
                 (unsigned)ezb_nwk_get_panid(),
                 (unsigned)ezb_nwk_get_current_channel(),
                 (unsigned)ezb_bdb_get_commissioning_status());
        return false;
    }
    const ezb_err_t e = ezb_bdb_open_network(duration_s);
    if (e != 0) {
        ESP_LOGW(TAG, "open_network(%us) failed (%d)", (unsigned)duration_s, (int)e);
        return false;
    }
    zb_interview_on_permit_join(duration_s);   // new devices may join the pool now
    ESP_LOGI(TAG, "network open for %us", (unsigned)duration_s);
    return true;
}

static bool zb_stop_discovery() {
    if (!s_running) return false;
    zb_lock::Guard g;
    if (!g || !zb_network_ready()) return false;
    const ezb_err_t e = ezb_bdb_close_network();
    if (e != 0) {
        ESP_LOGW(TAG, "close_network failed (%d)", (int)e);
        return false;
    }
    zb_interview_on_permit_join(0);
    ESP_LOGI(TAG, "network closed");
    return true;
}

// Tell the device to leave, then forget it locally.
//
// The local removal is unconditional and does not wait for the ZDO response:
// the overwhelmingly common reason to remove a device is that it is already
// dead or out of range, and a UI delete that fails because the device cannot
// be reached is useless. z2m behaves the same way.
// ZDO Mgmt_Leave, same signature the sibling zigbee_mgr declares. device_cmd
// calls it for a soft remove (leave, keep the row); the backend's own
// remove_device below is the hard path (leave, then forget everything).
bool zigbee_leave_req(uint16_t nwk_addr, uint64_t ieee) {
    if (!s_running || !zb_network_ready() || !nwk_addr) return false;
    ezb_zdo_nwk_mgmt_leave_req_t req{};
    req.dst_nwk_addr = nwk_addr;
    req.field.device_addr.u64 = ieee;
    req.field.remove_children = false;   // reassign, do not orphan-purge
    req.field.rejoin          = false;
    zb_lock::Guard g;
    const int e = g ? static_cast<int>(ezb_zdo_nwk_mgmt_leave_req(&req)) : -1;
    if (e != 0) {
        ESP_LOGW(TAG, "leave req for %016llx failed (%d)", (unsigned long long)ieee, (int)e);
        return false;
    }
    return true;
}

static bool zb_backend_remove_device(uint64_t ieee) {
    ZapDevice snap{};
    if (zigbee_pool_snapshot(ieee, &snap)) {
        zigbee_leave_req(snap.nwk_addr, ieee);   // best effort; removed locally either way
    }
    return zb_interview_forget(ieee);
}

static bool zb_backend_interview(uint64_t ieee, uint16_t addr_hint) {
    if (!s_running) return false;
    // A device already in the pool goes through trigger (which reads its
    // current short address). An unknown IEEE with a usable hint is admitted
    // as a fresh join -- that is what the REST "add by address" path wants.
    if (zb_interview_trigger(ieee)) return true;
    if (addr_hint == 0) return false;
    zb_interview_enqueue(ieee, addr_hint, true);   // the owner's add by address: front, like Re-interview
    return true;
}

static bool zb_get_device_list(ZapDevice* out, uint16_t max, uint16_t* count_out) {
    if (!out || !count_out) return false;
    *count_out = 0;
    zigbee_pool_lock();
    const ZapDevice* all = pool_all();
    const uint16_t n = pool_count();
    uint16_t w = 0;
    for (uint16_t i = 0; i < n && w < max; i++) {
        if (all[i].ieee_addr) out[w++] = all[i];
    }
    zigbee_pool_unlock();
    *count_out = w;
    return true;
}

static bool zb_get_device(uint64_t ieee, ZapDevice* out) {
    return out && zigbee_pool_snapshot(ieee, out);
}

static bool zb_write_attr(uint64_t ieee, uint8_t ep, const char* key, int32_t val) {
    // The adapter owns encoding and calls zb_af_send once it has a frame, but
    // it needs the device's identity to choose a converter and its nwk address
    // to address the frame -- so read the pool first.
    ZapDevice dev{};
    if (!zigbee_pool_snapshot(ieee, &dev)) {
        ESP_LOGW(TAG, "write_attr: %016llx not in pool", (unsigned long long)ieee);
        return false;
    }
    const uint8_t dst_ep = ep ? ep : dev.endpoints[0];
    zhac_set_item_t it{};
    it.key = key;
    if (val >= 0) { it.kind = ZHAC_VAL_UINT; it.u = static_cast<uint64_t>(val); }
    else          { it.kind = ZHAC_VAL_INT;  it.i = val; }
    zhac_set_outcome_t out{};
    zhac_adapter_send_message(ieee, dev.model_id[0] ? dev.model_id : nullptr,
                              dev.manufacturer_name[0] ? dev.manufacturer_name : nullptr,
                              dev.nwk_addr, dst_ep, &it, 1,
                              ZHAC_TRANSITION_UNSET, &out);   // a raw write: no fade
    return out.status != ZHAC_SET_FAILED;
}

static DeviceBackend s_backend = {
    .protocol        = PROTO_ZIGBEE,
    .name            = "Zigbee",
    .init            = zb_init,
    // No poll: the stack owns TaskZigbee and its own transport threads.
    .poll            = nullptr,
    .is_running      = zb_is_running,
    .start_discovery = zb_start_discovery,
    .stop_discovery  = zb_stop_discovery,
    // remove / rename still need ZDO round-trips this backend does not issue
    // yet; nullptr stays honest for those.
    .interview       = zb_backend_interview,
    .write_attr      = zb_write_attr,
    .read_attr       = nullptr,
    .get_device_list = zb_get_device_list,
    .get_device      = zb_get_device,
    .remove_device   = zb_backend_remove_device,
    .rename_device   = nullptr,
};

bool esp_zigbee_backend_register(void) {
    if (!device_backend_register(&s_backend)) {
        ESP_LOGE(TAG, "device_backend_register failed");
        return false;
    }
    ESP_LOGI(TAG, "registered as DeviceBackend");
    return true;
}

// ── Radio entry points the control surface calls directly ────────────────
// These replace components/zigbee_mgr/radio_stubs.cpp, which is dropped from
// the build when CONFIG_ZHAC_ESP_ZIGBEE is set. Same signatures as the
// sibling zigbee_mgr declares in zigbee_mgr.h.
bool zigbee_permit_join(uint8_t duration_s) { return zb_start_discovery(duration_s); }

// The network's address, not the radio's factory one (ZR-01); 0 before the
// stack is up, which bind and enrol treat as "not yet".
uint64_t zigbee_mgr_coordinator_ieee() { return s_coord_ieee.load(); }

bool zigbee_zdo_bind(uint16_t src_nwk, uint64_t src_ieee, uint8_t src_ep,
                     uint16_t cluster, uint64_t dst_ieee, uint8_t dst_ep) {
    if (!s_running) return false;
    return esp_zb_zdo_bind(src_nwk, src_ieee, src_ep, cluster, dst_ieee, dst_ep,
                           /*unbind=*/false);
}
bool zigbee_zdo_unbind(uint16_t src_nwk, uint64_t src_ieee, uint8_t src_ep,
                       uint16_t cluster, uint64_t dst_ieee, uint8_t dst_ep) {
    if (!s_running) return false;
    return esp_zb_zdo_bind(src_nwk, src_ieee, src_ep, cluster, dst_ieee, dst_ep,
                           /*unbind=*/true);
}
bool zigbee_interview_trigger(uint64_t ieee) { return zb_interview_trigger(ieee); }

// The owner's Zigbee network reset (ws_bridge `zigbee.reset`, which restarts
// the hub after a true): mark the network for erasure at the next boot, then
// forget every device now (see network_reset_if_marked). False, with nothing
// changed, when the mark cannot be saved. Works on a boot without the radio
// too, which is how a hub with an unreadable zb_storage gets a new network.
bool zigbee_force_recommission() {
    nvs_handle_t h;
    esp_err_t e = nvs_open(kPinNs, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_u8(h, kResetKey, 1);
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "Zigbee network reset: cannot save the request (%s) -- nothing changed",
                 esp_err_to_name(e));
        return false;
    }
    const uint16_t n = esp_zigbee_backend_forget_all_devices();
    ESP_LOGW(TAG, "Zigbee network reset by the owner: %u device(s) forgotten; the network is "
                  "erased and a new one formed at the restart", (unsigned)n);
    return true;
}

#else   // !CONFIG_ZHAC_ESP_ZIGBEE

// Radio disabled at build time. The refusals for the six radio entry points
// come from components/zigbee_mgr/radio_stubs.cpp instead.
#include "esp_log.h"
bool esp_zigbee_backend_register(void) {
    ESP_LOGW("esp_zb", "built without CONFIG_ZHAC_ESP_ZIGBEE -- no radio backend");
    return false;
}
int64_t esp_zigbee_backend_heartbeat_us(void) { return 0; }   // no stack to watch
InstallCodeAdd esp_zb_add_install_code(uint64_t, const uint8_t*, size_t) { return InstallCodeAdd::FAILED; }   // no stack

#endif  // CONFIG_ZHAC_ESP_ZIGBEE
