// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_net_change.h against a network of three routers that keep two keys each, with frames lost and the power cut
// at every step.
#include "../../esp_zb_net_change.h"

#include <cstdio>
#include <optional>

using namespace zbnet;

static int g_fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fails++; } } while (0)

struct PowerCut {};

struct Node { uint8_t active = 7; int spare = -1; };

struct Net {
    Node hub, dev[3];
    std::optional<KeyRecord> nvs;
    int steps = 0, cut_at = -1;       // the power goes at this step
    int lose = 0;                     // so many broadcasts are lost
    int save_ok = 99;                 // so many saves work
    bool self_ok = true;
    uint32_t ms = 0;
    uint8_t ch = 15, dev_ch = 15, pending = 0;
    bool move_self_ok = true, hub_moves = true;

    void step() { if (steps++ == cut_at) throw PowerCut{}; }
    bool save(const KeyRecord& r) { step(); if (save_ok-- <= 0) return false; nvs = r; return true; }
    void drop() { step(); nvs.reset(); }
    bool air() { step(); if (lose > 0) { lose--; return false; } return true; }
    bool send_key(const uint8_t*, uint8_t seq) { if (!air()) return false; for (auto& d : dev) d.spare = seq; return true; }
    bool send_switch(uint8_t seq) {
        if (!air()) return false;
        for (auto& d : dev) if (d.spare == seq) { d.spare = d.active; d.active = seq; }
        return true;
    }
    bool switch_self(const uint8_t*, uint8_t seq) { step(); if (!self_ok) return false; hub.active = seq; return true; }
    void wait_ms(uint32_t n) { ms += n; if (pending && ms >= 9000) { dev_ch = pending; if (hub_moves) ch = pending; } }
    uint8_t channel() { return ch; }
    bool move_self(uint8_t c) { if (!move_self_ok) return false; if (hub_moves) pending = c; return true; }
    void move_all(uint8_t c) { pending = c; }

    void boot() {   // as the backend does once the network runs
        if (!nvs) return;
        if (finish_at_boot(*nvs, hub.active)) hub.active = nvs->seq;
        nvs.reset();
    }
    bool together() const { for (auto& d : dev) if (d.active != hub.active) return false; return true; }
};

int main() {
    const uint8_t key[16] = {1, 2, 3};
    {
        Net n;
        CHECK(change_key(n, key, 7) == nullptr);
        CHECK(n.hub.active == 8 && n.together() && !n.nvs);
        CHECK(n.ms >= 30000 && n.ms < 60000);
    }
    {   // the key number is one byte
        Net n;
        n.hub.active = 255;
        for (auto& d : n.dev) d.active = 255;
        CHECK(change_key(n, key, 255) == nullptr && n.hub.active == 0 && n.together());
    }
    {   // two of the three key broadcasts lost
        Net n; n.lose = 2;
        CHECK(change_key(n, key, 7) == nullptr && n.hub.active == 8 && n.together());
    }
    {   // nothing went out: nothing changed
        Net n; n.lose = 99;
        const char* e = change_key(n, key, 7);
        CHECK(e && !std::strcmp(e, "not_sent") && n.hub.active == 7 && n.together() && !n.nvs);
    }
    {   // the "switch" never went out
        Net n; n.lose = 0;
        struct NoSwitch : Net { bool send_switch(uint8_t) { step(); return false; } } s;
        const char* e = change_key(s, key, 7);
        CHECK(e && !std::strcmp(e, "not_sent") && s.hub.active == 7 && s.together() && !s.nvs);
    }
    for (int ok = 0; ok < 2; ok++) {   // storage full at the first or the second save
        Net n; n.save_ok = ok;
        const char* e = change_key(n, key, 7);
        CHECK(e && !std::strcmp(e, "not_saved") && n.hub.active == 7 && n.together());
    }
    {   // the hub's own stack refuses: the next start finishes it
        Net n; n.self_ok = false;
        const char* e = change_key(n, key, 7);
        CHECK(e && !std::strcmp(e, "restart_needed") && n.nvs);
        n.boot();
        CHECK(n.hub.active == 8 && n.together() && !n.nvs);
    }
    int cuts = 0;
    for (int at = 0;; at++) {   // the power goes at each step in turn
        Net n; n.cut_at = at;
        bool cut = false;
        try { change_key(n, key, 7); } catch (PowerCut&) { cut = true; }
        if (!cut) break;
        cuts++;
        n.cut_at = -1;
        n.boot();
        // Cut before the first "switch" went out with the record saying SWITCH: the hub is on the new key, the devices
        // hold it as the spare and take a frame under it for the switch. Never the other way round.
        if (n.hub.active == 7) CHECK(n.together());
        else for (auto& d : n.dev) CHECK(d.active == n.hub.active || d.spare == n.hub.active);
        CHECK(!n.nvs);
    }
    CHECK(cuts == 9);
    {
        Net n;
        CHECK(change_channel(n, 25) == nullptr && n.ch == 25 && n.dev_ch == 25 && n.ms < 12000);
        CHECK(change_channel(n, 25) == nullptr);
    }
    {   // a stack that refuses tells no device to leave
        Net n; n.move_self_ok = false;
        const char* e = change_channel(n, 25);
        CHECK(e && !std::strcmp(e, "not_sent") && n.dev_ch == 15 && n.pending == 0);
    }
    {
        Net n; n.hub_moves = false;
        const char* e = change_channel(n, 25);
        CHECK(e && !std::strcmp(e, "hub_did_not_move") && n.ms == kChannelWaitMs);
    }
    std::printf(g_fails ? "%d FAILED\n" : "net_change OK\n", g_fails);
    return g_fails;
}
