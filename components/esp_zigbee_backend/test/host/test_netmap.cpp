// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The network map walk (esp_zb_netmap_walk) against scripted meshes: paging,
// discovery, retries, filters, the pool fallback, caps and loop guards; and the
// passive map (esp_zb_netmap_passive.h, R8): the same walk fed from the tables
// the hub already holds, with no radio.

#include "../../esp_zb_netmap_json.h"
#include "../../esp_zb_netmap_passive.h"
#include "../../esp_zb_netmap_walk.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace zhc_zb::netmap;

static int g_fail = 0;

static void expect(const char* what, bool ok) {
    if (!ok) { g_fail++; std::printf("FAIL %s\n", what); }
    else     { std::printf("ok   %s\n", what); }
}

constexpr uint64_t kPan = 0xDDDDDDDDDDDDDDDDull;
constexpr uint64_t C  = 0x00124B0000000001ull;   // coordinator
constexpr uint64_t RA = 0xA1A1A1A1A1A1A1A1ull, RB = 0xB2B2B2B2B2B2B2B2ull, RC = 0xC3C3C3C3C3C3C3C3ull;
constexpr uint64_t RD = 0xD4D4D4D4D4D4D4D4ull;   // a router that never answers
constexpr uint64_t RP = 0xE5E5E5E5E5E5E5E5ull;   // a router only the pool knows
constexpr uint64_t RQ = 0xF6F6F6F6F6F6F6F6ull;   // a pool-only router that is off
constexpr uint64_t E1 = 0x1111, E2 = 0x2222, E3 = 0x3333, E4 = 0x4444, E5 = 0x5555, EZ = 0x9999;

static Neighbor nb(uint64_t ieee, uint16_t nwk, uint8_t type, uint8_t rel, uint8_t lqi, uint64_t pan = kPan) {
    return Neighbor{pan, ieee, nwk, type, rel, 1, lqi};
}

static Known known(uint64_t ieee, uint16_t nwk, uint8_t type, const char* name) {
    Known k{};
    k.ieee = ieee; k.nwk = nwk; k.type = type; k.last_seen = 1760000000;
    std::snprintf(k.name, sizeof(k.name), "%s", name);
    return k;
}

// A scripted mesh, keyed by short address.
struct Mesh {
    std::map<uint16_t, std::vector<Neighbor>> tables;
    std::set<uint16_t> dead;          // never answer
    std::set<uint16_t> flaky;         // fail the first try of every page
    std::set<uint16_t> ignore_start;  // answer page 0 whatever was asked
    size_t page = 3;                  // records per answer
    std::vector<Ask> asks;
};

static void run(Walk& w, Mesh& m) {
    std::set<std::pair<uint16_t, uint8_t>> flaked;
    Ask a{};
    int guard = 0;
    while (w.next_ask(&a) && ++guard < 20000) {
        m.asks.push_back(a);
        if (m.dead.count(a.nwk) || !m.tables.count(a.nwk)) { w.on_fail(a); continue; }
        if (m.flaky.count(a.nwk) && flaked.insert({a.nwk, a.start_index}).second) { w.on_fail(a); continue; }
        const auto& t = m.tables[a.nwk];
        const size_t start = m.ignore_start.count(a.nwk) ? 0 : a.start_index;
        const size_t n = start < t.size() ? std::min(m.page, t.size() - start) : 0;
        w.on_page(a, static_cast<uint8_t>(std::min<size_t>(t.size(), 255)), static_cast<uint8_t>(start),
                  t.data() + start, n);
    }
    expect("walk ends", guard < 20000);
}

static size_t asks_to(const Mesh& m, uint16_t nwk) {
    return static_cast<size_t>(std::count_if(m.asks.begin(), m.asks.end(),
                                             [&](const Ask& a) { return a.nwk == nwk; }));
}

static size_t links_between(const Walk& w, uint64_t src, uint64_t dst) {
    size_t n = 0;
    for (size_t i = 0; i < w.link_count(); ++i)
        if (w.links()[i].src == src && w.links()[i].dst == dst) ++n;
    return n;
}

static const Node* node(const Walk& w, uint64_t ieee) {
    for (size_t i = 0; i < w.node_count(); ++i)
        if (w.nodes()[i].ieee == ieee) return &w.nodes()[i];
    return nullptr;
}

static Walk w;   // ~30 KB: static, reused through begin()

static void test_bfs_paging_dedupe() {
    Mesh m;
    m.tables[0xA] = {nb(C, 0, 0, 0, 210), nb(RB, 0xB, 1, 2, 120), nb(RC, 0xC, 1, 2, 175),
                     nb(E2, 0x12, 2, 1, 168), nb(RB, 0xB, 1, 2, 120), nb(E3, 0x13, 2, 1, 92),
                     nb(E4, 0x14, 2, 1, 61)};                       // 7 records, RB twice
    m.tables[0xB] = {nb(C, 0, 0, 0, 198), nb(RA, 0xA, 1, 2, 112)};
    m.tables[0xC] = {nb(RA, 0xA, 1, 2, 160), nb(E5, 0x15, 2, 1, 155)};
    w.begin(C, kPan, nullptr, 0);
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 212, 0), nb(RB, 0xB, 1, 1, 186, 0), nb(E1, 0x11, 2, 1, 90, 0)};
    w.add_local(local, 3);
    run(w, m);
    expect("router A paged 3 times (0, 3, 6)", asks_to(m, 0xA) == 3 && m.asks[0].start_index == 0 &&
                                                m.asks[1].start_index == 3 && m.asks[2].start_index == 6);
    expect("router C found through A and asked", asks_to(m, 0xC) == 1);
    expect("9 nodes", w.node_count() == 9);
    expect("13 links (duplicate record dropped)", w.link_count() == 13);
    expect("A->B once", links_between(w, RA, RB) == 1);
    expect("coordinator links from the local table", links_between(w, C, RA) == 1 && links_between(w, C, E1) == 1);
    expect("all routers done", w.routers_done() == 3 && w.routers_total() == 3);
    expect("nothing truncated", !w.truncated());
}

static void test_filters() {
    Mesh m;
    m.tables[0xA] = {nb(C, 0, 0, 0, 200), nb(0x77, 0x77, 2, 1, 80, 0)};   // ext_pan 0 in a reply: ours
    w.begin(C, kPan, nullptr, 0);
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0),
                              nb(0xF1, 0x21, 2, 1, 100, 0x1234),            // another network
                              nb(0, 0x22, 2, 1, 100, 0),                    // no IEEE
                              nb(UINT64_MAX, 0x23, 2, 1, 100, 0),           // no IEEE
                              nb(0x99, 0x24, 2, 1, 70, 0)};                 // on our PAN, unknown to the pool
    w.add_local(local, 5);
    run(w, m);
    expect("foreign PAN dropped", !w.seen(0xF1));
    expect("zero / all-FF IEEE dropped", !w.seen(0) && !w.seen(UINT64_MAX));
    expect("unknown device on our PAN kept", w.seen(0x99) && !w.find_known(0x99));
    expect("ext_pan 0 in a reply accepted", w.seen(0x77));
}

static void test_retry_and_dead_router() {
    Mesh m;
    m.tables[0xA] = {nb(C, 0, 0, 0, 200), nb(E2, 0x12, 2, 1, 150), nb(E3, 0x13, 2, 1, 150), nb(E4, 0x14, 2, 1, 150)};
    m.tables[0xB] = {nb(C, 0, 0, 0, 200)};
    m.flaky = {0xA};
    m.dead  = {0xD};
    w.begin(C, kPan, nullptr, 0);
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0), nb(RD, 0xD, 1, 1, 48, 0), nb(RB, 0xB, 1, 1, 180, 0)};
    w.add_local(local, 3);
    run(w, m);
    expect("flaky router: every page retried once and read", asks_to(m, 0xA) == 4 && w.seen(E4));
    expect("dead router asked twice", asks_to(m, 0xD) == 2);
    const Node* d = node(w, RD);
    expect("dead router marked failed, link kept", d && d->failed && links_between(w, C, RD) == 1);
    expect("scan went on after it", asks_to(m, 0xB) == 1);
}

static void test_pool_fallback_and_not_seen() {
    Mesh m;
    m.tables[0xA] = {nb(C, 0, 0, 0, 200)};
    m.tables[0xE] = {nb(RA, 0xA, 1, 2, 90)};
    Known pool[] = {known(RA, 0xA, 1, "Kitchen plug"), known(RP, 0xE, 1, "Garage plug"),
                    known(RQ, 0xF, 1, "Shed plug"), known(EZ, 0x99, 2, "Balcony temp")};
    w.begin(C, kPan, pool, 4);
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0)};
    w.add_local(local, 1);
    run(w, m);
    expect("pool-only router asked after the tables", asks_to(m, 0xE) == 1 && m.asks.back().nwk == 0xF);
    const Node* p = node(w, RP);
    expect("pool-only router that answered is on the map", p && !p->failed && links_between(w, RP, RA) == 1);
    expect("pool-only router that is off stays not seen", asks_to(m, 0xF) == 2 && !w.seen(RQ));
    expect("end device nobody lists is not seen", !w.seen(EZ));
    expect("listed device is seen", w.seen(RA));
}

static void test_rejoin_takes_table_nwk() {
    Mesh m;
    m.tables[0x2222] = {nb(C, 0, 0, 0, 200)};
    Known pool[] = {known(RA, 0x1111, 1, "Kitchen plug")};   // pool still has the old address
    w.begin(C, kPan, pool, 1);
    const Neighbor local[] = {nb(RA, 0x2222, 1, 1, 200, 0)};
    w.add_local(local, 1);
    run(w, m);
    expect("asked at the address the table gave", asks_to(m, 0x2222) == 1 && asks_to(m, 0x1111) == 0);
}

static void test_loop_guards() {
    Mesh m;
    m.tables[0xA] = {nb(C, 0, 0, 0, 200), nb(E2, 0x12, 2, 1, 150), nb(E3, 0x13, 2, 1, 150),
                     nb(E4, 0x14, 2, 1, 150), nb(E5, 0x15, 2, 1, 150)};
    m.ignore_start = {0xA};
    std::vector<Neighbor> big;
    for (uint64_t i = 0; i < 200; ++i) big.push_back(nb(0x100000 + i, static_cast<uint16_t>(0x1000 + i), 2, 1, 120));
    m.tables[0xB] = big;
    w.begin(C, kPan, nullptr, 0);
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0), nb(RB, 0xB, 1, 1, 200, 0)};
    w.add_local(local, 2);
    run(w, m);
    expect("router answering page 0 forever: dropped after the mismatch", asks_to(m, 0xA) == 2);
    expect("huge table: stops at the page cap", asks_to(m, 0xB) == kMaxPages);
}

static void test_caps() {
    Mesh m;   // no tables: every router fails
    std::vector<Neighbor> local;
    for (uint64_t i = 0; i < 300; ++i) local.push_back(nb(0x200000 + i, static_cast<uint16_t>(0x2000 + i), 1, 1, 100, 0));
    w.begin(C, kPan, nullptr, 0);
    w.add_local(local.data(), local.size());
    run(w, m);
    expect("node cap holds", w.node_count() == kMaxNodes);
    expect("router queue cap holds", w.routers_total() == kMaxRouters);
    expect("truncated set", w.truncated());
    expect("links never past the cap", w.link_count() <= kMaxLinks);
}

static std::string to_json(const Walk& walk, uint32_t ts, uint32_t dur) {
    JsonDocument doc;
    build_json(doc, walk, ts, dur);
    std::string s;
    serializeJson(doc, s);
    return s;
}

static void test_json_shape() {
    Mesh m;
    m.tables[0xA] = {nb(C, 0, 0, 0, 198), nb(E2, 0x12, 2, 4, 92), nb(E3, 0x13, 3, 7, 70)};
    m.dead = {0xD};
    Known pool[] = {known(RA, 0xA, 1, "Kitchen \"x\" \\ Кухня"), known(EZ, 0x99, 2, "Balcony temp")};
    std::snprintf(pool[0].model, sizeof(pool[0].model), "%s", "TS011F");
    w.begin(C, kPan, pool, 2);
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 212, 0), nb(RD, 0xD, 1, 1, 48, 0)};
    w.add_local(local, 2);
    run(w, m);

    const std::string s = to_json(w, 1760300000, 8400);
    JsonDocument back;
    expect("map JSON parses", deserializeJson(back, s) == DeserializationError::Ok);
    expect("ts / duration / truncated", back["ts"] == 1760300000 && back["duration_ms"] == 8400 &&
                                        back["truncated"] == false);
    JsonArray nodes = back["nodes"].as<JsonArray>();
    expect("coordinator first, named Hub", nodes[0]["type"] == "coordinator" && nodes[0]["name"] == "Hub" &&
                                           nodes[0]["ieee"] == "0x00124B0000000001" && nodes[0]["known"] == true);
    bool name_ok = false, model_ok = false, failed_ok = false, unknown_ok = false;
    for (JsonObject n : nodes) {
        if (n["ieee"] == "0xA1A1A1A1A1A1A1A1") {
            name_ok  = n["name"] == "Kitchen \"x\" \\ Кухня";
            model_ok = n["model"] == "TS011F" && n["type"] == "router" && n["nwk"] == 0xA;
        }
        if (n["ieee"] == "0xD4D4D4D4D4D4D4D4") failed_ok = n["failed"] == true && n["known"] == false;
        if (n["ieee"] == "0x0000000000003333") unknown_ok = n["type"] == "unknown";
    }
    expect("name with quote, backslash, Cyrillic round-trips", name_ok);
    expect("model, type, nwk", model_ok);
    expect("dead router failed, not known to the pool", failed_ok);
    expect("device_type 3 -> unknown", unknown_ok);
    bool prev_child = false, bad_rel_none = false, child = false;
    for (JsonObject l : back["links"].as<JsonArray>()) {
        if (l["src"] == "0x00124B0000000001" && l["dst"] == "0xA1A1A1A1A1A1A1A1") child = l["rel"] == "child" && l["lqi"] == 212;
        if (l["dst"] == "0x0000000000002222") prev_child = l["rel"] == "prev_child";
        if (l["dst"] == "0x0000000000003333") bad_rel_none = l["rel"] == "none";
    }
    expect("rel child + lqi", child);
    expect("relationship 4 -> prev_child", prev_child);
    expect("relationship 7 -> none", bad_rel_none);
    JsonArray ns = back["not_seen"].as<JsonArray>();
    expect("not_seen lists the unlisted pool device", ns.size() == 1 && ns[0]["ieee"] == "0x0000000000009999" &&
                                                      ns[0]["name"] == "Balcony temp" && ns[0]["last_seen"] == 1760000000);
}

static void test_no_lqi() {
    Mesh m;
    w.begin(C, kPan, nullptr, 0);
    Neighbor n = nb(RA, 0xA, 1, 1, 0, 0);
    n.no_lqi = true;
    const Neighbor local[] = {n};
    w.add_local(local, 1);
    run(w, m);
    expect("local record without a reading keeps no_lqi", w.link_count() >= 1 && w.links()[0].no_lqi);
    JsonDocument back;
    deserializeJson(back, to_json(w, 0, 1));
    expect("no_lqi link serialises lqi null", back["links"][0]["lqi"].isNull() && !back["links"][0]["lqi"].is<int>());
}

static void test_json_empty_mesh() {
    w.begin(C, kPan, nullptr, 0);
    Mesh m;
    run(w, m);
    JsonDocument back;
    deserializeJson(back, to_json(w, 0, 3));
    expect("coordinator alone: one node, no links, nothing unseen",
           back["nodes"].size() == 1 && back["links"].size() == 0 && back["not_seen"].size() == 0 && back["ts"] == 0);
}


// ---- The passive map (R8): the walk fed from tables, no radio ---------------------------------------------------------

static Neighbor with_signal(Neighbor n, int8_t rssi, uint32_t age_s) {
    n.has_rssi = true; n.rssi = rssi;
    n.has_age = true;  n.age_s = age_s;
    return n;
}

// A hop's `to`, as the glue makes it from a routing-table or route-record entry: no reading, our PAN taken as given.
static Neighbor to_node(uint64_t ieee, uint16_t nwk, uint8_t type) {
    Neighbor n = nb(ieee, nwk, type, 3, 0, 0);
    n.no_lqi = true;
    return n;
}

static JsonDocument passive_doc(const Walk& walk) {
    JsonDocument doc;
    deserializeJson(doc, to_json(walk, 1760300000, 0));
    return doc;
}

static JsonObject find_link(JsonDocument& doc, const char* src, const char* dst) {
    for (JsonObject l : doc["links"].as<JsonArray>())
        if (l["src"] == src && l["dst"] == dst) return l;
    return JsonObject();
}

static bool in_not_seen(JsonDocument& doc, const char* ieee) {
    for (JsonObject n : doc["not_seen"].as<JsonArray>())
        if (n["ieee"] == ieee) return true;
    return false;
}

static void test_passive_star_from_neighbour_table() {
    Known pool[] = {known(RA, 0xA, 1, "Kitchen plug"), known(E1, 0x11, 2, "Door sensor"),
                    known(RB, 0xB, 1, "Garage plug"), known(EZ, 0x99, 2, "Balcony temp")};
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 212, 0), nb(E1, 0x11, 2, 1, 90, 0)};
    feed_passive(w, C, kPan, pool, 4, local, 2, nullptr, 0);
    expect("star: the hub, its router and its child", w.node_count() == 3 && w.seen(RA) && w.seen(E1));
    expect("star: one link each, from the hub", w.link_count() == 2 && links_between(w, C, RA) == 1 &&
                                                links_between(w, C, E1) == 1);
    const Node* a = node(w, RA);
    expect("star: the router with no table is not 'failed'", a && !a->failed);
    JsonDocument doc = passive_doc(w);
    expect("star: devices no table lists stay in not_seen (not drawn as isolated nodes)",
           doc["not_seen"].size() == 2 && in_not_seen(doc, "0xB2B2B2B2B2B2B2B2") &&
           in_not_seen(doc, "0x0000000000009999"));
    expect("star: nothing failed on the map", [&] {
        for (JsonObject n : doc["nodes"].as<JsonArray>()) if (n["failed"] == true) return false;
        return true; }());
    expect("star: ts set, duration 0", doc["ts"] == 1760300000 && doc["duration_ms"] == 0);
}

static void test_passive_chain_from_route_record() {
    // hub -> R1 -> R2 -> D, as a route record of D holds it (relays R1, R2, then D).
    Known pool[] = {known(RA, 0xA, 1, "R1"), known(RB, 0xB, 1, "R2"), known(RC, 0xC, 2, "D")};
    const Neighbor chain[] = {to_node(RA, 0xA, 1), to_node(RB, 0xB, 1), to_node(RC, 0xC, 2)};
    Hop hops[8];
    const size_t nh = add_chain(hops, 0, 8, chain, 3);
    expect("chain: two hops from three nodes", nh == 2 && hops[0].from == RA && hops[0].to.ieee == RB &&
                                                hops[1].from == RB && hops[1].to.ieee == RC);
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0)};
    feed_passive(w, C, kPan, pool, 3, local, 1, hops, nh);
    expect("chain: R1-R2 and R2-D", links_between(w, RA, RB) == 1 && links_between(w, RB, RC) == 1);
    expect("chain: hub-R1 from the neighbour table", links_between(w, C, RA) == 1);
    expect("chain: nothing else", w.link_count() == 3 && w.node_count() == 4);
    JsonDocument doc = passive_doc(w);
    expect("chain: D is not in not_seen", doc["not_seen"].size() == 0);
    JsonObject l = find_link(doc, "0xA1A1A1A1A1A1A1A1", "0xB2B2B2B2B2B2B2B2");
    expect("chain: a table edge has no lqi and rel none", !l.isNull() && l["lqi"].isNull() && l["rel"] == "none");
    expect("chain: and no rssi or age", !l.isNull() && !l["rssi"].is<int>() && !l["age_s"].is<int>());
}

static void test_passive_unresolved_relay_skipped() {
    // hub -> R1 -> ? -> D: the middle relay's IEEE is not known to the hub.
    Known pool[] = {known(RA, 0xA, 1, "R1"), known(RC, 0xC, 2, "D")};
    const Neighbor chain[] = {to_node(RA, 0xA, 1), to_node(0, 0xBEEF, 1), to_node(RC, 0xC, 2)};
    Hop hops[8];
    const size_t nh = add_chain(hops, 0, 8, chain, 3);
    expect("unresolved: no hop is made across a relay the hub cannot name", nh == 0);
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0)};
    feed_passive(w, C, kPan, pool, 2, local, 1, hops, nh);
    expect("unresolved: no invented R1-D link", links_between(w, RA, RC) == 0 && w.link_count() == 1);
    JsonDocument doc = passive_doc(w);
    expect("unresolved: D is listed as not seen", in_not_seen(doc, "0xC3C3C3C3C3C3C3C3"));
    // The relay before the gap and the one after it still link up with their own neighbours.
    const Neighbor chain2[] = {to_node(RA, 0xA, 1), to_node(RB, 0xB, 1), to_node(0, 0xBEEF, 1), to_node(RC, 0xC, 2)};
    const size_t n2 = add_chain(hops, 0, 8, chain2, 4);
    expect("unresolved: only the edge between two named nodes is kept", n2 == 1 && hops[0].from == RA &&
                                                                       hops[0].to.ieee == RB);
    expect("a chain of one node gives no hop", add_chain(hops, 0, 8, chain, 1) == 0);
    expect("the capacity holds", add_chain(hops, 0, 1, chain2, 4) == 1);
    expect("a hop is never a link to itself", [&] {
        const Neighbor same[] = {to_node(RA, 0xA, 1), to_node(RA, 0xA, 1)};
        return add_chain(hops, 0, 8, same, 2) == 0; }());
}

static void test_passive_link_carries_rssi_and_age() {
    Known pool[] = {known(RA, 0xA, 1, "Kitchen plug"), known(E1, 0x11, 2, "Door sensor")};
    const Neighbor local[] = {with_signal(nb(RA, 0xA, 1, 1, 128, 0), -72, 14), nb(E1, 0x11, 2, 1, 90, 0)};
    feed_passive(w, C, kPan, pool, 2, local, 2, nullptr, 0);
    expect("link: the Link keeps rssi and age", w.link_count() == 2 && w.links()[0].has_rssi &&
                                                w.links()[0].rssi == -72 && w.links()[0].has_age &&
                                                w.links()[0].age_s == 14 && !w.links()[1].has_rssi &&
                                                !w.links()[1].has_age);
    JsonDocument doc = passive_doc(w);
    JsonObject l = find_link(doc, "0x00124B0000000001", "0xA1A1A1A1A1A1A1A1");
    expect("link: JSON has rssi and age_s", !l.isNull() && l["rssi"] == -72 && l["age_s"] == 14 && l["lqi"] == 128);
    JsonObject m = find_link(doc, "0x00124B0000000001", "0x0000000000001111");
    expect("link: a row with neither leaves both keys out", !m.isNull() && !m["rssi"].is<int>() &&
                                                           !m["age_s"].is<int>() && m["lqi"] == 90);
    expect("link: the spec's keys are all there", !l.isNull() && l["src"].is<const char*>() &&
                                                  l["dst"].is<const char*>() && l["rel"] == "child" &&
                                                  l["depth"] == 1);
}

static void test_passive_pages_a_large_table() {
    // 40 children of one router: three pages of kPageMax (16, 16, 8).
    std::vector<Hop> hops;
    for (uint64_t i = 0; i < 40; ++i) hops.push_back(Hop{RA, to_node(0x300000 + i, uint16_t(0x3000 + i), 2)});
    hops.push_back(Hop{RB, to_node(0x400000, 0x4000, 2)});   // another router's table: not mixed in
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0), nb(RB, 0xB, 1, 1, 200, 0)};
    feed_passive(w, C, kPan, nullptr, 0, local, 2, hops.data(), hops.size());
    size_t from_a = 0, from_b = 0;
    for (size_t i = 0; i < w.link_count(); ++i) {
        if (w.links()[i].src == RA) ++from_a;
        if (w.links()[i].src == RB) ++from_b;
    }
    expect("paging: all 40 of the first router", from_a == 40);
    expect("paging: only its own hop for the second", from_b == 1);
    expect("paging: the walk ended with every router done", w.routers_done() == w.routers_total());
}

static void test_passive_pool_router_with_hops_is_drawn() {
    // A router the hub's neighbour table does not list, but a route record names as a relay: the pool fallback asks for
    // it and its hops draw it.
    Known pool[] = {known(RA, 0xA, 1, "R1"), known(RB, 0xB, 1, "R2")};
    const Hop hops[] = {Hop{RB, to_node(E1, 0x11, 2)}};
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0)};
    feed_passive(w, C, kPan, pool, 2, local, 1, hops, 1);
    expect("pool router with hops: it and its link are on the map", w.seen(RB) && links_between(w, RB, E1) == 1);
}


// ---- The hub's next hop (routing table) is a field of the device's node, not an edge ------------------------------

static const char* const kIeeeRA = "0xA1A1A1A1A1A1A1A1";
static const char* const kIeeeRB = "0xB2B2B2B2B2B2B2B2";
static const char* const kIeeeRC = "0xC3C3C3C3C3C3C3C3";

static JsonObject find_node_json(JsonDocument& doc, const char* ieee) {
    for (JsonObject n : doc["nodes"].as<JsonArray>())
        if (n["ieee"] == ieee) return n;
    return JsonObject();
}

static void test_passive_route_is_via_not_an_edge() {
    // The hub's routing table: D (an end device, 3 hops away) through R1. The next hop is no proof R1 hears D.
    Known pool[] = {known(RA, 0xA, 1, "R1"), known(RC, 0xC, 2, "D")};
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0)};
    const Via vias[] = {Via{to_node(RC, 0xC, 2), RA}};
    feed_passive(w, C, kPan, pool, 2, local, 1, nullptr, 0, vias, 1);
    expect("via: no R1-D edge from a routing-table row", links_between(w, RA, RC) == 0 && links_between(w, RC, RA) == 0);
    expect("via: only the hub's own link", w.link_count() == 1 && links_between(w, C, RA) == 1);
    expect("via: D is on the map", w.seen(RC));
    JsonDocument doc = passive_doc(w);
    JsonObject d = find_node_json(doc, kIeeeRC);
    expect("via: D carries its next hop's node id", !d.isNull() && d["via"] == kIeeeRA && d["type"] == "end_device" &&
                                                  d["known"] == true && d["nwk"] == 0xC);
    expect("via: D is not in not_seen", doc["not_seen"].size() == 0);
    JsonObject r = find_node_json(doc, kIeeeRA);
    expect("via: the router has none", !r.isNull() && !r["via"].is<const char*>());
    JsonObject h = find_node_json(doc, "0x00124B0000000001");
    expect("via: nor has the hub", !h.isNull() && !h["via"].is<const char*>());
}

static void test_passive_via_omitted_when_direct_or_unknown() {
    Known pool[] = {known(RA, 0xA, 1, "R1"), known(E1, 0x11, 2, "Door sensor"), known(RC, 0xC, 2, "D")};
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0), nb(E1, 0x11, 2, 1, 90, 0)};
    const Via vias[] = {Via{to_node(E1, 0x11, 2), RA},     // the hub hears it itself: direct
                        Via{to_node(RC, 0xC, 2), RB},      // the next hop is not on the map
                        Via{to_node(RC, 0xC, 2), RC},      // its own next hop
                        Via{to_node(0, 0xBEEF, 2), RA}};   // a device the hub cannot name
    feed_passive(w, C, kPan, pool, 3, local, 2, nullptr, 0, vias, 4);
    JsonDocument doc = passive_doc(w);
    JsonObject e = find_node_json(doc, "0x0000000000001111");
    expect("via: a direct device has none", !e.isNull() && !e["via"].is<const char*>());
    expect("via: a next hop that is not on the map: no node, no via", !w.seen(RC) && in_not_seen(doc, kIeeeRC));
    expect("via: nothing else was added", w.node_count() == 3 && w.link_count() == 2);
}

static void test_passive_exact_chain_with_via() {
    // D has a route record (R1, R2) AND a routing-table row through R1: the chain's edges are exact, the row adds the field.
    Known pool[] = {known(RA, 0xA, 1, "R1"), known(RB, 0xB, 1, "R2"), known(RC, 0xC, 2, "D")};
    const Neighbor chain[] = {to_node(RA, 0xA, 1), to_node(RB, 0xB, 1), to_node(RC, 0xC, 2)};
    Hop hops[8];
    const size_t nh = add_chain(hops, 0, 8, chain, 3);
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 200, 0)};
    const Via vias[] = {Via{to_node(RC, 0xC, 2), RA}};
    feed_passive(w, C, kPan, pool, 3, local, 1, hops, nh, vias, 1);
    expect("chain+via: R1-R2 and R2-D stay, no R1-D", links_between(w, RA, RB) == 1 && links_between(w, RB, RC) == 1 &&
                                                     links_between(w, RA, RC) == 0 && w.link_count() == 3);
    JsonDocument doc = passive_doc(w);
    JsonObject d = find_node_json(doc, kIeeeRC);
    expect("chain+via: D keeps its field", !d.isNull() && d["via"] == kIeeeRA);
    JsonObject b = find_node_json(doc, kIeeeRB);
    expect("chain+via: a relay has none", !b.isNull() && !b["via"].is<const char*>());
}

static void test_active_json_has_no_rssi_or_age() {
    Mesh m;
    m.tables[0xA] = {nb(C, 0, 0, 0, 198), nb(E2, 0x12, 2, 4, 92), nb(E3, 0x13, 3, 7, 70)};
    m.dead = {0xD};
    Known pool[] = {known(RA, 0xA, 1, "Kitchen plug"), known(EZ, 0x99, 2, "Balcony temp")};
    w.begin(C, kPan, pool, 2);
    const Neighbor local[] = {nb(RA, 0xA, 1, 1, 212, 0), nb(RD, 0xD, 1, 1, 48, 0)};
    w.add_local(local, 2);
    run(w, m);
    const std::string s = to_json(w, 1760300000, 8400);
    expect("active map: has links", s.find("\"links\":[{") != std::string::npos);
    expect("active map: no rssi key", s.find("\"rssi\"") == std::string::npos);
    expect("active map: no age_s key", s.find("\"age_s\"") == std::string::npos);
    expect("active map: no via key", s.find("\"via\"") == std::string::npos);
}

int main() {
    test_bfs_paging_dedupe();
    test_filters();
    test_retry_and_dead_router();
    test_pool_fallback_and_not_seen();
    test_rejoin_takes_table_nwk();
    test_loop_guards();
    test_caps();
    test_json_shape();
    test_json_empty_mesh();
    test_no_lqi();
    test_passive_star_from_neighbour_table();
    test_passive_chain_from_route_record();
    test_passive_unresolved_relay_skipped();
    test_passive_link_carries_rssi_and_age();
    test_passive_pages_a_large_table();
    test_passive_pool_router_with_hops_is_drawn();
    test_passive_route_is_via_not_an_edge();
    test_passive_via_omitted_when_direct_or_unknown();
    test_passive_exact_chain_with_via();
    test_active_json_has_no_rssi_or_age();
    if (g_fail) { std::printf("\n%d FAILURE(S)\n", g_fail); return 1; }
    std::printf("\nnetmap walk OK\n");
    return 0;
}
