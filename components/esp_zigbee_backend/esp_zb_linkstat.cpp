// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_linkstat -- the glue between the stack and zb_link_stats.h (R8), and the passive network map. See the header
// for the threads. This file reads tables and counts what the stack already reports; it sends nothing (a CTest greps
// it for the Zigbee request calls, so even a comment here must not name them).
//
// The table: ZAP_MAX_DEVICES entries (~45 KB) in PSRAM, made by the first poll with heap_caps_malloc, not as a static
// array: a PSRAM .bss needs XIP on the S31 (reference_psram_bss_xip_rule). It is too big for internal RAM, so when
// that allocation fails the statistics stay off (the poll retries every 30 s); nothing else depends on them.

#include "esp_zb_linkstat.h"

#include "sdkconfig.h"

#if CONFIG_ZHAC_ESP_ZIGBEE

#include "esp_zb_lock.h"
#include "esp_zb_lqi.h"
#include "esp_zb_netmap.h"
#include "esp_zb_netmap_json.h"
#include "esp_zb_netmap_passive.h"
#include "esp_zigbee_backend.h"   // wall clock, network_up

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ezbee/error.h"
#include "ezbee/nwk.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "zap_common.h"
#include "zigbee_pool.h"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <new>

namespace {

static_assert(zblink::kMaxRelays == EZB_NWK_MAX_SOURCE_ROUTE, "a route record holds this many relays");

using zblink::Entry;
using Tab = zblink::Table<ZAP_MAX_DEVICES>;

const char* TAG = "zb_linkstat";

constexpr int64_t kPollPeriodUs = 30LL * 1000 * 1000;   // D6
constexpr size_t  kChunk        = 16;                   // entries touched per critical section at the end of a poll

std::atomic<Tab*>     s_tab{nullptr};   // set once by the first poll, never freed
// The table's lock: a few stores in a hook, one entry copied out in a reader. ponytail: the entry lookup is a linear scan
// inside it, one PSRAM cache line per device heard (22 at home, 200 at the most: tens of microseconds); add an
// internal-RAM index of the IEEEs if that ever shows in the radio's timing.
portMUX_TYPE          s_mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<uint64_t> s_thr{zblink::pack(zblink::Thresholds{})};

uint32_t now_s() { return static_cast<uint32_t>(esp_timer_get_time() / 1000000); }

// The table, made on first need (a poll, or a pairing before the first poll) and never freed. Two tasks may race here:
// the loser's copy is dropped. nullptr = no PSRAM.
Tab* table_or_make() {
    Tab* t = s_tab.load(std::memory_order_acquire);
    if (t) return t;
    void* mem = heap_caps_calloc(1, sizeof(Tab), MALLOC_CAP_SPIRAM);   // zeroed: an Entry of zeros is a clean one
    if (!mem) return nullptr;
    Tab* fresh = new (mem) Tab();
    if (s_tab.compare_exchange_strong(t, fresh, std::memory_order_acq_rel, std::memory_order_acquire)) return fresh;
    heap_caps_free(mem);
    return t;
}

bool valid_ieee(uint64_t ieee) { return ieee != 0 && ieee != UINT64_MAX; }

// The device's entry, made when there is none, handed to `f(entry, now)` inside the critical section: only stores in
// there. No table yet (before the first poll), or ieee 0: nothing happens.
template <class F>
void touch(uint64_t ieee, F&& f) {
    Tab* t = s_tab.load(std::memory_order_acquire);
    if (!t || !ieee) return;
    const uint32_t now = now_s();
    taskENTER_CRITICAL(&s_mux);
    if (Entry* e = t->get(ieee, now)) f(*e, now);
    taskEXIT_CRITICAL(&s_mux);
}

// The stack's own address map; callers hold the SDK lock (the stack task does).
uint64_t ieee_of(uint16_t nwk) {
    ezb_extaddr_t x{};
    if (ezb_address_extended_by_short(nwk, &x) != EZB_ERR_NONE) return 0;
    return valid_ieee(x.u64) ? x.u64 : 0;
}

}  // namespace

// ---- The hooks (Zigbee task) ----------------------------------------------------------------------------------------

void esp_zb_linkstat_rx(uint64_t ieee, int8_t rssi) {
    if (rssi >= 0) return;
    touch(ieee, [rssi](Entry& e, uint32_t now) { zblink::note_rx(e, rssi, now); });
}

void esp_zb_linkstat_delivery(uint64_t ieee, bool ok) {
    touch(ieee, [ok](Entry& e, uint32_t now) { zblink::note_delivery(e, ok, now); });
}

void esp_zb_linkstat_rejoin(uint64_t ieee) {
    touch(ieee, [](Entry& e, uint32_t now) { zblink::note_rejoin(e, now); });
}

void esp_zb_linkstat_joined(uint64_t ieee) {
    if (!table_or_make()) return;
    touch(ieee, [](Entry& e, uint32_t now) { zblink::note_joined(e, now); });
}

// ---- The poll (Zigbee task, from the heartbeat) ---------------------------------------------------------------------

void esp_zb_linkstat_poll(int64_t now_us) {
    static int64_t s_next_us = 0;
    if (now_us < s_next_us) return;
    s_next_us = now_us + kPollPeriodUs;

    Tab* t = table_or_make();
    if (!t) {
        static bool s_warned = false;
        if (!s_warned) { s_warned = true; ESP_LOGW(TAG, "no PSRAM for the link statistics (%u B): off", unsigned(sizeof(Tab))); }
        return;
    }

    const uint8_t  round = t->begin_round();   // only this task touches the round counter
    const uint32_t now = static_cast<uint32_t>(now_us / 1000000);
    unsigned n_nb = 0, n_rt = 0, n_rec = 0;

    // The stack's tables are read in place, one entry at a time (this is the stack task: its lock is held already).
    {   // Neighbours: the devices the hub hears directly (its sleepy children included).
        ezb_nwk_info_iterator_t it = EZB_NWK_INFO_ITERATOR_INIT;
        ezb_nwk_neighbor_info_t nb{};
        while (ezb_nwk_get_next_neighbor(&it, &nb) == EZB_ERR_NONE) {
            ++n_nb;
            if (!valid_ieee(nb.ieee_addr.u64)) continue;
            taskENTER_CRITICAL(&s_mux);
            if (Entry* e = t->get(nb.ieee_addr.u64, now)) zblink::note_neighbor(*e, round);
            taskEXIT_CRITICAL(&s_mux);
        }
    }
    {   // Routing table: a different next hop than at the last poll is a route change (one per device per poll, counted
        // when the round ends: zblink::end_round). Only a live route counts.
        ezb_nwk_info_iterator_t it = EZB_NWK_INFO_ITERATOR_INIT;
        ezb_nwk_route_info_t r{};
        while (ezb_nwk_get_next_route(&it, &r) == EZB_ERR_NONE) {
            ++n_rt;
            if (unsigned(r.flags.status) != unsigned(EZB_NWK_ROUTE_STATE_ACTIVE)) continue;
            const uint64_t ieee = ieee_of(r.dest_addr);
            if (!ieee) continue;
            taskENTER_CRITICAL(&s_mux);
            if (Entry* e = t->get(ieee, now)) zblink::note_route(*e, r.next_hop_addr, r.dest_addr);
            taskEXIT_CRITICAL(&s_mux);
        }
    }
    {   // Route records: the relays the hub holds for a device, and the last of them is its last hop (a neighbour of the
        // hub keeps hop 0: zblink::note_record).
        ezb_nwk_info_iterator_t it = EZB_NWK_INFO_ITERATOR_INIT;
        ezb_nwk_route_record_info_t rec{};
        while (ezb_nwk_get_next_route_record(&it, &rec) == EZB_ERR_NONE) {
            ++n_rec;
            const uint64_t ieee = ieee_of(rec.dest_address);
            if (!ieee) continue;
            taskENTER_CRITICAL(&s_mux);
            if (Entry* e = t->get(ieee, now)) zblink::note_record(*e, round, rec.path, rec.relay_count);
            taskEXIT_CRITICAL(&s_mux);
        }
    }

    // The round ends: a path change is counted, and a device no table named is not a neighbour and its hop is unknown. In
    // chunks, so the interrupts are never off for more than a few stores' time.
    for (size_t i = 0; i < t->n; i += kChunk) {
        taskENTER_CRITICAL(&s_mux);
        for (size_t j = i; j < t->n && j < i + kChunk; ++j) zblink::end_round(t->e[j], round, now);
        taskEXIT_CRITICAL(&s_mux);
    }

    static unsigned s_last[3] = {UINT32_MAX, UINT32_MAX, UINT32_MAX};   // log on the first poll and on every change
    if (n_nb != s_last[0] || n_rt != s_last[1] || n_rec != s_last[2]) {
        s_last[0] = n_nb; s_last[1] = n_rt; s_last[2] = n_rec;
        ESP_LOGI(TAG, "linkstat: %u neighbours, %u routes, %u route records", n_nb, n_rt, n_rec);
    }
}

// ---- Readers (any task) ---------------------------------------------------------------------------------------------

bool esp_zb_linkstat_get(uint64_t ieee, LinkView* out) {
    Tab* t = s_tab.load(std::memory_order_acquire);
    if (!t || !ieee || !out) return false;
    Entry e{};   // a copy: the sums and the flags are worked out after the critical section
    bool found = false;
    taskENTER_CRITICAL(&s_mux);
    if (const Entry* p = t->find(ieee)) { e = *p; found = true; }
    taskEXIT_CRITICAL(&s_mux);
    if (!found) return false;
    const uint32_t now = now_s();
    out->have_rx    = e.have_rx;
    out->rssi       = e.rssi;
    out->rssi_avg   = e.rssi_avg;
    out->lqi        = e.have_rx ? zhc_zb::lqi_from_rssi(e.rssi) : uint8_t(0);
    out->heard_s    = e.have_rx ? zblink::age_s(now, e.rx_s) : 0;
    out->polled     = e.polled;
    out->direct     = e.direct;
    out->hop_known  = e.hop_known;
    out->last_hop   = e.last_hop;
    out->s          = zblink::sum24(e, now);
    out->flags      = zblink::flags(e, zblink::unpack(s_thr.load()), now);
    return true;
}

uint8_t esp_zb_linkstat_flags(uint64_t ieee) {
    LinkView v{};
    return esp_zb_linkstat_get(ieee, &v) ? v.flags : uint8_t(0);
}

void esp_zb_linkstat_set_thresholds(const zblink::Thresholds& t) {
    s_thr.store(zblink::pack(t));
}

// ---- The passive network map ----------------------------------------------------------------------------------------

using namespace zhc_zb::netmap;

namespace {

constexpr size_t kLocalMax = 128;   // hub neighbour-table rows read (as the scan)
constexpr size_t kHopMax   = 512;   // route-record edges kept
constexpr size_t kViaMax   = 256;   // routing-table rows kept (one per destination)

// Documents in PSRAM, as the scan's (esp_zb_netmap.cpp).
struct PsramAllocator : ArduinoJson::Allocator {
    void* allocate(size_t n) override { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }
    void deallocate(void* p) override { heap_caps_free(p); }
    void* reallocate(void* p, size_t n) override { return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM); }
};

// A node of a source route or a routing-table row, as the hub's address map names it (ieee 0 = it cannot). `type` is 1
// for a relay; a destination's is filled in from the pool after the SDK lock is released.
Neighbor chain_node(uint16_t nwk, uint8_t type) {
    Neighbor n{0, ieee_of(nwk), nwk, type, 3, 0, 0, true};
    return n;
}

}  // namespace

char* esp_zb_netmap_passive_json(size_t* len, bool* busy) {
    if (busy) *busy = false;
    auto* known = static_cast<Known*>(heap_caps_calloc(ZAP_MAX_DEVICES, sizeof(Known), MALLOC_CAP_SPIRAM));
    auto* local = static_cast<Neighbor*>(heap_caps_calloc(kLocalMax, sizeof(Neighbor), MALLOC_CAP_SPIRAM));
    auto* hops  = static_cast<Hop*>(heap_caps_calloc(kHopMax, sizeof(Hop), MALLOC_CAP_SPIRAM));
    auto* vias  = static_cast<Via*>(heap_caps_calloc(kViaMax, sizeof(Via), MALLOC_CAP_SPIRAM));
    void* wmem  = heap_caps_malloc(sizeof(Walk), MALLOC_CAP_SPIRAM);
    char* out = nullptr;
    if (known && local && hops && vias && wmem) {
        // The hub's devices: names, models, types (the pool lock, not nested in the SDK lock below).
        size_t n_known = 0;
        zigbee_pool_lock();
        const ZapDevice* all = pool_all();
        const uint16_t count = pool_count();
        for (uint16_t i = 0; i < count && n_known < ZAP_MAX_DEVICES; ++i) {
            const ZapDevice& d = all[i];
            if (zap_dev_is_removed(&d) || d.protocol != PROTO_ZIGBEE) continue;
            Known& k = known[n_known++];
            k.ieee = d.ieee_addr;
            k.nwk = d.nwk_addr;
            k.type = d.device_type;
            k.last_seen = d.last_seen;
            std::snprintf(k.name, sizeof(k.name), "%.*s", int(sizeof(k.name) - 1), d.friendly_name);
            std::snprintf(k.model, sizeof(k.model), "%.*s", int(sizeof(k.model) - 1), d.model_id);
        }
        zigbee_pool_unlock();

        // The stack's tables, in place, under its lock; no request goes out.
        ezb_extaddr_t me{};
        ezb_extpanid_t xpan{};
        size_t n_local = 0, n_hops = 0, n_vias = 0;
        bool got = false;
        {
            zb_lock::Guard g;
            got = static_cast<bool>(g);
            if (g) {
                ezb_nwk_get_extended_address(&me);
                ezb_nwk_get_extended_panid(&xpan);
                ezb_nwk_info_iterator_t it = EZB_NWK_INFO_ITERATOR_INIT;
                ezb_nwk_neighbor_info_t nb{};
                while (n_local < kLocalMax && ezb_nwk_get_next_neighbor(&it, &nb) == EZB_ERR_NONE) {
                    Neighbor n{0, nb.ieee_addr.u64, nb.short_addr, nb.device_type, nb.relationship, nb.depth,
                               nb.rssi < 0 ? zhc_zb::lqi_from_rssi(nb.rssi) : uint8_t(0), nb.rssi >= 0};
                    if (nb.rssi < 0) { n.has_rssi = true; n.rssi = nb.rssi; }
                    local[n_local++] = n;
                }
                // A routing-table row: frames for the device go to this next hop first. For a path of three hops or more
                // that says nothing about who hears whom, so it is no edge: it labels the device's node (`via`).
                it = EZB_NWK_INFO_ITERATOR_INIT;
                ezb_nwk_route_info_t r{};
                while (n_vias < kViaMax && ezb_nwk_get_next_route(&it, &r) == EZB_ERR_NONE) {
                    if (unsigned(r.flags.status) != unsigned(EZB_NWK_ROUTE_STATE_ACTIVE) || r.next_hop_addr == r.dest_addr)
                        continue;
                    const uint64_t via = ieee_of(r.next_hop_addr);
                    const Neighbor dest = chain_node(r.dest_addr, 3);
                    if (via && dest.ieee) vias[n_vias++] = Via{dest, via};
                }
                // A route record: relay to relay, the last relay to the device. Relays the stack has no address for
                // are left out with their edges.
                it = EZB_NWK_INFO_ITERATOR_INIT;
                ezb_nwk_route_record_info_t rec{};
                while (n_hops < kHopMax && ezb_nwk_get_next_route_record(&it, &rec) == EZB_ERR_NONE) {
                    const size_t n = std::min<size_t>(rec.relay_count, EZB_NWK_MAX_SOURCE_ROUTE);
                    if (n == 0) continue;   // straight to the hub: its neighbour table says so
                    Neighbor prev = chain_node(rec.path[0], 1);
                    for (size_t i = 1; i <= n && n_hops < kHopMax; ++i) {
                        const Neighbor cur = i < n ? chain_node(rec.path[i], 1) : chain_node(rec.dest_address, 3);
                        const Neighbor pair[2] = {prev, cur};
                        n_hops = add_chain(hops, n_hops, kHopMax, pair, 2);
                        prev = cur;
                    }
                }
            }
        }
        if (!got && busy) *busy = true;   // the stack's lock was not free in time: not "out of memory"
        if (got && xpan.u64 != 0) {
            // A destination's type, from the pool (a relay is a router already).
            const auto type_of = [&](Neighbor& n) {
                if (n.type != 3) return;
                for (size_t k = 0; k < n_known; ++k)
                    if (known[k].ieee == n.ieee) { n.type = known[k].type; return; }
            };
            for (size_t i = 0; i < n_hops; ++i) type_of(hops[i].to);
            for (size_t i = 0; i < n_vias; ++i) type_of(vias[i].dest);
            // How long since each neighbour was last heard, from the statistics table.
            if (Tab* t = s_tab.load(std::memory_order_acquire)) {
                const uint32_t now = now_s();
                for (size_t i = 0; i < n_local; ++i) {
                    taskENTER_CRITICAL(&s_mux);
                    const Entry* e = t->find(local[i].ieee);
                    const bool heard = e && e->have_rx;
                    const uint32_t rx_s = heard ? e->rx_s : 0;
                    taskEXIT_CRITICAL(&s_mux);
                    if (heard) { local[i].has_age = true; local[i].age_s = zblink::age_s(now, rx_s); }
                }
            }
            Walk* w = new (wmem) Walk();
            feed_passive(*w, me.u64, xpan.u64, known, n_known, local, n_local, hops, n_hops, vias, n_vias);
            PsramAllocator alloc;
            {
                JsonDocument doc(&alloc);
                build_json(doc, *w, esp_zigbee_backend_wall_clock_s(), 0);
                if (!doc.overflowed()) {
                    const size_t n = measureJson(doc);
                    out = static_cast<char*>(heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM));
                    if (out) { serializeJson(doc, out, n + 1); *len = n; }
                }
            }
            w->~Walk();
        }
    }
    heap_caps_free(wmem);
    heap_caps_free(vias);
    heap_caps_free(hops);
    heap_caps_free(local);
    heap_caps_free(known);
    return out;
}

#endif  // CONFIG_ZHAC_ESP_ZIGBEE
