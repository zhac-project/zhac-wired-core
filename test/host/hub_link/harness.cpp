// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Several hubs' main/hub_link_core.cpp on a pretended network: see run.sh.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "hub_link_core.h"
#include "psa/crypto.h"

using namespace hublink;

static int s_fail = 0;
#define CHECK(c, m) do { if (!(c)) { s_fail++; printf("  FAIL: %s (line %d)\n", m, __LINE__); } else printf("  ok:   %s\n", m); } while (0)

// ── one hub, its flash and what its rules saw ──
struct Hub;
static std::vector<Hub*> s_net;
static Hub* s_now = nullptr;       // the hub whose core runs: the hooks have no context pointer
static int64_t s_clock = 1000;
static std::mt19937 s_rng(20261230);
static bool s_dull = false;        // a random source that gives the same bytes to every hub

struct Sent { Addr to; std::string body; };
static std::vector<Sent> s_wire;   // everything that was sent, for the replays

static Addr ip(int last, uint16_t port = 80) { uint8_t b[4] = {192, 168, 7, (uint8_t)last}; uint32_t v; memcpy(&v, b, 4); return {v, port}; }

struct Hub {
    std::unique_ptr<Core> core;
    Stored flash{};
    Addr addr;
    bool on = true;
    bool web_server = false;       // not a hub any more: a device that says 200 to everything,
    std::string says = "{\"ok\":true}";   //   with this
    int says_status = 200;
    bool mdns = true;
    std::vector<std::string> got;  // "house_a/door@1": raised here, with its hop
    std::vector<std::string> warned;
    // a request under way
    Job job{};
    int64_t busy_until = 0;
    int status = 0;
    std::string answer;
    bool pending = false;

    explicit Hub(int last, uint16_t port = 80) : addr(ip(last, port)) { s_net.push_back(this); boot(); }
    ~Hub() { s_net.erase(std::find(s_net.begin(), s_net.end(), this)); }
    static void rnd(void* p, size_t n) { for (size_t i = 0; i < n; i++) static_cast<uint8_t*>(p)[i] = s_dull ? 7 : (uint8_t)s_rng(); }
    static void raise(const char* name, uint8_t hop) { s_now->got.push_back(std::string(name) + "@" + std::to_string(hop)); }
    static void log(bool warning, const char* text) { if (warning) s_now->warned.push_back(text); }
    void boot() {
        core = std::make_unique<Core>();
        core->begin({rnd, raise, log}, flash, addr.port);
        pending = false;
        if (core->in_group()) core->search();   // hub_link.cpp: once the network is up
    }
    void save() { Stored s; if (core->take_changed(&s)) flash = s; }
    std::string state() { char b[kStateMax]; core->state_json(b, sizeof b, s_clock); return b; }
    std::string code() { char c[kCodeMax]; return core->code(c) == Err::NONE ? c : ""; }
    std::string send(const char* hub, const char* event, uint8_t hop = 1) {
        char why[96] = "";
        s_now = this;
        return core->send(hub, event, hop, s_clock, why, sizeof why) ? "" : why;
    }
    bool knows(const char* name) { return state().find(std::string("\"name\":\"") + name + "\",\"ip\"") != std::string::npos; }
};

// What the network does to one message: nothing, lose the request, lose the answer.
enum class Fate { OK, NO_REQUEST, NO_ANSWER };
static std::function<Fate(Hub& from, const Job&)> s_fate;

static int post(Addr to, Addr from, const std::string& body, std::string* answer) {
    s_wire.push_back({to, body});
    for (Hub* h : s_net) {
        if (!(h->addr == to) || !h->on) continue;
        if (h->web_server) { *answer = h->says; return h->says_status; }
        char out[kMsgMax] = "";
        Hub* was = s_now;
        s_now = h;
        const int st = h->core->handle(body.data(), body.size(), from.ip, s_clock, out, sizeof out);
        h->save();
        s_now = was;
        *answer = out;
        return st;
    }
    return 0;
}

static void step(Hub& h) {
    if (!h.on || h.web_server) return;
    s_now = &h;
    for (int guard = 0; guard < 200; guard++) {
        if (h.pending) {
            if (s_clock < h.busy_until) return;
            h.pending = false;
            h.core->done(h.job, h.status, h.answer.data(), h.answer.size(), s_clock);
            h.save();
        }
        h.core->next(s_clock, &h.job);
        h.save();
        if (h.job.kind == Job::WAIT) { if (h.job.wait_ms <= 0) { s_fail++; printf("  FAIL: a wait of %lld ms\n", (long long)h.job.wait_ms); } return; }
        if (h.job.kind == Job::SEARCH) {
            std::vector<Found> f;
            char id[13], grp[9], mine[9];
            h.core->advert(id, mine);
            for (Hub* o : s_net) {
                if (!o->on || !o->mdns || !h.mdns || o->web_server || !o->core->in_group()) continue;
                o->core->advert(id, grp);
                Found x{};
                parse_id(id, &x.id);
                x.at = o->addr;
                if (!strcmp(grp, mine)) f.push_back(x);
            }
            h.core->found(f.data(), f.size());
            continue;
        }
        const Fate fate = s_fate ? s_fate(h, h.job) : Fate::OK;
        h.answer.clear();
        h.status = fate == Fate::NO_REQUEST ? 0 : post(h.job.at, h.addr, h.job.body, &h.answer);
        s_now = &h;
        if (fate == Fate::NO_ANSWER) h.status = 0;
        h.pending = true;
        h.busy_until = s_clock + (h.status ? 0 : 1500);
    }
    s_fail++;
    printf("  FAIL: a hub never comes to rest\n");
}
static void run(int64_t ms) {
    for (const int64_t end = s_clock + ms; s_clock < end; s_clock += 50)
        for (size_t i = 0; i < s_net.size(); i++) step(*s_net[i]);
}
static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }
static bool only(const std::vector<std::string>& v, std::initializer_list<const char*> want) {
    if (v.size() != want.size()) return false;
    size_t i = 0;
    for (const char* w : want) if (v[i++] != w) return false;
    return true;
}
static bool warned(const Hub& h, const char* part) {
    return std::any_of(h.warned.begin(), h.warned.end(), [&](const std::string& s) { return has(s, part); });
}
// A group of hubs that know each other.
static void group(std::initializer_list<std::pair<Hub*, const char*>> hubs) {
    std::string code;
    for (auto& [h, name] : hubs) {
        s_now = h;
        const Err e = code.empty() ? h->core->create(name) : h->core->join(code.c_str(), name);
        if (e != Err::NONE) { s_fail++; printf("  FAIL: %s: %s\n", name, err_word(e)); }
        h->save();
        if (code.empty()) code = h->code();
    }
    run(3000);
}

static void test_parts() {
    printf("parts\n");
    uint8_t out[32];   // RFC 4231, test case 2
    static const uint8_t want[32] = {0x5b, 0xdc, 0xc1, 0x46, 0xbf, 0x60, 0x75, 0x4e, 0x6a, 0x04, 0x24, 0x26, 0x08, 0x95, 0x75, 0xc7,
                                     0x5a, 0x00, 0x3f, 0x08, 0x9d, 0x27, 0x39, 0x83, 0x9d, 0xec, 0x58, 0xb9, 0x64, 0xec, 0x38, 0x43};
    const char* text = "what do ya want for nothing?";
    CHECK(hmac_sha256(reinterpret_cast<const uint8_t*>("Jefe"), 4, text, strlen(text), out) && !memcmp(out, want, 32), "HMAC-SHA256, RFC 4231 case 2");
    CHECK(name_ok("a") && name_ok("house_b") && name_ok("h-2") && name_ok("abcdefghijklmno"), "hub names");
    CHECK(!name_ok("") && !name_ok("2house") && !name_ok("House") && !name_ok("a b") && !name_ok("*") && !name_ok("a/b") &&
          !name_ok("abcdefghijklmnop") && !name_ok("будинок") && !name_ok("_a"), "  and what is none");
    Addr v{};
    CHECK(parse_addr("192.168.7.20", &v) && v == ip(20) && parse_addr(" 10.0.0.1 ", &v) && parse_addr(" 192.168.7.20:8080 ", &v) &&
          v == ip(20, 8080) && parse_addr("192.168.7.20:80", &v) && v == ip(20) && parse_addr("192.168.7.20:65535", &v), "addresses");
    for (const char* bad : {"", "192.168.7", "192.168.7.256", "192.168.7.20:", "192.168.7.20:0", "192.168.7.20:65536", "192.168.7.20:80x", "192.168.7.20:-1", "192.168.7.20 :80", "192.168.7.20:8 0", "192.168.7.20:800000", "http://192.168.7.20", "127.0.0.1", "0.0.0.0", "224.0.0.251",
                            "255.255.255.255", "192.168.7.20.1", "house_b.local", "1.2.3.4 5"})
        if (parse_addr(bad, &v)) { s_fail++; printf("  FAIL: took the address '%s'\n", bad); }
}

static void test_group() {
    printf("a group\n");
    Hub a(1), b(2), c(3);
    CHECK(!a.core->in_group() && has(a.state(), "\"group\":false"), "a new hub is in no group");
    char out[kMsgMax];
    CHECK(a.core->handle("{}", 2, ip(9).ip, s_clock, out, sizeof out) == 403, "  and refuses the others' messages");
    CHECK(has(a.send("*", "x"), "no group"), "  and the rules' events");
    CHECK(a.core->create("House") == Err::BAD_NAME && !a.core->in_group(), "a bad name makes no group");
    CHECK(a.core->create("house_a") == Err::NONE && a.core->create("again") == Err::IN_GROUP, "a group is made once");
    a.save();
    const std::string code = a.code();
    CHECK(code.size() == 43 && code.rfind("zhac-group-", 0) == 0, "its code");
    CHECK(b.core->join("zhac-group-12", "house_b") == Err::BAD_CODE && b.core->join((code + "0").c_str(), "house_b") == Err::BAD_CODE &&
          b.core->join("0123456789abcdef0123456789abcdef", "house_b") == Err::BAD_CODE, "not a code (an API token neither)");
    std::string upper = " " + code + " \n";
    std::transform(upper.begin(), upper.end(), upper.begin(), ::toupper);
    CHECK(b.core->join(upper.c_str(), "house_b") == Err::NONE && b.code() == code, "joined with it: spaces and case do not matter");
    b.save();
    run(3000);
    CHECK(a.knows("house_b") && b.knows("house_a"), "both know each other without an address typed in");
    CHECK(has(a.state(), "\"ip\":\"192.168.7.2\",\"up\":true"), "  with the address, and that it answers");
    CHECK(c.core->join(code.c_str(), "house_a") == Err::NONE, "a third one joins under a name that is taken");
    c.save();
    run(3000);
    CHECK(!a.knows("house_a") && has(c.state(), "\"error\":\"name_taken\""), "  the group refuses it and it says why");
    CHECK(!c.knows("house_b"), "  also the hub that only knows the name's owner");
    CHECK(c.core->rename("house_c") == Err::NONE, "  it takes another name");
    c.save();
    run(3000);
    CHECK(a.knows("house_c") && b.knows("house_c") && c.knows("house_a") && c.knows("house_b"), "  and everyone knows everyone");
    CHECK(!has(c.state(), "name_taken"), "  and nothing is left of the error");
    CHECK(b.core->rename("house_c") == Err::NAME_TAKEN, "a name a neighbour has is refused at once");
    char why[96] = "";
    CHECK(a.core->check("house_b", why, sizeof why) && a.core->check("*", why, sizeof why) && !a.core->check("house_x", why, sizeof why) &&
          has(why, "house_x"), "what a rule may name");
    CHECK(!a.core->check("house_a", why, sizeof why) && has(why, "this hub"), "  not itself");

    a.send("house_b", "door_open");
    run(200);
    CHECK(only(b.got, {"house_a/door_open@1"}) && c.got.empty(), "an event to one hub");
    b.send("*", "fire", 3);
    run(200);
    CHECK(only(a.got, {"house_b/fire@3"}) && only(c.got, {"house_b/fire@3"}) && b.got.size() == 1, "to all: every other hub, not itself");
    b.got.clear();
    for (const char* e : {"1", "2", "3", "4", "5"}) a.send("house_b", e);
    run(200);
    CHECK(only(b.got, {"house_a/1@1", "house_a/2@1", "house_a/3@1", "house_a/4@1", "house_a/5@1"}), "several arrive once each, in their order");

    CHECK(b.core->rename("barn") == Err::NONE, "a hub changes its name");
    b.save();
    run(2000);
    CHECK(a.knows("barn") && !a.knows("house_b") && c.knows("barn"), "  and the others follow");
    a.boot(); b.boot(); c.boot();
    CHECK(a.knows("barn") && a.code() == code, "all of it is there after a restart");
}

static void test_losses() {
    printf("losses\n");
    Hub a(1), b(2), c(3);
    group({{&a, "a"}, {&b, "b"}, {&c, "c"}});
    int n = 0;
    s_fate = [&](Hub& h, const Job& j) { return &h == &a && j.kind == Job::EVENT && n++ < 2 ? Fate::NO_REQUEST : Fate::OK; };
    a.send("b", "x");
    run(6000);
    CHECK(only(b.got, {"a/x@1"}), "two lost requests: it still arrives");
    b.got.clear(); n = 0;
    s_fate = [&](Hub& h, const Job& j) { return &h == &a && j.kind == Job::EVENT && n++ < 2 ? Fate::NO_ANSWER : Fate::OK; };
    a.send("b", "x");
    a.send("b", "y");
    run(8000);
    CHECK(only(b.got, {"a/x@1", "a/y@1"}), "two lost answers: raised once, and the next one is not taken for a repeat");
    b.got.clear();
    s_fate = [&](Hub& h, const Job& j) { return &h == &a && j.kind == Job::EVENT && j.to == b.flash.id ? Fate::NO_ANSWER : Fate::OK; };
    a.send("b", "x");
    run(13000);
    s_fate = nullptr;
    a.send("b", "y");
    run(1000);
    CHECK(only(b.got, {"a/x@1", "a/y@1"}), "every answer lost: the next hello tells that it had arrived; the event after it is raised too");
    CHECK(a.warned.empty(), "  and nothing is called lost");
    b.got.clear();

    b.on = false;
    a.send("*", "z");
    run(300);
    CHECK(only(c.got, {"a/z@1"}) || (run(1500), only(c.got, {"a/z@1"})), "a hub that is off holds the others up for one attempt at most");
    run(4000);
    b.on = true;
    run(3000);
    CHECK(only(b.got, {"a/z@1"}), "back within the 10 seconds: it gets the event");
    b.got.clear(); c.got.clear();
    b.on = false;
    a.send("b", "late");
    run(12000);
    CHECK(warned(a, "late") && warned(a, "b") && has(a.state(), "\"lost\":1"), "after 10 seconds it is dropped, logged and counted");
    CHECK(has(a.state(), "\"up\":false") && has(a.state(), "\"error\":\"no_answer\""), "  and the page says the hub does not answer");
    a.send("*", "now");
    run(100);
    CHECK(only(c.got, {"a/now@1"}), "a hub that answered last time is served before one that did not");
    b.on = true;
    run(5000);
    CHECK(only(b.got, {"a/now@1"}), "  and the other one gets it when it is back, without the one that lapsed");

    b.on = false;
    std::string why;
    int took = 0;
    for (int i = 0; i < 70; i++) { why = a.send("b", "e"); took += why.empty(); }
    CHECK(took == (int)kOutMax && has(why, "too many"), "64 events wait, no more");
    run(12000);
    CHECK(a.send("*", "x").empty(), "  and there is room again once they lapsed");
    b.on = false;
    a.core->search();
    run(30000);
    CHECK(has(a.state(), "\"up\":false"), "a hub that stays off is shown so");
    b.on = true;
    b.boot();
    run(1000);
    CHECK(!has(a.state(), "\"up\":false"), "  and as there again as soon as it starts, without an event");
}

// Hubs that do not answer cost the task 1.5 s a try: they must not keep it from one that would.
static void test_silent() {
    printf("silent hubs beside others, and events all the time\n");
    auto often = [](Hub& a, int n) { for (int i = 0; i < n; i++) { a.send("*", "e"); run(4000); } };
    {
        Hub a(1), b(2), c(3);
        group({{&a, "a"}, {&b, "b"}, {&c, "c"}});
        b.on = false;
        c.addr = ip(33);
        often(a, 15);
        CHECK(c.got.size() >= 14, "one is off, the other has a new address: that one is found");
    }
    {
        Hub a(1), b(2), c(3);
        group({{&a, "a"}, {&b, "b"}, {&c, "c"}});
        b.addr = ip(32);
        c.addr = ip(33);
        often(a, 15);
        CHECK(b.got.size() >= 14 && c.got.size() >= 14, "both have new addresses");
    }
    Hub a(1), b(2), c(3), d(4);
    group({{&a, "a"}, {&b, "b"}, {&c, "c"}, {&d, "d"}});
    a.mdns = false;
    b.on = c.on = false;
    s_fate = [&](Hub& h, const Job& j) { return &h == &a && j.at == d.addr ? Fate::NO_REQUEST : Fate::OK; };
    often(a, 3);
    s_fate = nullptr;
    d.got.clear();
    often(a, 10);
    CHECK(d.got.size() >= 9, "two are off, the third did not answer once, and no mDNS: the third gets its turn");
}

// What was given up must not happen later: a busy hub takes a request from its queue long after the sender closed it.
static void test_late() {
    printf("late events\n");
    Hub a(1), b(2), c(3);
    group({{&a, "a"}, {&b, "b"}, {&c, "c"}});
    std::string held;
    s_fate = [&](Hub& h, const Job& j) {
        if (&h != &a || j.kind != Job::EVENT) return Fate::OK;
        held = j.body;
        return Fate::NO_REQUEST;
    };
    a.send("b", "gate");
    run(12000);
    s_fate = nullptr;
    CHECK(warned(a, "gate") && !held.empty(), "an event is given up");
    run(10000);
    std::string ans;
    CHECK(post(b.addr, a.addr, held, &ans) == 409 && b.got.empty(), "  and refused when it comes later all the same");
    {
        Hub x(11), y(12);   // nobody else there whose hello would make a new session
        group({{&x, "x"}, {&y, "y"}});
        s_fate = [&](Hub&, const Job& j) { held = j.body; return Fate::NO_REQUEST; };
        x.send("y", "gate");
        run(50);
        x.on = false;
        run(21000);
        CHECK(post(y.addr, x.addr, held, &ans) == 409 && y.got.empty(), "  also when nothing else was said in between");
        s_fate = nullptr;
    }
    run(60000);
    a.send("b", "x");
    run(200);
    CHECK(only(b.got, {"a/x@1"}), "after a quiet minute an event arrives at once");
    b.got.clear();
    int n = 0;
    s_fate = [&](Hub& h, const Job& j) { return &h == &a && j.kind == Job::EVENT && n++ < 1 ? Fate::NO_ANSWER : Fate::OK; };
    a.send("b", "y");
    run(200);
    s_now = &b;
    b.core->remove("c");
    b.save();
    run(5000);
    s_fate = nullptr;
    CHECK(only(b.got, {"a/y@1"}), "the answer got lost and another hub is removed there: still raised once");
    b.web_server = true;   // b in safe mode
    b.says = "{\"error\":\"safe_mode\"}";
    b.says_status = 503;
    a.send("b", "z");
    run(500);
    CHECK(has(a.state(), "\"error\":\"no_answer\""), "a hub in safe mode is one that does not answer, not a stranger");
}

static void test_restarts() {
    printf("restarts and old messages\n");
    Hub a(1), b(2);
    group({{&a, "a"}, {&b, "b"}});
    a.send("b", "one");
    run(500);
    b.boot();
    a.send("b", "two");
    run(3000);
    CHECK(only(b.got, {"a/one@1", "a/two@1"}), "the receiver restarted: the next event arrives");
    a.boot();
    a.send("b", "three");
    run(3000);
    CHECK(b.got.size() == 3 && b.got[2] == "a/three@1", "the sender restarted: so does the next one");
    b.got.clear();

    const std::vector<Sent> old = s_wire;
    auto replay = [&](Addr from) { for (const Sent& s : old) { std::string ans; post(s.to, from, s.body, &ans); } };
    const Stored fa = a.flash, fb = b.flash;
    replay(ip(1));
    run(3000);
    CHECK(b.got.empty() && a.got.empty(), "every old message again: nothing is raised");
    std::string ans;
    for (const Sent& s : old)
        if (s.to == b.addr && has(s.body, "\"three\"")) CHECK(post(s.to, ip(1), s.body, &ans) == 200 && has(ans, "mac"), "the last one again: answered as before");
    a.send("b", "newer");
    run(500);
    for (const Sent& s : old)
        if (s.to == b.addr && has(s.body, "\"three\"")) CHECK(post(s.to, ip(1), s.body, &ans) == 409, "an older one again: refused");
    CHECK(only(b.got, {"a/newer@1"}), "  and neither is raised");
    b.got.clear();
    replay(ip(66));
    run(6000);
    CHECK(b.got.empty() && !memcmp(&fa, &a.flash, sizeof fa) && !memcmp(&fb, &b.flash, sizeof fb), "  from another address: no neighbour moves");
    b.boot();
    replay(ip(1));
    run(3000);
    CHECK(b.got.empty(), "  after a restart: nothing");
    s_dull = true;
    b.boot();
    Hub c(3);
    c.flash = b.flash;      // the same group and neighbours ...
    c.flash.id.b[0] ^= 1;   // ... under another identity, and with the same session
    c.boot();
    s_dull = false;
    run(3000);
    a.send("b", "three and a half");
    a.send("b", "half");
    run(1000);
    for (const Sent& s : s_wire) if (has(s.body, "\"half\"")) CHECK(post(c.addr, ip(1), s.body, &ans) == 409, "an event for another hub, sent to this one");
    CHECK(only(b.got, {"a/half@1"}) && c.got.empty(), "  is not raised, also when both hubs' random numbers are the same");
    c.on = false;
    a.send("b", "four");
    run(1000);
    b.got.clear();
    const std::vector<Sent> now = s_wire;
    CHECK(b.core->remove("a") == Err::NONE && !b.knows("a"), "a neighbour is removed");
    b.save();
    for (const Sent& s : now) { std::string ans; if (s.to == b.addr && has(s.body, "event")) post(s.to, a.addr, s.body, &ans); }
    CHECK(b.got.empty(), "  and its old events do nothing");
    a.core->search();
    run(3000);
    CHECK(b.knows("a"), "one that is still in the group comes back when it says hello");
    for (const Sent& s : now) { std::string ans; if (s.to == b.addr && has(s.body, "event")) post(s.to, a.addr, s.body, &ans); }
    CHECK(b.got.empty(), "  and its events from before still do nothing");
    a.send("b", "five");
    run(3000);
    CHECK(only(b.got, {"a/five@1"}), "  while a new one arrives");
    b.got.clear();
    s_now = &b;
    b.core->remove("a");
    b.save();
    a.send("b", "six");
    run(4000);
    CHECK(only(b.got, {"a/six@1"}), "removed there and an event at once: it is asked back first, then takes the event");
}

static void test_addresses() {
    printf("addresses\n");
    Hub a(1), b(2), c(3);
    group({{&a, "a"}, {&b, "b"}, {&c, "c"}});
    b.addr = ip(22);
    a.send("b", "moved");
    run(9000);
    CHECK(only(b.got, {"a/moved@1"}) && has(a.state(), "192.168.7.22"), "a neighbour with a new address is found again in time for the event");
    b.got.clear();
    const size_t before = s_wire.size();
    s_now = &a;
    const Found two[] = {{b.flash.id, ip(77)}, {b.flash.id, b.addr}};
    a.core->found(two, 2);
    run(3000);
    CHECK(s_wire.size() == before && has(a.state(), "192.168.7.22"), "a neighbour with two addresses (cable and Wi-Fi) stays at the known one");
    std::swap(b.addr, c.addr);
    a.send("b", "swap");
    run(9000);
    CHECK(only(b.got, {"a/swap@1"}) && c.got.empty(), "two hubs swapped addresses: only the right one raises it");
    b.got.clear();
    Hub w(b.addr == ip(3) ? 4 : 5);
    w.web_server = true;
    std::swap(w.addr, b.addr);
    a.send("b", "web");
    run(9000);
    CHECK(only(b.got, {"a/web@1"}), "a device that says 200 to everything got the address: not a delivery, the hub is found");
    b.got.clear();

    Hub d(40), e(41);
    d.mdns = e.mdns = false;
    s_now = &d;
    CHECK(d.core->create("d") == Err::NONE && e.core->join(d.code().c_str(), "e") == Err::NONE, "a network that mDNS does not cross");
    run(3000);
    CHECK(!d.knows("e") && !e.knows("d"), "  they do not find each other");
    CHECK(d.core->add("nonsense") == Err::BAD_IP && d.core->add("192.168.7.41") == Err::NONE, "  one address typed in on one side");
    run(3000);
    CHECK(d.knows("e") && e.knows("d"), "  and both know each other");
    d.core->add("192.168.7.99");
    run(3000);
    CHECK(has(d.state(), "\"note\":{\"ip\":\"192.168.7.99\",\"error\":\"no_answer\"}"), "nobody there");
    d.core->add("192.168.7.1");
    run(3000);
    CHECK(has(d.state(), "\"error\":\"other_group\"") && !d.knows("a") && !a.knows("d"), "a hub of another group");
    char web[24];
    snprintf(web, sizeof web, "192.168.7.%d", w.addr == ip(3) ? 3 : w.addr == ip(22) ? 22 : 2);
    d.core->add(web);
    run(3000);
    CHECK(has(d.state(), "\"error\":\"not_a_hub\""), "something that is no hub");
    w.says = "{\"id\":\"0102030405aa\",\"name\":\"fake\",\"session\":\"0102030405060708\",\"seq\":0,\"mac\":\"" + std::string(64, '0') + "\"}";
    d.core->add(web);
    run(3000);
    CHECK(has(d.state(), "\"error\":\"other_group\"") && !d.knows("fake"), "one that says it is a hub and cannot sign it");
    d.core->add("192.168.7.40");
    run(3000);
    CHECK(has(d.state(), "\"error\":\"self\"") && !d.knows("d"), "its own address");
}

static void test_ports() {
    printf("a hub whose page is on another port\n");
    {
        Hub a(1), b(2, 8088);
        group({{&a, "a"}, {&b, "b"}});
        CHECK(has(a.state(), "\"ip\":\"192.168.7.2:8088\",\"up\":true") && has(b.state(), "\"ip\":\"192.168.7.1\",\"up\":true"), "both know each other, the port is shown");
        a.send("b", "x");
        b.send("a", "y");
        run(500);
        CHECK(only(b.got, {"a/x@1"}) && only(a.got, {"b/y@1"}), "  events go both ways");
        CHECK(std::none_of(s_wire.begin(), s_wire.end(), [&](const Sent& s) { return s.to == b.addr && has(s.body, "port"); }),
              "a hub on port 80 writes what it always wrote");
        CHECK(stored_size(b.flash) < sizeof(Stored) && stored_size(a.flash) == sizeof(Stored), "flash: the old form as long as every neighbour is on port 80");
        Stored old{};
        memcpy(&old, &b.flash, stored_size(b.flash));
        CHECK(!memcmp(&old, &b.flash, sizeof old), "  and the old form loads");
        a.mdns = false;
        a.got.clear(), b.got.clear();
        a.boot();
        a.send("b", "z");
        run(500);
        CHECK(only(b.got, {"a/z@1"}), "  after a restart the port is still known");
        a.mdns = true;
        b.addr = ip(2, 9000);
        b.boot();
        b.got.clear();
        a.send("b", "moved");
        run(9000);
        CHECK(only(b.got, {"a/moved@1"}) && has(a.state(), "192.168.7.2:9000"), "it has another port: found again in time for the event");
        const Stored was = a.flash;
        std::string hello, ans;
        for (const Sent& s : s_wire) if (s.to == a.addr && has(s.body, "\"hello\"") && has(s.body, "9000")) hello = s.body;
        CHECK(!hello.empty(), "  its hello says the port");
        for (const char* port : {"0", "65536", "-1", "\"x\"", "null"}) {
            std::string m = hello;
            m.replace(m.find("9000"), 4, port);
            const int st = post(a.addr, b.addr, m, &ans);
            if (strcmp(port, "null") ? st != 400 : st != 200) { s_fail++; printf("  FAIL: port %s: %d\n", port, st); }
        }
        std::string m = hello;
        m.replace(m.find("9000"), 4, "9001");
        post(a.addr, b.addr, m, &ans);
        run(6000);
        CHECK(!memcmp(&was, &a.flash, sizeof was), "  another port written into an old hello: the neighbour does not move");
        for (int port = 9300; port < 9320; port++) {
            m = hello;
            post(a.addr, b.addr, m.replace(m.find("9000"), 4, std::to_string(port)), &ans);
        }
        s_now = &a;
        a.core->add("192.168.7.77");
        run(6000);
        CHECK(has(a.state(), "192.168.7.77"), "  many of them at once leave room for an address typed in");
        a.mdns = b.mdns = false;
        b.addr = ip(2, 9100);
        b.boot();
        run(3000);
        CHECK(has(a.state(), "192.168.7.2:9100"), "  another port again and no mDNS: its hello is enough");
    }
    Hub c(5, 8081), d(5, 8082), e(6);
    c.mdns = d.mdns = e.mdns = false;
    s_now = &c;
    CHECK(c.core->create("c") == Err::NONE && d.core->join(c.code().c_str(), "d") == Err::NONE && e.core->join(c.code().c_str(), "e") == Err::NONE &&
          c.core->add("192.168.7.5:8082") == Err::NONE && e.core->add("192.168.7.5:8081") == Err::NONE, "two hubs on one computer and a board, no mDNS, the addresses typed in");
    run(3000);
    CHECK(c.knows("d") && d.knows("c") && c.knows("e") && e.knows("c") && !e.knows("d"), "  each knows the one it was told about, and the other way round");
    c.send("*", "hi");
    run(500);
    CHECK(only(d.got, {"c/hi@1"}) && only(e.got, {"c/hi@1"}) && c.got.empty(), "  an event to both");
    e.core->add("192.168.7.5:8083");
    run(3000);
    CHECK(has(e.state(), "\"note\":{\"ip\":\"192.168.7.5:8083\",\"error\":\"no_answer\"}"), "  a wrong port: nobody there");
}

static void test_under_way() {
    printf("changes while a request is under way\n");
    for (int what = 0; what < 3; what++) {
        Hub a(1), b(2);
        group({{&a, "a"}, {&b, "b"}});
        b.on = false;
        a.send("b", "x");
        run(200);
        CHECK(a.pending, "the task waits for b");
        s_now = &a;
        if (what == 0) a.core->remove("b");
        if (what == 1) a.core->leave();
        if (what == 2) { a.core->leave(); a.core->create("a2"); }
        a.save();
        run(5000);
        CHECK(!a.knows("b") && a.send("b", "y") != "", what == 0 ? "  removed meanwhile" : what == 1 ? "  the group left meanwhile" : "  another group meanwhile");
        CHECK(a.flash.ver == (what == 1 ? 0 : kStoredVer), "  and flash agrees");
    }
    {
        Hub a(1), b(2);
        s_now = &b;
        b.core->create("b");
        s_now = &a;
        a.core->create("a");
        a.core->add("192.168.7.2");
        Job j;
        do { a.core->next(s_clock, &j); if (j.kind == Job::SEARCH) a.core->found(nullptr, 0); } while (j.kind == Job::SEARCH);
        a.core->leave();
        a.core->create("a");
        a.core->done(j, 0, "", 0, s_clock);
        CHECK(j.kind == Job::HELLO && !has(a.state(), "note"), "an answer that was meant for the group before is dropped");
    }
    Hub a(1), b(2);
    group({{&a, "a"}, {&b, "b"}});
    {
        Job j;
        std::string ans;
        s_now = &a;
        a.core->search();
        do { a.core->next(s_clock, &j); if (j.kind == Job::SEARCH) a.core->found(nullptr, 0); } while (j.kind == Job::SEARCH);
        const int st = post(j.at, a.addr, j.body, &ans);
        s_now = &a;
        a.core->rename("a2");
        a.core->done(j, st, ans.data(), ans.size(), s_clock);
        a.save();
        run(3000);
        CHECK(j.kind == Job::HELLO && b.knows("a2"), "renamed while a hello with the old name was under way: the new one is told too");
        a.core->rename("a");
        a.save();
        run(3000);
    }
    const std::string code = a.code();
    a.core->leave();
    a.save();
    CHECK(a.code().empty() && !a.core->in_group(), "the key is gone with the group");
    uint8_t zero[16]{};
    CHECK(!memcmp(a.flash.key, zero, 16), "  from flash too");
    char id[13], tag[9], was[9];
    b.core->advert(id, was);
    a.core->advert(id, tag);
    CHECK(strcmp(tag, was), "  and from memory");
    b.send("a", "x");
    run(12000);
    CHECK(a.got.empty() && has(b.state(), "\"error\":\"other_group\""), "a hub that left takes nothing, and the other says why");
}

static void test_forged() {
    printf("forged and broken messages\n");
    Hub a(1), b(2), x(3);
    group({{&a, "a"}, {&b, "b"}});
    s_now = &x;
    x.core->create("a");
    a.send("b", "door");
    run(500);
    std::string ev;
    for (const Sent& s : s_wire) if (s.to == b.addr && has(s.body, "\"event\"") && has(s.body, "door")) ev = s.body;
    b.got.clear();
    CHECK(!ev.empty(), "a real event to work with");
    auto post_b = [&](std::string body) { std::string ans; return post(b.addr, ip(1), body, &ans); };
    int taken = 0, tried = 0;
    for (size_t i = 0; i < ev.size(); i++)
        for (char c : {'0', '1', 'a', '"', ',', '}', '\0', '\x80'}) {
            if (ev[i] == c) continue;
            std::string m = ev;
            m[i] = c;
            const int st = post_b(m);
            taken += st == 200;
            tried++;
        }
    CHECK(b.got.empty() && taken == 0, "one character changed anywhere: never taken");
    for (size_t n = 0; n < ev.size(); n++) post_b(ev.substr(0, n));
    std::uniform_int_distribution<int> byte(0, 255), len(0, 600);
    for (int i = 0; i < 4000; i++) {
        std::string m(len(s_rng), '\0');
        for (char& ch : m) ch = (char)byte(s_rng);
        post_b(m);
    }
    for (const char* m : {"null", "[]", "{\"op\":1}", "{\"op\":\"event\"}", "{\"op\":\"hello\",\"from\":[],\"name\":{},\"nonce\":1,\"mac\":null}",
                          "{\"op\":\"hello\",\"from\":\"zz\",\"name\":\"a\",\"nonce\":\"\",\"mac\":\"\"}"})
        CHECK(post_b(m) == 400, m);
    CHECK(b.got.empty(), "noise and cut messages: nothing raised, nothing broken");
    printf("  (%d changed messages)\n", tried);
    std::string ans;
    char body[kMsgMax];
    Job j{};
    s_now = &x;
    x.core->add("192.168.7.2");
    x.core->next(s_clock, &j);
    while (j.kind == Job::SEARCH) { x.core->found(nullptr, 0); x.core->next(s_clock, &j); }
    snprintf(body, sizeof body, "%s", j.body);
    CHECK(j.kind == Job::HELLO && post_b(body) == 403, "a hello with another group's key");
    // The format, made by hand: another version of the firmware has to understand it.
    auto field = [&](const char* k) { const size_t i = ev.find(std::string("\"") + k + "\":\"") + strlen(k) + 4; return ev.substr(i, ev.find('"', i) - i); };
    auto make = [&](int seq, int hop) {
        const std::string code = a.code(), f = field("from"), t = field("to"), s = field("session"), n = std::to_string(seq), h = std::to_string(hop);
        const std::string text = "zhac-hub-link 1\nevent\n" + f + "\n" + t + "\n" + s + "\n" + n + "\n" + h + "\ndoor";
        uint8_t key[16], m[32];
        char hex[65];
        for (int i = 0; i < 16; i++) sscanf(code.c_str() + 11 + 2 * i, "%2hhx", &key[i]);
        hmac_sha256(key, sizeof key, text.data(), text.size(), m);
        for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", m[i]);
        return "{\"op\":\"event\",\"from\":\"" + f + "\",\"to\":\"" + t + "\",\"session\":\"" + s + "\",\"seq\":" + n + ",\"hop\":" + h +
               ",\"event\":\"door\",\"mac\":\"" + hex + "\"}";
    };
    CHECK(post_b(make(2, 0)) == 400 && post_b(make(2, 9)) == 400 && post_b(make(2, 264)) == 400 && b.got.empty(), "signed right, with a hop count that cannot be");
    CHECK(post_b(make(2, 8)) == 200 && only(b.got, {"a/door@8"}), "  and with one that can");
    CHECK(!has(j.body, x.code().c_str() + 11) && !has(ev, a.code().c_str() + 11), "no message has the key in it");
}

static void test_full() {
    printf("a full group\n");
    std::vector<std::unique_ptr<Hub>> h;
    std::string code;
    for (int i = 0; i < 17; i++) {
        h.push_back(std::make_unique<Hub>(10 + i));
        const std::string name = "h" + std::to_string(i);
        s_now = h[i].get();
        if (!i) { h[0]->core->create("h0"); code = h[0]->code(); }
        else h[i]->core->join(code.c_str(), name.c_str());
        h[i]->save();
        run(1500);
    }
    run(20000);
    CHECK(h[0]->flash.n == kPeersMax && h[16]->flash.n <= kPeersMax, "16 hubs, not 17");
    CHECK(h[16]->flash.n == 0, "  none of the 16 takes the last one, so it does not think it has neighbours");
    CHECK(has(h[16]->state(), "\"error\":\"full\""), "  and the last one is told");
    CHECK(h[0]->state().size() < kStateMax - 200 && h[0]->state().back() == '}', "the state of 15 neighbours fits");
    h[0]->send("*", "all");
    run(3000);
    int got = 0;
    for (auto& x : h) got += (int)x->got.size();
    CHECK(got == (int)kPeersMax, "an event to all 15");
}

int main() {
    if (psa_crypto_init() != PSA_SUCCESS) return 99;
    test_parts();
    test_group();
    test_losses();
    test_silent();
    test_late();
    test_restarts();
    test_addresses();
    test_ports();
    test_under_way();
    test_forged();
    test_full();
    printf("%d mismatches\n", s_fail);
    return s_fail > 99 ? 99 : s_fail;
}
