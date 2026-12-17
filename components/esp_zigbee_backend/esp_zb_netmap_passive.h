// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_netmap_passive -- the network map drawn from what the hub already holds, with no radio (R8). No ESP
// dependencies, so the host test drives it.
//
// The scan (esp_zb_netmap.cpp) asks every router for its neighbour table. This feeds the same Walk from tables the
// stack keeps anyway: the hub's own neighbour table (edges hub -> neighbour, with the signal), its route records (exact
// edges relay -> relay -> device) and its routing table (the next hop, as a label on the device: it is not an edge).
// Edges the hub cannot ask a router for are `from -> to` hops; the Walk pages through them as it pages through a
// Mgmt_Lqi answer, so the JSON (esp_zb_netmap_json) keeps one shape for both maps.
#pragma once

#include "esp_zb_netmap_walk.h"

#include <cstddef>
#include <cstdint>

namespace zhc_zb::netmap {

inline constexpr size_t kPageMax = 16;   // hops handed to the Walk at once

// One edge the hub knows of without asking: `from` has `to` in a table (a routing-table next hop, a route record's
// consecutive relays). `to.no_lqi` is set: no table of the hub gives a reading for it.
struct Hop {
    uint64_t from;
    Neighbor to;
};

// What the hub's routing table says about a device: frames for `dest` go to `via` (an IEEE) first. Not an edge -- for a
// path of three hops or more the next hop is not where the device is -- so it only labels the device's node.
struct Via {
    Neighbor dest;   // ieee, nwk, type
    uint64_t via;
};

// A source route -- the relays in order, then the destination -- as hops appended at `out[n]`, up to `cap`; returns
// the new count. A node the hub cannot name (ieee 0) breaks the chain there: no edge is made to or from it, none
// across it. The hub's own link to the first relay is not added (its neighbour table has it).
inline size_t add_chain(Hop* out, size_t n, size_t cap, const Neighbor* chain, size_t len) {
    for (size_t i = 1; i < len && n < cap; ++i) {
        const Neighbor& a = chain[i - 1];
        const Neighbor& b = chain[i];
        if (a.ieee != 0 && b.ieee != 0 && a.ieee != b.ieee) out[n++] = Hop{a.ieee, b};
    }
    return n;
}

// begin, the hub's own neighbour table (`local`), then every router the Walk wants to ask is answered from `hops`.
// A router no table lists and no hop starts at stays out of the map (the JSON's not_seen), as a router that never
// answered does in the scan; one a table lists but nothing starts at is drawn without links, not marked failed.
// `vias` then label the devices the hub reaches through a next hop (Walk::add_via), once everything else is on the map.
// `known` must stay valid until the JSON is built.
inline void feed_passive(Walk& w, uint64_t coord, uint64_t xpan, const Known* known, size_t nk, const Neighbor* local,
                         size_t nl, const Hop* hops, size_t nh, const Via* vias = nullptr, size_t nv = 0) {
    w.begin(coord, xpan, known, nk);
    w.add_local(local, nl);
    Neighbor page[kPageMax];
    Ask a{};
    while (w.next_ask(&a)) {
        size_t total = 0;
        for (size_t i = 0; i < nh; ++i)
            if (hops[i].from == a.ieee) ++total;
        if (total == 0) {
            if (w.seen(a.ieee)) {
                w.on_page(a, 0, a.start_index, nullptr, 0);
            } else {
                for (uint8_t t = 0; t < kTries; ++t) w.on_fail(a);   // nothing known: no node is made for it
            }
            continue;
        }
        size_t skip = a.start_index, n = 0;
        for (size_t i = 0; i < nh && n < kPageMax; ++i) {
            if (hops[i].from != a.ieee) continue;
            if (skip) { --skip; continue; }
            page[n++] = hops[i].to;
        }
        w.on_page(a, static_cast<uint8_t>(total > 255 ? 255 : total), a.start_index, page, n);
    }
    for (size_t i = 0; i < nv; ++i) w.add_via(vias[i].dest.ieee, vias[i].dest.nwk, vias[i].dest.type, vias[i].via);
}

}  // namespace zhc_zb::netmap
