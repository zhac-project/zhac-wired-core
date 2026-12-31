// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The hub's own IPv4 address: from the router (DHCP, the default) or fixed. This part only decides; net_addr.cpp does it.
//
// Nobody must lock themselves out of a box without a screen:
//   - a new address is on trial. It is kept once somebody signed in on it (and its gateway answers), else the hub goes back.
//     A restart ends a trial as well: nothing is stored before.
//   - a stored address may not fit any more: a new router, another house. When its gateway stays silent after the cable
//     came up, the hub asks for an address by DHCP, and stays with one of another network.
#pragma once

#include <cstddef>
#include <cstdint>

// Network byte order, as lwIP and inet_pton have them. ip 0: from the router. gw 0: there is none.
struct NetAddr {
    uint32_t ip = 0, mask = 0, gw = 0, dns = 0;
    bool operator==(const NetAddr&) const = default;
};

bool net_addr_ok(const NetAddr& a, char* err, size_t cap);
// {"mode":"dhcp"} or {"mode":"fixed","ip","netmask","gateway"?,"dns"?}; without a dns it is the gateway.
bool net_addr_from_json(const char* json, size_t len, NetAddr* out, char* err, size_t cap);

struct NetAddrCore {
    static constexpr int kTrialS  = 300;
    static constexpr int kSilentS = 300;   // longer than a router takes to start after a power cut
    static constexpr int kLeaseS  = 60;

    enum class Note : uint8_t { NONE, NOT_OPENED, NO_GATEWAY, NO_LEASE, MOVED, NOT_STORED };
    struct Do { bool use = false, save = false; };   // tell the interface `on`; store `saved`

    NetAddr saved, on;   // the setting; what the interface has
    Note    note = Note::NONE;

    void start(const NetAddr& stored);
    void set(const NetAddr& next);
    void seen(uint32_t ip);   // a signed-in request came to this address
    // Once a second. `lease`: what DHCP gave, while `on` is from the router.
    Do   tick(bool link, bool gw_answers, const NetAddr& lease);
    int  trial_left() const { return st_ == St::TRIAL ? left_ : 0; }
    bool idle() const { return !saved.ip && !on.ip && st_ == St::STILL && !use_; }
    bool asks_gateway() const { return on.gw && !use_ && (st_ == St::TRIAL || st_ == St::WATCH); }
    // The address a sign-in is waited for, else 0.
    uint32_t waits_for() const { return st_ == St::TRIAL && !use_ ? on.ip : 0; }

private:
    enum class St : uint8_t { STILL, TRIAL, WATCH, LEASE };
    void go(const NetAddr& a, St st, int left) { on = a; use_ = true; st_ = st; left_ = left; }
    void watch() { st_ = on.gw ? St::WATCH : St::STILL; left_ = kSilentS; }
    void back(Note why);

    St   st_ = St::STILL;
    int  left_ = 0;
    NetAddr from_;   // what a trial that fails goes back to
    bool use_ = false, seen_ = false, link_ = true;
};
