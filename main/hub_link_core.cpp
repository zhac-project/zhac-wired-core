// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "hub_link_core.h"

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ArduinoJson.h"
#include "psa/crypto.h"

namespace hublink {

namespace {

constexpr char kCodePrefix[] = "zhac-group-";
constexpr size_t kPrefixLen = sizeof(kCodePrefix) - 1;
static_assert(kPrefixLen + 32 + 1 == kCodeMax);
constexpr size_t kTextMax = 256;   // the fields a mac covers: at most about 140 bytes

void to_hex(const uint8_t* in, size_t n, char* out) {
    for (size_t i = 0; i < n; i++) snprintf(out + 2 * i, 3, "%02x", in[i]);
}

int hex_digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

// Exactly 2n lower-case hex digits.
bool from_hex(const char* s, uint8_t* out, size_t n) {
    if (!s || strlen(s) != 2 * n) return false;
    for (size_t i = 0; i < n; i++) {
        const int h = hex_digit(s[2 * i]), l = hex_digit(s[2 * i + 1]);
        if (h < 0 || l < 0) return false;
        out[i] = static_cast<uint8_t>(h << 4 | l);
    }
    return true;
}

bool session_from(const char* s, uint64_t* out) {
    uint8_t b[8];
    if (!from_hex(s, b, sizeof b)) return false;
    *out = 0;
    for (uint8_t x : b) *out = *out << 8 | x;
    return true;
}

bool event_ok(const char* s) {
    const size_t n = s ? strlen(s) : 0;
    if (n == 0 || n > kEventMax) return false;
    for (; *s; s++) if (static_cast<uint8_t>(*s) <= 0x20 || *s == 0x7f || *s == '"' || *s == '\\') return false;
    return true;
}

// An address a hub can have: not 0.x, not loopback, not multicast or broadcast.
bool ip_ok(uint32_t ip) {
    const uint8_t first = reinterpret_cast<const uint8_t*>(&ip)[0];
    return first != 0 && first != 127 && first < 224;
}

constexpr size_t kAddrText = 22;   // "255.255.255.255:65535", NUL
void addr_text(const Addr& at, char out[kAddrText]) {
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&at.ip);
    const int n = snprintf(out, kAddrText, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    if (at.port != 80) snprintf(out + n, kAddrText - n, ":%u", at.port);
}

void id_hex(const Id& id, char out[13]) { to_hex(id.b, sizeof id.b, out); }

int error(char* out, size_t cap, int status, const char* word) {
    snprintf(out, cap, "{\"error\":\"%s\"}", word);
    return status;
}

// The signed texts, the same on both sides. The kind comes first, so no message can stand in for another kind.
void hello_text(char* t, const char* from, const char* name, const char* nonce) {
    snprintf(t, kTextMax, "zhac-hub-link 1\nhello\n%s\n%s\n%s", from, name, nonce);
}
void hello_ok_text(char* t, const char* asker, const char* nonce, const char* id, const char* name, uint64_t session, uint32_t seq) {
    snprintf(t, kTextMax, "zhac-hub-link 1\nhello-ok\n%s\n%s\n%s\n%s\n%016" PRIx64 "\n%" PRIu32, asker, nonce, id, name, session, seq);
}
void event_text(char* t, const char* from, const char* to, uint64_t session, uint32_t seq, unsigned hop, const char* event) {
    snprintf(t, kTextMax, "zhac-hub-link 1\nevent\n%s\n%s\n%016" PRIx64 "\n%" PRIu32 "\n%u\n%s", from, to, session, seq, hop, event);
}
void event_ok_text(char* t, const char* from, const char* to, uint64_t session, uint32_t seq) {
    snprintf(t, kTextMax, "zhac-hub-link 1\nevent-ok\n%s\n%s\n%016" PRIx64 "\n%" PRIu32, from, to, session, seq);
}

}  // namespace

bool hmac_sha256(const uint8_t* key, size_t key_len, const char* text, size_t n, uint8_t out[32]) {
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&a, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&a, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    psa_key_id_t k = 0;
    if (psa_import_key(&a, key, key_len, &k) != PSA_SUCCESS) return false;
    size_t len = 0;
    const psa_status_t s = psa_mac_compute(k, PSA_ALG_HMAC(PSA_ALG_SHA_256), reinterpret_cast<const uint8_t*>(text), n, out, 32, &len);
    psa_destroy_key(k);
    return s == PSA_SUCCESS && len == 32;
}

bool name_ok(const char* s) {
    if (!s || *s < 'a' || *s > 'z') return false;
    size_t n = 0;
    for (; s[n]; n++)
        if (n == kNameMax || !((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= '0' && s[n] <= '9') || s[n] == '_' || s[n] == '-')) return false;
    return true;
}

bool parse_id(const char* hex, Id* out) { return from_hex(hex, out->b, sizeof out->b); }

bool parse_addr(const char* s, Addr* at) {
    unsigned v[4], port = 80;
    int used = 0;
    if (!s || sscanf(s, " %3u.%3u.%3u.%3u%n", &v[0], &v[1], &v[2], &v[3], &used) != 4) return false;
    s += used;
    if (*s == ':') {
        if (!isdigit(static_cast<unsigned char>(s[1])) || sscanf(s, ":%5u%n", &port, &used) != 1 || !port || port > 65535) return false;
        s += used;
    }
    while (isspace(static_cast<unsigned char>(*s))) s++;
    if (*s) return false;
    uint8_t b[4];
    for (int i = 0; i < 4; i++) {
        if (v[i] > 255) return false;
        b[i] = static_cast<uint8_t>(v[i]);
    }
    memcpy(&at->ip, b, 4);
    at->port = static_cast<uint16_t>(port);
    return ip_ok(at->ip);
}

size_t stored_size(const Stored& s) {
    return std::all_of(std::begin(s.port), std::end(s.port), [](uint16_t p) { return p == 0; }) ? kStoredShort : sizeof s;
}

const char* err_word(Err e) {
    switch (e) {
    case Err::NONE:        return "";
    case Err::NO_GROUP:    return "no_group";
    case Err::IN_GROUP:    return "in_group";
    case Err::BAD_NAME:    return "bad_name";
    case Err::BAD_CODE:    return "bad_code";
    case Err::BAD_IP:      return "bad_ip";
    case Err::UNKNOWN_HUB: return "unknown_hub";
    case Err::NAME_TAKEN:  return "name_taken";
    case Err::FULL:        return "full";
    case Err::NO_ANSWER:   return "no_answer";
    case Err::OTHER_GROUP: return "other_group";
    case Err::NOT_A_HUB:   return "not_a_hub";
    case Err::SELF:        return "self";
    }
    return "?";
}

// ── small helpers ────────────────────────────────────────────────────────

void Core::logf(bool warning, const char* fmt, ...) const {
    char t[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    hooks_.log(warning, t);
}

Core::Peer* Core::by_id(const Id& id) {
    for (size_t i = 0; i < n_; i++) if (peer_[i].id == id) return &peer_[i];
    return nullptr;
}

int Core::by_name(const char* name) const {
    for (size_t i = 0; i < n_; i++) if (!strcmp(peer_[i].name, name)) return static_cast<int>(i);
    return -1;
}

// Whether `owner` may go by `name` here: neither this hub nor another neighbour does.
bool Core::name_free(const char* name, const Id& owner) const {
    if (!strcmp(name, name_)) return owner == id_;
    const int i = by_name(name);
    return i < 0 || peer_[i].id == owner;
}

// Whether this hub's session is at most `max` old.
bool Core::session_ok(int64_t now, int64_t max) const { return session_ && now - session_ms_ <= max; }

void Core::ask(Addr at) {
    if (!ip_ok(at.ip) || n_ask_ == std::size(ask_)) return;
    for (size_t i = 0; i < n_ask_; i++) if (ask_[i] == at) return;
    ask_[n_ask_++] = at;
}

void Core::drop(size_t i) {
    std::move(out_ + i + 1, out_ + n_out_, out_ + i);
    n_out_--;
}

bool Core::mac(const char* text, char out[65]) const {
    uint8_t m[32];
    if (!hmac_sha256(key_, sizeof key_, text, strlen(text), m)) return false;
    to_hex(m, sizeof m, out);
    return true;
}

bool Core::mac_ok(const char* text, const char* got) const {
    char want[65];
    if (!got || strlen(got) != 64 || !mac(text, want)) return false;
    uint8_t diff = 0;   // no early exit: the time tells nothing
    for (int i = 0; i < 64; i++) diff |= static_cast<uint8_t>(want[i]) ^ static_cast<uint8_t>(got[i]);
    return diff == 0;
}

// ── the group ────────────────────────────────────────────────────────────

void Core::begin(const Hooks& h, const Stored& s, uint16_t port) {
    hooks_ = h;
    port_ = port;
    if (s.ver != kStoredVer || s.n > kPeersMax || !name_ok(s.name)) return;
    s_ver_ = kStoredVer;
    memcpy(key_, s.key, sizeof key_);
    id_ = s.id;
    memcpy(name_, s.name, sizeof name_);
    for (size_t i = 0; i < s.n; i++) {
        uint32_t ip;
        memcpy(&ip, s.hub[i].ip, 4);
        if (!name_ok(s.hub[i].name) || !ip_ok(ip)) continue;
        Peer& p = peer_[n_++];
        p.id = s.hub[i].id;
        memcpy(p.name, s.hub[i].name, sizeof p.name);
        p.at = {ip, s.port[i] ? s.port[i] : uint16_t{80}};
    }
}

bool Core::take_changed(Stored* out) {
    if (!changed_) return false;
    changed_ = false;
    *out = Stored{};
    if (!in_group()) return true;
    out->ver = kStoredVer;
    memcpy(out->key, key_, sizeof key_);
    out->id = id_;
    memcpy(out->name, name_, sizeof name_);
    out->n = static_cast<uint8_t>(n_);
    for (size_t i = 0; i < n_; i++) {
        out->hub[i].id = peer_[i].id;
        memcpy(out->hub[i].name, peer_[i].name, sizeof peer_[i].name);
        memcpy(out->hub[i].ip, &peer_[i].at.ip, 4);
        out->port[i] = peer_[i].at.port == 80 ? 0 : peer_[i].at.port;
    }
    return true;
}

void Core::start_group(const uint8_t key[16], const char* name) {
    s_ver_ = kStoredVer;
    group_++;
    memcpy(key_, key, sizeof key_);
    hooks_.random(id_.b, sizeof id_.b);
    snprintf(name_, sizeof name_, "%s", name);
    changed_ = true;
    search();
}

Err Core::create(const char* name) {
    if (in_group()) return Err::IN_GROUP;
    if (!name_ok(name)) return Err::BAD_NAME;
    uint8_t key[16];
    hooks_.random(key, sizeof key);
    start_group(key, name);
    return Err::NONE;
}

Err Core::join(const char* code, const char* name) {
    if (in_group()) return Err::IN_GROUP;
    if (!name_ok(name)) return Err::BAD_NAME;
    char c[kCodeMax];   // trimmed, lower case
    size_t n = 0;
    while (code && isspace(static_cast<unsigned char>(*code))) code++;
    for (; code && *code && n < sizeof c - 1; code++) c[n++] = static_cast<char>(tolower(static_cast<unsigned char>(*code)));
    c[n] = 0;
    while (code && isspace(static_cast<unsigned char>(*code))) code++;
    uint8_t key[16];
    if (!code || *code || strncmp(c, kCodePrefix, kPrefixLen) || !from_hex(c + kPrefixLen, key, sizeof key)) return Err::BAD_CODE;
    start_group(key, name);
    return Err::NONE;
}

void Core::leave() {
    if (!in_group()) return;
    s_ver_ = 0;
    group_++;
    memset(key_, 0, sizeof key_);
    id_ = Id{};
    name_[0] = 0;
    n_ = n_out_ = n_ask_ = 0;
    search_ = busy_ = false;
    note_ = Err::NONE;
    changed_ = true;
}

Err Core::rename(const char* name) {
    if (!in_group()) return Err::NO_GROUP;
    if (!name_ok(name)) return Err::BAD_NAME;
    if (!name_free(name, id_)) return Err::NAME_TAKEN;
    snprintf(name_, sizeof name_, "%s", name);
    changed_ = true;
    return search();   // the hello tells the others
}

Err Core::remove(const char* name) {
    if (!in_group()) return Err::NO_GROUP;
    const int i = name ? by_name(name) : -1;
    if (i < 0) return Err::UNKNOWN_HUB;
    for (size_t j = n_out_; j-- > 0;) if (out_[j].to == peer_[i].id) drop(j);
    std::move(peer_ + i + 1, peer_ + n_, peer_ + i);
    n_--;
    session_ = 0;   // the last number taken from it is forgotten: what was signed for this session must not count again
    changed_ = true;
    return Err::NONE;
}

Err Core::add(const char* addr) {
    Addr v;
    if (!in_group()) return Err::NO_GROUP;
    if (!parse_addr(addr, &v)) return Err::BAD_IP;
    note_ = Err::NONE;
    ask(v);
    return Err::NONE;
}

Err Core::search() {
    if (!in_group()) return Err::NO_GROUP;
    note_ = Err::NONE;
    search_ = true;
    search_due_ = 0;
    for (size_t i = 0; i < n_; i++) peer_[i].greet = true;
    return Err::NONE;
}

Err Core::code(char out[kCodeMax]) const {
    out[0] = 0;
    if (!in_group()) return Err::NO_GROUP;
    memcpy(out, kCodePrefix, kPrefixLen);
    to_hex(key_, sizeof key_, out + kPrefixLen);
    return Err::NONE;
}

void Core::advert(char id[13], char group[9]) const {
    static constexpr char kText[] = "zhac-hub-link 1\ngroup";
    uint8_t m[32] = {};
    hmac_sha256(key_, sizeof key_, kText, sizeof kText - 1, m);
    id_hex(id_, id);
    to_hex(m, 4, group);
}

// Every text in it is a checked name, an address or a fixed word: nothing to escape.
size_t Core::state_json(char* out, size_t cap, int64_t now) const {
    size_t n = 0;
    auto put = [&](const char* fmt, auto... a) {
        const int k = snprintf(out + n, cap - n, fmt, a...);
        n = std::min(cap - 1, n + static_cast<size_t>(std::max(k, 0)));
    };
    if (!in_group()) {
        put("%s", "{\"group\":false}");
        return n;
    }
    bool looking = search_ || busy_ || n_ask_;
    for (size_t i = 0; i < n_; i++) looking |= peer_[i].greet;
    char at[kAddrText];
    put("{\"group\":true,\"name\":\"%s\",\"searching\":%s,\"hubs\":[", name_, looking ? "true" : "false");
    for (size_t i = 0; i < n_; i++) {
        const Peer& p = peer_[i];
        addr_text(p.at, at);
        put("%s{\"name\":\"%s\",\"ip\":\"%s\",\"up\":%s,\"error\":\"%s\",\"lost\":%" PRIu32, i ? "," : "", p.name, at,
            p.seen == Seen::NEVER ? "null" : p.seen == Seen::UP ? "true" : "false", err_word(p.err), p.lost);
        if (p.ok_ms) put(",\"ago_s\":%lld", static_cast<long long>((now - p.ok_ms) / 1000));
        put("%s", "}");
    }
    put("%s", "]");
    if (note_ != Err::NONE) {
        addr_text(note_at_, at);
        put(",\"note\":{\"ip\":\"%s\",\"error\":\"%s\"}", at, err_word(note_));
    }
    put("%s", "}");
    return n;
}

// ── events from this hub's rules ─────────────────────────────────────────

bool Core::check(const char* hub, char* why, size_t cap) const {
    if (!in_group()) snprintf(why, cap, "this hub is in no group (Settings > Neighbour hubs)");
    else if (!strcmp(hub, "*") || by_name(hub) >= 0) return true;
    else if (!strcmp(hub, name_)) snprintf(why, cap, "'%s' is this hub: use event <name>", hub);
    else snprintf(why, cap, "no neighbour hub named '%.15s'", hub);
    return false;
}

bool Core::send(const char* hub, const char* event, uint8_t hop, int64_t now, char* why, size_t cap) {
    if (!check(hub, why, cap)) return false;
    const bool all = !strcmp(hub, "*");
    if (!event_ok(event) || hop < 1 || hop > kHopsMax) { snprintf(why, cap, "not an event"); return false; }
    if (all && !n_) { snprintf(why, cap, "no neighbour hubs yet"); return false; }
    if (n_out_ + (all ? n_ : 1) > kOutMax) { snprintf(why, cap, "too many events are waiting"); return false; }
    for (size_t i = 0; i < n_; i++) {
        if (!all && strcmp(peer_[i].name, hub)) continue;
        Out& o = out_[n_out_++];
        o = Out{};
        o.no = ++no_;
        o.to = peer_[i].id;
        snprintf(o.event, sizeof o.event, "%s", event);
        o.hop = hop;
        o.born = o.due = now;
    }
    return true;
}

// ── messages from other hubs ─────────────────────────────────────────────

int Core::handle(const char* body, size_t n, uint32_t from_ip, int64_t now, char* out, size_t cap) {
    if (!in_group()) return error(out, cap, 403, "group");
    JsonDocument d;
    if (deserializeJson(d, body, n)) return error(out, cap, 400, "bad");
    const char *op = d["op"], *from = d["from"], *m = d["mac"];
    Id id;
    if (!op || !m || !parse_id(from, &id)) return error(out, cap, 400, "bad");
    if (!strcmp(op, "hello")) {
        const int port = d["port"].isNull() ? 80 : d["port"] | 0;
        if (port < 1 || port > 65535) return error(out, cap, 400, "bad");
        return on_hello(from, d["name"], d["nonce"], m, {from_ip, static_cast<uint16_t>(port)}, now, out, cap);
    }
    if (strcmp(op, "event")) return error(out, cap, 400, "bad");

    const char *to = d["to"], *event = d["event"];
    Id dst;
    uint64_t session;
    const uint32_t seq = d["seq"] | 0u, hop = d["hop"] | 0u;
    if (!parse_id(to, &dst) || !session_from(d["session"], &session) || !seq || !hop || hop > kHopsMax || !event_ok(event))
        return error(out, cap, 400, "bad");
    char text[kTextMax], sig[65];
    event_text(text, from, to, session, seq, hop, event);
    if (!mac_ok(text, m)) return error(out, cap, 403, "group");
    if (dst != id_) return error(out, cap, 409, "other");   // this address was another hub's
    Peer* p = by_id(id);
    if (!p || session != session_ || !session_ok(now, 2 * kSessionMs) || seq < p->taken) return error(out, cap, 409, "hello");
    event_ok_text(text, from, to, session, seq);
    if (!mac(text, sig)) return error(out, cap, 500, "crypto");
    if (seq > p->taken) {   // else the answer to it got lost: the same answer again
        p->taken = seq;
        p->seen = Seen::UP;
        p->err = Err::NONE;
        p->ok_ms = now;
        char name[kNameMax + 1 + kEventMax + 1];
        snprintf(name, sizeof name, "%s/%s", p->name, event);
        hooks_.raise(name, static_cast<uint8_t>(hop));
    }
    snprintf(out, cap, "{\"ok\":true,\"mac\":\"%s\"}", sig);
    return 200;
}

int Core::on_hello(const char* from, const char* name, const char* nonce, const char* m, Addr at, int64_t now, char* out,
                   size_t cap) {
    uint8_t raw[16];
    Id id;
    parse_id(from, &id);
    if (!name_ok(name) || !from_hex(nonce, raw, sizeof raw)) return error(out, cap, 400, "bad");
    char text[kTextMax], sig[65], me[13];
    hello_text(text, from, name, nonce);
    if (!mac_ok(text, m)) return error(out, cap, 403, "group");
    if (id == id_) return error(out, cap, 409, "self");
    if (!name_free(name, id)) return error(out, cap, 409, "name_taken");
    Peer* p = by_id(id);
    if (!p && n_ == kPeersMax) return error(out, cap, 409, "full");
    // Nothing is stored here: this may be an old message sent again from anywhere. Ask that address who it is.
    // One address of a computer at a time: a list full of ports would leave no room for an address the user types in.
    const bool asking = std::any_of(ask_, ask_ + n_ask_, [&](const Addr& w) { return w.ip == at.ip; });
    if (!p || !(p->at == at) || strcmp(p->name, name)) { if (!asking) ask(at); }
    else if (p->seen != Seen::UP) p->greet = true;
    if (!session_ok(now, kSessionMs)) {
        hooks_.random(&session_, sizeof session_);
        if (!session_) session_ = 1;
        session_ms_ = now;
    }
    const uint32_t taken = p ? p->taken : 0;
    id_hex(id_, me);
    hello_ok_text(text, from, nonce, me, name_, session_, taken);
    if (!mac(text, sig)) return error(out, cap, 500, "crypto");
    snprintf(out, cap, "{\"id\":\"%s\",\"name\":\"%s\",\"session\":\"%016" PRIx64 "\",\"seq\":%" PRIu32 ",\"mac\":\"%s\"}", me, name_,
             session_, taken, sig);
    return 200;
}

// ── what the task does ───────────────────────────────────────────────────

void Core::hello(Addr at, Job* job) {
    job->kind = Job::HELLO;
    job->at = at;
    uint8_t raw[16];
    hooks_.random(raw, sizeof raw);
    to_hex(raw, sizeof raw, job->nonce);
    char text[kTextMax], sig[65] = "", me[13], port[16] = "";
    id_hex(id_, me);
    hello_text(text, me, name_, job->nonce);
    mac(text, sig);
    if (port_ != 80) snprintf(port, sizeof port, ",\"port\":%u", port_);
    snprintf(job->body, sizeof job->body, "{\"op\":\"hello\",\"from\":\"%s\",\"name\":\"%s\",\"nonce\":\"%s\",\"mac\":\"%s\"%s}", me, name_,
             job->nonce, sig, port);
}

static void until(int64_t t, int64_t now, Job* job) { job->wait_ms = std::clamp<int64_t>(t - now, 1, job->wait_ms); }

void Core::next(int64_t now, Job* job) {
    *job = Job{};
    job->group = group_;
    job->wait_ms = 60000;
    if (!in_group()) return;
    for (size_t i = 0; i < n_out_;) {
        const Out& o = out_[i];
        if (now - o.born < kEventLifeMs) { until(o.born + kEventLifeMs, now, job); i++; continue; }
        if (Peer* p = by_id(o.to)) {
            p->lost++;
            logf(true, "event %s did not reach %s: %s", o.event, p->name, p->err == Err::NONE ? "no time" : err_word(p->err));
        }
        drop(i);
    }
    // A hub that did not answer last time costs 1.5 s a try: its events wait for all the rest, also for what finds a hub
    // that has another address now.
    if (next_event(false, now, job) || next_hello(now, job)) return;
    next_event(true, now, job);
}

// The next event for a hub that did not answer last time (`down`), or for one of the others.
bool Core::next_event(bool down, int64_t now, Job* job) {
    Out* o = nullptr;   // the one due longest: two silent hubs must not take all the turns
    for (size_t i = 0; i < n_out_; i++) {
        Out& e = out_[i];
        // One hub's events go in their order: only its first one is due.
        if ((by_id(e.to)->seen == Seen::DOWN) != down || std::any_of(out_, out_ + i, [&](const Out& x) { return x.to == e.to; })) continue;
        if (e.due > now) until(e.due, now, job);
        else if (!o || e.due < o->due) o = &e;
    }
    if (!o) return false;
    Peer* p = by_id(o->to);
    job->known = true;
    job->to = p->id;
    if (!p->session) { hello(p->at, job); return true; }
    if (!o->seq) o->seq = ++p->sent;
    char text[kTextMax], sig[65] = "", me[13], to[13];
    id_hex(id_, me);
    id_hex(p->id, to);
    event_text(text, me, to, p->session, o->seq, o->hop, o->event);
    mac(text, sig);
    job->kind = Job::EVENT;
    job->at = p->at;
    job->no = o->no;
    snprintf(job->body, sizeof job->body, "{\"op\":\"event\",\"from\":\"%s\",\"to\":\"%s\",\"session\":\"%016" PRIx64
             "\",\"seq\":%" PRIu32 ",\"hop\":%u,\"event\":\"%s\",\"mac\":\"%s\"}", me, to, p->session, o->seq, o->hop, o->event, sig);
    return true;
}

bool Core::next_hello(int64_t now, Job* job) {
    if (n_ask_) {
        const Addr at = ask_[0];
        std::move(ask_ + 1, ask_ + n_ask_, ask_);
        n_ask_--;
        hello(at, job);
        return true;
    }
    for (size_t i = 0; i < n_; i++) {
        if (!peer_[i].greet) continue;
        peer_[i].greet = false;
        job->known = true;
        job->to = peer_[i].id;
        hello(peer_[i].at, job);
        return true;
    }
    if (!search_) return false;
    if (now < search_due_) { until(search_due_, now, job); return false; }
    search_ = false;
    busy_ = true;
    search_due_ = now + kSearchGapMs;
    job->kind = Job::SEARCH;
    return true;
}

void Core::found(const Found* f, size_t n) {
    busy_ = false;
    if (!in_group()) return;
    for (size_t i = 0; i < n; i++) {
        if (f[i].id == id_) continue;
        const Peer* p = by_id(f[i].id);
        // One with two addresses (cable and Wi-Fi) stays at the one it is known by, while it answers there.
        const bool there = p && p->seen != Seen::DOWN && std::any_of(f, f + n, [&](const Found& x) { return x.id == p->id && x.at == p->at; });
        if (!there) ask(f[i].at);
    }
}

void Core::failed(Peer& p, Err e, int64_t now) {
    p.err = e;
    const bool there = e == Err::NAME_TAKEN || e == Err::FULL;   // it answers, and refuses
    p.seen = there ? Seen::UP : Seen::DOWN;
    if (!there) search_ = true;   // its address may be another one now
    for (size_t i = 0; i < n_out_; i++) if (out_[i].to == p.id) { out_[i].due = now + kRetryMs; break; }
}

// The signed answer to this hub's hello: only this stores, moves or renames a neighbour.
void Core::met(const Job& job, const Id& id, const char* name, uint64_t session, uint32_t seq, int64_t now) {
    if (note_at_ == job.at) note_ = Err::NONE;
    if (job.known && job.to != id)
        if (Peer* gone = by_id(job.to)) failed(*gone, Err::NOT_A_HUB, now);   // its address is this other hub's now
    Peer* p = by_id(id);
    const bool free = id != id_ && name_free(name, id);
    if (!p) {
        const Err e = id == id_ ? Err::SELF : !free ? Err::NAME_TAKEN : n_ == kPeersMax ? Err::FULL : Err::NONE;
        if (e != Err::NONE) { note_at_ = job.at; note_ = e; return; }
        p = &peer_[n_++];
        *p = Peer{};
        p->id = id;
    }
    char at[kAddrText];
    addr_text(job.at, at);
    if (free && strcmp(p->name, name)) {
        if (p->name[0]) logf(false, "neighbour hub %s is now called %s", p->name, name);
        else logf(false, "neighbour hub %s at %s", name, at);
        snprintf(p->name, sizeof p->name, "%s", name);
        changed_ = true;
    }
    if (!(p->at == job.at)) {
        if (p->at.ip) logf(false, "neighbour hub %s is now at %s", p->name, at);
        p->at = job.at;
        changed_ = true;
    }
    p->seen = Seen::UP;
    p->err = free ? Err::NONE : Err::NAME_TAKEN;
    p->ok_ms = now;
    const bool same = p->session == session;
    p->session = session;
    p->sent = same ? std::max(p->sent, seq) : seq;
    for (size_t i = 0; i < n_out_; i++) {
        if (!(out_[i].to == id)) continue;
        if (out_[i].seq && seq >= out_[i].seq) { drop(i); break; }   // it had arrived, only the answer had not
        if (!same) out_[i].seq = 0;
        if (!out_[i].asked_hello) out_[i].due = now;
        break;
    }
}

void Core::done(const Job& job, int status, const char* answer, size_t n, int64_t now) {
    if (job.group != group_ || !in_group()) return;
    JsonDocument d;
    if (status && deserializeJson(d, answer, n)) d.clear();
    const char *word = d["error"] | "", *m = d["mac"];
    const bool silent = !status || status == 503;   // 503: that hub is in safe mode
    Peer* p = job.known ? by_id(job.to) : nullptr;
    if (job.known && !p) return;   // removed meanwhile
    char text[kTextMax], me[13];
    id_hex(id_, me);

    if (job.kind == Job::EVENT) {
        const size_t i = static_cast<size_t>(std::find_if(out_, out_ + n_out_, [&](const Out& o) { return o.no == job.no; }) - out_);
        if (i == n_out_) return;
        char to[13];
        id_hex(p->id, to);
        event_ok_text(text, me, to, p->session, out_[i].seq);
        if (status == 200 && mac_ok(text, m)) {
            p->seen = Seen::UP;
            p->err = Err::NONE;
            p->ok_ms = now;
            drop(i);
        } else if (status == 409 && !strcmp(word, "hello")) {
            // It started again, or does not know this hub (yet): the hello before the next try settles both. At once the
            // first time; when that did not help, it is still asking back.
            p->session = 0;
            out_[i].due = out_[i].asked_hello ? now + kRetryMs : now;
            out_[i].asked_hello = true;
        } else {
            failed(*p, silent ? Err::NO_ANSWER : status == 403 && !strcmp(word, "group") ? Err::OTHER_GROUP : Err::NOT_A_HUB, now);
        }
        return;
    }

    const char *id_text = d["id"], *name = d["name"];
    Id id;
    uint64_t session;
    Err e = silent ? Err::NO_ANSWER : Err::NOT_A_HUB;
    if (status == 200 && parse_id(id_text, &id) && name_ok(name) && session_from(d["session"], &session) && session) {
        const uint32_t seq = d["seq"] | 0u;
        hello_ok_text(text, me, job.nonce, id_text, name, session, seq);
        if (mac_ok(text, m)) return met(job, id, name, session, seq, now);
        e = Err::OTHER_GROUP;
    } else if (status == 403 && !strcmp(word, "group")) {
        e = Err::OTHER_GROUP;
    } else if (status == 409) {
        for (const Err x : {Err::SELF, Err::NAME_TAKEN, Err::FULL}) if (!strcmp(word, err_word(x))) e = x;
    }
    if (p) return failed(*p, e, now);
    note_at_ = job.at;
    note_ = e;
}

}  // namespace hublink
