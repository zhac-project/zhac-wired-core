// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "net_addr_core.h"

#include <arpa/inet.h>
#include <sys/socket.h>

#include <cstdio>
#include <cstring>

#include "ArduinoJson.h"

namespace {

// An address one device can have in this network: not its first or last, and of no special range.
bool host_ok(uint32_t ip, uint32_t mask) {
    const uint32_t a = ntohl(ip), rest = ~ntohl(mask), top = a >> 24;
    return top != 0 && top != 127 && top < 224 && (a & rest) != 0 && (a & rest) != rest;
}

bool field(JsonVariantConst v, const char* name, uint32_t* out, char* err, size_t cap) {
    const char* s = v.as<const char*>();
    // Printed again and compared: lwIP reads "192.168.50" as 192.168.0.50 and "192.168.0.020" as .16.
    char again[INET_ADDRSTRLEN];
    if (s && inet_pton(AF_INET, s, out) == 1 && inet_ntop(AF_INET, out, again, sizeof(again)) && !std::strcmp(s, again)) return true;
    std::snprintf(err, cap, "%s must be an address such as 192.168.0.20", name);
    return false;
}

}  // namespace

bool net_addr_ok(const NetAddr& a, char* err, size_t cap) {
    if (!a.ip) return true;   // from the router
    const uint32_t mask = ntohl(a.mask), rest = ~mask;
    const char* why = nullptr;
    if (!mask || (rest & (rest + 1)) || rest < 3) why = "netmask must be one of a network, such as 255.255.255.0";
    else if (!host_ok(a.ip, a.mask)) why = "ip is not an address a device can have in this network";
    else if (a.gw && ((a.gw ^ a.ip) & a.mask)) why = "gateway must be in the same network as the address";
    else if (a.gw && (a.gw == a.ip || !host_ok(a.gw, a.mask))) why = "gateway must be the address of another device, the router";
    else if (a.dns && !host_ok(a.dns, htonl(0xFF000000))) why = "dns is not the address of a server";
    if (why) std::snprintf(err, cap, "%s", why);
    return !why;
}

bool net_addr_from_json(const char* json, size_t len, NetAddr* out, char* err, size_t cap) {
    JsonDocument doc;
    const char* mode = deserializeJson(doc, json, len) ? nullptr : doc["mode"].as<const char*>();
    const bool fixed = mode && !std::strcmp(mode, "fixed");
    if (!fixed && (!mode || std::strcmp(mode, "dhcp") != 0)) {
        std::snprintf(err, cap, "mode must be dhcp or fixed");
        return false;
    }
    NetAddr a;
    // Empty means none, as the page sends a field nobody filled in.
    auto given = [&](const char* k) { const char* s = doc[k].as<const char*>(); return !doc[k].isNull() && !(s && !*s); };
    if (fixed) {
        if (!field(doc["ip"], "ip", &a.ip, err, cap) || !field(doc["netmask"], "netmask", &a.mask, err, cap)) return false;
        if (!a.ip) { std::snprintf(err, cap, "ip is not an address a device can have"); return false; }
        if (given("gateway") && !field(doc["gateway"], "gateway", &a.gw, err, cap)) return false;
        a.dns = a.gw;
        if (given("dns")) {
            if (!field(doc["dns"], "dns", &a.dns, err, cap)) return false;
            if (!a.dns) { std::snprintf(err, cap, "dns is not the address of a server"); return false; }
        }
        if (!net_addr_ok(a, err, cap)) return false;
    }
    *out = a;
    return true;
}

void NetAddrCore::start(const NetAddr& stored) {
    saved = on = stored;
    watch();
}

void NetAddrCore::set(const NetAddr& next) {
    if (next == saved && on == saved && st_ != St::TRIAL) return;
    note  = Note::NONE;
    seen_ = false;
    if (st_ != St::TRIAL) from_ = st_ == St::STILL ? on : saved;
    if (next == saved) {   // back by hand
        go(saved, St::STILL, 0);
        watch();
    } else {
        go(next, St::TRIAL, kTrialS);
    }
}

void NetAddrCore::seen(uint32_t ip) {
    if (ip && ip == waits_for()) seen_ = true;
}

void NetAddrCore::back(Note why) {
    note = why;
    go(from_, St::STILL, 0);
    watch();
}

NetAddrCore::Do NetAddrCore::tick(bool link, bool gw_answers, const NetAddr& lease) {
    Do d;
    if (!link) {
        link_ = false;
    } else {
        // Another cable may be another network: the setting is tried again.
        if (!link_ && st_ != St::TRIAL && saved.ip) {
            if (!(on == saved)) { note = Note::NONE; on = saved; use_ = true; }
            watch();
        }
        link_ = true;
        if (!use_) switch (st_) {
        case St::STILL: break;
        case St::TRIAL:
            if (on.ip ? seen_ && (!on.gw || gw_answers) : lease.ip != 0) {
                saved = on;
                st_   = St::STILL;
                d.save = true;
            } else if (--left_ <= 0) {
                back(!on.ip ? Note::NO_LEASE : seen_ ? Note::NO_GATEWAY : Note::NOT_OPENED);
            }
            break;
        case St::WATCH:
            if (gw_answers) st_ = St::STILL;
            else if (--left_ <= 0) go({}, St::LEASE, kLeaseS);
            break;
        case St::LEASE:
            if (lease.ip) {
                const bool same = lease.gw == saved.gw && lease.mask == saved.mask;
                if (same) go(saved, St::STILL, 0);
                else { st_ = St::STILL; note = Note::MOVED; }
            } else if (--left_ <= 0) {
                go(saved, St::STILL, 0);
            }
            break;
        }
    }
    if (use_) { use_ = false; d.use = true; }
    return d;
}
