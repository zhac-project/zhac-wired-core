// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_net_change.h -- the order of the steps when a running network gets a new key or channel and its devices stay.
// Pure: the stack, NVS and the clock come in as Ops, so the host test can lose frames and cut the power at every step.
//
// Every node keeps two keys, the active one and a spare. The hub sends the new key as the spare, then tells everybody
// to switch, then switches itself. A device that missed it asks the hub again when it finds it cannot talk any more.
#pragma once

#include <cstdint>
#include <cstring>
#include <initializer_list>

#include "include/zb_import_stage.h"   // zbstage::wipe

// The number of the key in use. Under the SDK lock.
uint8_t esp_zb_net_change_key_seq();
// On the stack task, once the network resumed: finishes a change the power cut short.
void esp_zb_net_change_resume();
// Before the network is erased, and when a new one is formed: a change of the old one must not be finished on it.
void esp_zb_net_change_forget();
// True while the devices are getting a new key: one that joins now would get the old one.
bool esp_zb_net_change_key_running();
// The network's key was made by a firmware with a working noise source (a network formed, or its key changed).
void esp_zb_net_change_mark_key();

namespace zbnet {

enum : uint8_t { STAGE_SENT = 1, STAGE_SWITCH = 2 };

// In NVS from the first broadcast until the hub has switched.
struct KeyRecord {
    uint8_t ver = 1;
    uint8_t stage = 0;
    uint8_t seq = 0;
    uint8_t key[16] = {};
    ~KeyRecord() { zbstage::wipe(key, sizeof key); }
};

constexpr uint32_t kKeyGapMs    = 10000;   // over the 9 s a broadcast may travel, so the repeats do not overlap
constexpr uint32_t kSwitchGapMs = 3000;
constexpr int      kKeySends    = 3;
constexpr int      kSwitchSends = 2;
constexpr uint32_t kChannelWaitMs = 30000;   // the stack moves 9 s after the request

// At boot, once the network runs. True = the hub still has to switch to r.key.
inline bool finish_at_boot(const KeyRecord& r, uint8_t current_seq) {
    return r.ver == 1 && r.stage == STAGE_SWITCH && r.seq != current_seq;
}

// nullptr = done; else a stable word for the page. After "not_sent" and "not_saved" the network is as it was.
template <class Ops>
const char* change_key(Ops& o, const uint8_t key[16], uint8_t current_seq) {
    KeyRecord r;
    if (o.load(r) && finish_at_boot(r, current_seq)) return "restart_needed";   // it holds the only copy of that key
    r.stage = STAGE_SENT;
    r.seq = static_cast<uint8_t>(current_seq + 1);
    std::memcpy(r.key, key, sizeof(r.key));
    int sent = 0;
    if (!o.save(r)) return "not_saved";
    for (int i = 0; i < kKeySends; i++) {
        sent += o.send_key(r.key, r.seq);
        o.wait_ms(kKeyGapMs);
    }
    if (!sent) { o.drop(); return "not_sent"; }
    // From here on a restart finishes the change: some devices may have switched.
    r.stage = STAGE_SWITCH;
    if (!o.save(r)) { o.drop(); return "not_saved"; }
    sent = 0;
    for (int i = 0; i < kSwitchSends; i++) {
        sent += o.send_switch(r.seq);
        o.wait_ms(kSwitchGapMs);
    }
    if (!sent) { o.drop(); return "not_sent"; }
    if (!o.switch_self(r.key, r.seq)) return "restart_needed";   // the record stays, the next start finishes it
    o.drop();
    return nullptr;
}

// Each node moves on its own, 9 s after it heard the request; the hub asks itself first, so that a stack that refuses
// tells no device to leave. The channel is in NVS until the end: after a power cut the next start runs this again.
template <class Ops>
const char* change_channel(Ops& o, uint8_t channel) {
    const char* err = nullptr;
    if (o.channel() != channel) {
        if (!o.save_channel(channel)) return "not_saved";
        if (!o.move_self(channel)) {
            err = "not_sent";
        } else {
            bool told = o.move_all(channel);
            uint32_t t = 0;
            for (; t < kChannelWaitMs && o.channel() != channel; t += 1000) {
                o.wait_ms(1000);
                if (!told && o.channel() != channel) told = o.move_all(channel);
            }
            err = o.channel() != channel ? "hub_did_not_move" : told ? nullptr : "devices_not_told";
        }
    }
    o.drop_channel();
    return err;
}

constexpr int      kNoiseRounds = 10;
constexpr uint32_t kNoiseGapMs  = 100;    // at home between two channels, for the frames that waited
constexpr int      kNoValue     = 127;
constexpr int      kBetterDb    = 10;     // a move is not free: devices that sleep may have to be paired again

// How loud the channels are: v[c - 11] = the strongest signal on channel c in dBm, averaged over the rounds. The hub
// listens for 46 ms at a time and hears nothing of its own network meanwhile. A Wi-Fi access point without traffic sends
// every 102 ms, so it is in every second round, a busy one in each. kNoValue = the radio gave none for this channel.
template <class Ops>
const char* scan_noise(Ops& o, int8_t v[16]) {
    int sum[16] = {}, n[16] = {}, missed = 0;
    for (int i = 0; i < kNoiseRounds * 16; i++) {
        const int c = i % 16, dbm = o.listen(static_cast<uint8_t>(11 + c));
        if (dbm != kNoValue) { sum[c] += dbm; n[c]++; missed = 0; }
        else if (++missed == 3) return "no_answer";
        o.wait_ms(kNoiseGapMs);
    }
    for (int c = 0; c < 16; c++) v[c] = static_cast<int8_t>(n[c] ? sum[c] / n[c] : kNoValue);
    return nullptr;
}

// The channel to use: the quietest of the four between the usual Wi-Fi channels, or the one in use when none of them is
// kBetterDb quieter (the network's own devices are in its value).
inline uint8_t quietest(const int8_t v[16], uint8_t current) {
    uint8_t best = 11;
    for (const uint8_t c : {15, 20, 25}) if (v[c - 11] < v[best - 11]) best = c;
    return v[current - 11] != kNoValue && v[current - 11] - v[best - 11] >= kBetterDb ? best : current;
}

}  // namespace zbnet
