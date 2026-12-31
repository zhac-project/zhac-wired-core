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
    uint8_t nvs_ch = 0;               // the channel the hub is moving to, 0 = none
    int steps = 0, cut_at = -1;       // the power goes at this step
    int lose = 0;                     // so many broadcasts are lost
    int save_ok = 99;                 // so many saves work
    bool self_ok = true;
    uint32_t ms = 0;
    uint8_t ch = 15, dev_ch = 15, pending = 0, hub_pending = 0;
    bool move_self_ok = true, hub_moves = true;
    int  tells_lost = 0;              // so many channel requests to the devices are refused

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
    bool load(KeyRecord& r) { if (!nvs) return false; r = *nvs; return true; }
    bool save_channel(uint8_t c) { step(); if (save_ok-- <= 0) return false; nvs_ch = c; return true; }
    void drop_channel() { step(); nvs_ch = 0; }
    void wait_ms(uint32_t n) {
        step();
        ms += n;
        if (hub_pending && ms >= 9000 && hub_moves) ch = hub_pending;
        if (pending && ms >= 9000) dev_ch = pending;
    }
    uint8_t channel() { return ch; }
    bool move_self(uint8_t c) { step(); if (!move_self_ok) return false; hub_pending = c; return true; }
    bool move_all(uint8_t c) { step(); if (tells_lost > 0) { tells_lost--; return false; } pending = c; return true; }

    void boot() {   // as the backend does once the network runs
        if (nvs && finish_at_boot(*nvs, hub.active)) hub.active = nvs->seq;
        nvs.reset();
        // The devices that heard it move without the hub; the hub forgets what it had not done yet.
        if (pending) dev_ch = pending;
        hub_pending = pending = 0;
        ms = 0;
        if (nvs_ch) change_channel(*this, nvs_ch);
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
    {   // the hub still has to switch: a second new key would take the place of the only copy of the first
        Net n; n.self_ok = false;
        change_key(n, key, 7);
        const uint8_t second[16] = {9, 9, 9};
        const char* e = change_key(n, second, 7);
        CHECK(e && !std::strcmp(e, "restart_needed") && n.nvs && !std::memcmp(n.nvs->key, key, 16));
        n.self_ok = true;
        n.boot();
        CHECK(n.hub.active == 8 && n.together());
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
    CHECK(cuts > 9);
    {
        Net n;
        CHECK(change_channel(n, 25) == nullptr && n.ch == 25 && n.dev_ch == 25 && n.ms < 12000);
        CHECK(change_channel(n, 25) == nullptr);
    }
    {   // a stack that refuses tells no device to leave
        Net n; n.move_self_ok = false;
        const char* e = change_channel(n, 25);
        CHECK(e && !std::strcmp(e, "not_sent") && n.dev_ch == 15 && n.pending == 0 && !n.nvs_ch);
    }
    {   // storage full: nothing starts
        Net n; n.save_ok = 0;
        const char* e = change_channel(n, 25);
        CHECK(e && !std::strcmp(e, "not_saved") && n.ch == 15 && n.dev_ch == 15 && n.hub_pending == 0);
    }
    {   // the radio is busy with the first requests to the devices: asked again before the hub leaves
        Net n; n.tells_lost = 3;
        CHECK(change_channel(n, 25) == nullptr && n.ch == 25 && n.dev_ch == 25);
    }
    {   // no device was ever told: that is not "done"
        Net n; n.tells_lost = 99;
        const char* e = change_channel(n, 25);
        CHECK(e && !std::strcmp(e, "devices_not_told") && n.ch == 25 && n.dev_ch == 15 && !n.nvs_ch);
    }
    cuts = 0;
    for (int at = 0;; at++) {   // the power goes at each step of a channel change
        Net n; n.cut_at = at;
        bool cut = false;
        try { change_channel(n, 25); } catch (PowerCut&) { cut = true; }
        if (!cut) break;
        cuts++;
        n.cut_at = -1;
        n.boot();
        CHECK(n.ch == n.dev_ch && !n.nvs_ch);
    }
    CHECK(cuts > 10);
    {
        Net n; n.hub_moves = false;
        const char* e = change_channel(n, 25);
        CHECK(e && !std::strcmp(e, "hub_did_not_move") && n.ms == kChannelWaitMs && !n.nvs_ch);
    }
    {   // the noise scan: every channel in turn, ten times, home between two of them
        struct Air {
            int calls = 0, ms = 0, last = 0, silent = -1, mute_after = 999;
            int listen(uint8_t c) {
                CHECK(c == 11 + calls % 16 && ms >= last + (calls ? 100 : 0));
                last = ms;
                const int round = calls++ / 16;
                if (c == silent || calls > mute_after) return kNoValue;
                return c == 13 ? (round % 2 ? -40 : -90) : c == 15 ? -95 : c == 20 ? -61 : -80;   // 13: a beacon in every second window
            }
            void wait_ms(uint32_t n) { ms += static_cast<int>(n); }
        } a;
        int8_t v[16];
        CHECK(scan_noise(a, v) == nullptr && a.calls == 160);
        CHECK(v[0] == -80 && v[2] == -65 && v[4] == -95 && v[9] == -61);
        CHECK(quietest(v, 20) == 15);

        Air b; b.silent = 26;               // the radio gives nothing for one channel: the others count
        CHECK(scan_noise(b, v) == nullptr && v[15] == kNoValue && v[14] == -80);
        Air c; c.mute_after = 40;           // it stopped answering
        const char* e = scan_noise(c, v);
        CHECK(e && !std::strcmp(e, "no_answer") && c.calls == 43);
    }
    {   // which channel to take: one of 11, 15, 20, 25, and only for 10 dB
        int8_t v[16];
        std::memset(v, -80, sizeof v);
        CHECK(quietest(v, 13) == 13);
        v[4] = -89; CHECK(quietest(v, 20) == 20);
        v[4] = -90; CHECK(quietest(v, 20) == 15);
        v[7] = -99; CHECK(quietest(v, 20) == 15);   // 18 is quieter, but lies under a Wi-Fi channel
        v[4] = kNoValue; CHECK(quietest(v, 20) == 20);
        v[9] = kNoValue; CHECK(quietest(v, 20) == 20);   // nothing known about the channel in use: no advice to leave it
    }
    std::printf(g_fails ? "%d FAILED\n" : "net_change OK\n", g_fails);
    return g_fails;
}
