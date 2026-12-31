// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// main/net_addr_core: which addresses are taken, and when the hub leaves one again (a trial nobody opened, a network
// that changed).
#include <arpa/inet.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "net_addr_core.h"

static int s_fail = 0;
#define CHECK(c, m) do { if (!(c)) { s_fail++; printf("FAIL: %s (line %d)\n", m, __LINE__); } else printf("ok: %s\n", m); } while (0)

static uint32_t ip(const char* s) { uint32_t v = 0; inet_pton(AF_INET, s, &v); return v; }
static bool parse(const std::string& j, NetAddr* out, std::string* why = nullptr) {
    char err[128] = "";
    const bool ok = net_addr_from_json(j.data(), j.size(), out, err, sizeof(err));
    if (why) *why = err;
    return ok;
}
static bool refuses(const char* fields, const char* why) {
    NetAddr a;
    std::string err;
    const bool ok = !parse(std::string("{\"mode\":\"fixed\",") + fields + "}", &a, &err) && err.find(why) != std::string::npos;
    if (!ok) printf("  %s -> '%s', wanted '%s'\n", fields, err.c_str(), why);
    return ok;
}

static void test_json() {
    NetAddr a;
    CHECK(parse(R"({"mode":"dhcp"})", &a) && a == NetAddr{}, "from the router");
    CHECK(parse(R"({"mode":"fixed","ip":"10.0.0.9","netmask":"255.255.255.0","gateway":"10.0.0.1","dns":"9.9.9.9"})", &a) &&
          a.ip == ip("10.0.0.9") && a.mask == ip("255.255.255.0") && a.gw == ip("10.0.0.1") && a.dns == ip("9.9.9.9"), "a whole address");
    CHECK(parse(R"({"mode":"fixed","ip":"10.0.0.9","netmask":"255.255.255.0","gateway":"10.0.0.1"})", &a) && a.dns == ip("10.0.0.1"), "without a DNS server it is the gateway");
    CHECK(parse(R"({"mode":"fixed","ip":"10.0.0.9","netmask":"255.255.255.0","gateway":""})", &a) && !a.gw && !a.dns, "a network without a gateway");
    std::string err;
    CHECK(!parse("nope", &a, &err) && !parse("{}", &a) && !parse(R"({"mode":"auto"})", &a) && !parse(R"({"mode":"fixed"})", &a), "a body that says nothing useful is refused");
    CHECK(refuses(R"("ip":"10.0.0","netmask":"255.255.255.0")", "ip") && refuses(R"("ip":"10.0.0.256","netmask":"255.255.255.0")", "ip") &&
          refuses(R"("ip":" 10.0.0.9","netmask":"255.255.255.0")", "ip") && refuses(R"("ip":17,"netmask":"255.255.255.0")", "ip") &&
          refuses(R"("ip":"127.0.0.1","netmask":"255.255.255.0")", "ip") && refuses(R"("ip":"224.0.0.5","netmask":"255.255.255.0")", "ip") &&
          refuses(R"("ip":"0.0.0.0","netmask":"255.255.255.0")", "ip"), "ip is an address a device can have");
    CHECK(refuses(R"("ip":"10.0.0.9","netmask":"255.0.255.0")", "netmask") && refuses(R"("ip":"10.0.0.9","netmask":"255.255.255.255")", "netmask") &&
          refuses(R"("ip":"10.0.0.9","netmask":"0.0.0.0")", "netmask") && refuses(R"("ip":"10.0.0.9")", "netmask"), "netmask is one of a real network");
    CHECK(refuses(R"("ip":"10.0.0.0","netmask":"255.255.255.0")", "ip") && refuses(R"("ip":"10.0.0.255","netmask":"255.255.255.0")", "ip"),
          "the first and the last address of a network are no device's");
    CHECK(refuses(R"("ip":"10.0.0.9","netmask":"255.255.255.0","gateway":"10.0.1.1")", "gateway") &&
          refuses(R"("ip":"10.0.0.9","netmask":"255.255.255.0","gateway":"10.0.0.9")", "gateway") &&
          refuses(R"("ip":"10.0.0.9","netmask":"255.255.255.0","gateway":"10.0.0.255")", "gateway") &&
          refuses(R"("ip":"10.0.0.9","netmask":"255.255.255.0","gateway":"x")", "gateway"), "the gateway is another device of the same network");
    CHECK(refuses(R"("ip":"10.0.0.9","netmask":"255.255.255.0","dns":"0.0.0.0")", "dns") && refuses(R"("ip":"10.0.0.9","netmask":"255.255.255.0","dns":"dns.lan")", "dns"),
          "dns is an address");
}

// ── the state machine ──
static NetAddrCore* c;
static NetAddr      s_lease;                 // what the router gives
static bool         s_link = true, s_gw = true;
static int          s_saves = 0;
static std::string  s_used;                  // what the interface was told
static void run(int seconds) {
    for (int i = 0; i < seconds; i++) {
        const NetAddrCore::Do d = c->tick(s_link, s_gw, c->on.ip ? NetAddr{} : s_lease);
        if (d.use) s_used += c->on.ip ? "fixed " : "dhcp ";
        if (d.save) s_saves++;
    }
}
static std::string used() { std::string s; s.swap(s_used); return s; }
static const NetAddr kA{ip("10.0.0.9"), ip("255.255.255.0"), ip("10.0.0.1"), ip("10.0.0.1")};
static const NetAddr kB{ip("10.0.0.50"), ip("255.255.255.0"), ip("10.0.0.1"), ip("10.0.0.1")};
static const NetAddr kOther{ip("192.168.5.20"), ip("255.255.255.0"), ip("192.168.5.1"), ip("192.168.5.1")};
static void fresh(const NetAddr& saved) {
    static NetAddrCore core;
    core = NetAddrCore{};
    core.start(saved);
    c = &core;
    s_lease = kA;
    s_link = s_gw = true;
    s_saves = 0;
    s_used.clear();
}

static void test_trial() {
    fresh({});
    CHECK(c->idle(), "from the router: nothing to watch");
    run(1000);
    CHECK(used().empty() && !s_saves, "and nothing happens");
    c->set(kB);
    CHECK(!c->idle() && used().empty(), "a new address waits for the answer to the page to go out");
    c->seen(kB.ip);
    run(1);
    CHECK(used() == "fixed " && c->on == kB && !s_saves && c->trial_left() > 0, "then it is used, on trial");
    run(30);
    CHECK(!s_saves && c->trial_left() == NetAddrCore::kTrialS - 30, "a request before that does not keep it");
    c->seen(kA.ip);
    run(1);
    CHECK(!s_saves, "nor does one that came to another address");
    c->seen(kB.ip);
    run(1);
    CHECK(s_saves == 1 && c->saved == kB && !c->trial_left() && c->note == NetAddrCore::Note::NONE, "somebody signed in on it: it is kept");
    run(2000);
    CHECK(used().empty() && s_saves == 1, "for good");

    c->set(kB);
    run(400);
    CHECK(used().empty() && c->saved == kB, "the same address again changes nothing");
    c->set(kOther);
    run(NetAddrCore::kTrialS + 1);
    CHECK(used() == "fixed fixed " && c->on == kB && c->saved == kB && s_saves == 1 && c->note == NetAddrCore::Note::NOT_OPENED, "nobody opened it: back to the one before");
    c->set(kOther);
    CHECK(c->note == NetAddrCore::Note::NONE, "a new try clears the note");
    run(10);
    c->set(kB);
    run(2);
    CHECK(used() == "fixed fixed " && c->on == kB && !c->trial_left(), "the old address again ends the trial");

    s_gw = false;
    c->set(kOther);
    run(5);
    c->seen(kOther.ip);
    run(NetAddrCore::kTrialS);
    CHECK(c->on == kB && c->note == NetAddrCore::Note::NO_GATEWAY, "a gateway that does not answer: not kept, even if opened");
    NetAddr alone = kOther;
    alone.gw = 0;
    c->set(alone);
    run(5);
    c->seen(alone.ip);
    run(2);
    CHECK(c->saved == alone, "without a gateway there is none to answer");
}

static void test_trial_link() {
    fresh({});
    c->set(kOther);
    run(10);
    s_link = false;
    run(5000);
    CHECK(c->on == kOther && c->trial_left() == NetAddrCore::kTrialS - 9, "the time stands still without a cable: the hub may be on its way to its new place");
    s_link = true;
    c->seen(kOther.ip);
    run(2);
    CHECK(c->saved == kOther, "and it is kept there");
}

static void test_to_router() {
    fresh(kB);
    run(5);
    used();
    s_lease = {};
    c->set({});
    run(2);
    CHECK(used() == "dhcp " && !s_saves, "back to the router: on trial too");
    s_lease = kA;
    run(1);
    CHECK(s_saves == 1 && c->saved == NetAddr{} && c->idle(), "a lease keeps it");
    fresh(kB);
    s_lease = {};
    run(5);
    c->set({});
    run(NetAddrCore::kTrialS + 1);
    CHECK(used() == "dhcp fixed " && c->on == kB && !s_saves && c->note == NetAddrCore::Note::NO_LEASE, "no router gives one: the fixed address again");
}

static void test_network_changed() {
    fresh(kB);
    CHECK(!c->idle() && c->on == kB, "a stored address is used from the start");
    s_gw = false;
    run(NetAddrCore::kSilentS - 1);
    s_gw = true;
    run(1);
    s_gw = false;
    run(5000);
    CHECK(used().empty(), "the router was slow to start: the address stays, also when it goes away later");

    fresh(kB);
    s_gw = false;
    s_lease = kOther;
    run(NetAddrCore::kSilentS + 5);
    CHECK(used() == "dhcp " && c->note == NetAddrCore::Note::MOVED && c->saved == kB && !s_saves, "another network: an address from its router, the setting is kept");
    run(5000);
    CHECK(used().empty(), "and it stays");
    c->set(kA);
    run(NetAddrCore::kTrialS + 1);
    CHECK(used() == "fixed dhcp " && !c->on.ip && c->saved == kB && c->note == NetAddrCore::Note::NOT_OPENED, "a try there that nobody opened: back to the router's address");
    c->set(kA);
    run(5);
    c->set(kOther);
    run(NetAddrCore::kTrialS + 1);
    CHECK(used() == "fixed fixed dhcp ", "a second try instead of the first: the same");
    s_link = false;
    run(3);
    s_link = true;
    s_gw = true;
    run(3);
    CHECK(used() == "fixed " && c->on == kB && c->note == NetAddrCore::Note::NONE, "plugged in at home again: its fixed address");

    fresh(kB);
    s_gw = false;
    s_lease = kA;   // the same network: the router needed longer than that
    run(NetAddrCore::kSilentS + 5);
    CHECK(used() == "dhcp fixed " && c->on == kB && c->note == NetAddrCore::Note::NONE, "the same router after all: the fixed address again");

    fresh(kB);
    s_gw = false;
    s_lease = {};
    run(NetAddrCore::kSilentS + NetAddrCore::kLeaseS + 5);
    CHECK(used() == "dhcp fixed " && c->on == kB, "nobody gives an address: the fixed one again");
    fresh(kB);
    s_gw = false;
    s_lease = {};
    run(NetAddrCore::kSilentS + 5);
    c->set(kOther);
    run(NetAddrCore::kTrialS + 1);
    CHECK(used() == "dhcp fixed fixed " && c->on == kB, "a try while the router is being asked: back to the fixed one, there was no other");
    fresh(kB);
    s_gw = false;
    s_lease = {};
    run(NetAddrCore::kSilentS + NetAddrCore::kLeaseS + 5);
    used();
    run(20000);
    CHECK(used().empty(), "and no more tries until the cable is plugged in again");

    NetAddr alone = kB;
    alone.gw = 0;
    fresh(alone);
    s_gw = false;
    run(20000);
    CHECK(used().empty(), "without a gateway there is nothing to tell a network by");
}

int main() {
    test_json();
    test_trial();
    test_trial_link();
    test_to_router();
    test_network_changed();
    printf("%s (%d)\n", s_fail ? "FAILED" : "OK", s_fail);
    return s_fail ? 1 : 0;
}
