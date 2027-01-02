// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "wg_conf.h"

#include <cstring>
#include <string_view>
#include <strings.h>

namespace {

using sv = std::string_view;

sv trim(sv s) {
    constexpr sv kSpace = " \t\r";
    const size_t a = s.find_first_not_of(kSpace);
    return a == sv::npos ? sv{} : s.substr(a, s.find_last_not_of(kSpace) - a + 1);
}

bool is(sv a, const char* b) { return a.size() == strlen(b) && !strncasecmp(a.data(), b, a.size()); }

// What stands before `c`; `s` keeps the rest, and is empty after the last piece.
sv cut(sv& s, char c, bool* last = nullptr) {
    const size_t i = s.find(c);
    const sv piece = s.substr(0, i);
    s = i == sv::npos ? sv{} : s.substr(i + 1);
    if (last) *last = i == sv::npos;
    return piece;
}

bool number(sv s, uint32_t max, uint32_t* out) {   // digits only, no longer than the largest value
    uint32_t v = 0;
    if (s.empty() || s.size() > 5) return false;
    for (const char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<uint32_t>(c - '0');
    }
    *out = v;
    return v <= max;
}

// 43 base64 characters and '=': 32 bytes, not all zero.
bool key(sv s, char text[45], uint8_t raw[32]) {
    constexpr sv kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (s.size() != 44 || s[43] != '=') return false;
    uint32_t acc = 0;
    int bits = 0, n = 0;
    uint8_t any = 0;
    for (size_t i = 0; i < 43; i++) {
        const size_t v = kAlphabet.find(s[i]);
        if (v == sv::npos) return false;
        acc = acc << 6 | static_cast<uint32_t>(v);
        bits += 6;
        if (bits < 8) continue;
        bits -= 8;
        const auto b = static_cast<uint8_t>(acc >> bits);
        any |= b;
        if (raw) raw[n] = b;
        n++;
    }
    if (acc & 3 || !any) return false;   // the last character carries two bits too many
    if (text) { memcpy(text, s.data(), 44); text[44] = 0; }
    return true;
}

bool ipv4(sv s, WgNet* out) {   // a.b.c.d or a.b.c.d/n
    bool whole;
    sv ip = cut(s, '/', &whole);
    uint32_t v, len = 32;
    if (!whole && !number(s, 32, &len)) return false;
    out->ip = 0;
    for (int i = 0; i < 4; i++) {
        bool last;
        const sv octet = cut(ip, '.', &last);
        if (octet.size() > 3 || !number(octet, 255, &v) || last != (i == 3)) return false;
        out->ip = out->ip << 8 | v;
    }
    out->mask = len ? ~uint32_t{0} << (32 - len) : 0;
    return true;
}

const char* parse(sv text, WgConf* c) {
    enum { NONE, INTERFACE, PEER } section = NONE;
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    bool peer = false;
    while (!text.empty()) {
        sv line = cut(text, '\n');
        line = trim(cut(line, '#'));
        if (line.empty()) continue;
        if (line.front() == '[') {
            section = is(line, "[Interface]") ? INTERFACE : is(line, "[Peer]") ? PEER : NONE;
            if (section == PEER && peer) return "peers";
            peer |= section == PEER;
            continue;
        }
        const sv name = trim(cut(line, '='));
        sv value = trim(line);
        uint32_t n;
        if (section == INTERFACE && is(name, "PrivateKey")) {
            if (c->private_key[0] || !key(value, c->private_key, nullptr)) return "private_key";
        } else if (section == INTERFACE && is(name, "Address")) {
            for (bool last = false; !last;) {
                const sv a = trim(cut(value, ',', &last));
                if (a.find(':') != sv::npos) continue;   // IPv6
                if (c->address.ip || !ipv4(a, &c->address)) return "address";
                const uint32_t top = c->address.ip >> 24;
                if (!top || top == 127 || top >= 224) return "address";
            }
        } else if (section == INTERFACE && is(name, "MTU")) {
            if (!number(value, 1420, &n) || n < 576) return "mtu";
            c->mtu = static_cast<uint16_t>(n);
        } else if (section == PEER && is(name, "PublicKey")) {
            if (c->public_key[0] || !key(value, c->public_key, nullptr)) return "public_key";
        } else if (section == PEER && is(name, "PresharedKey")) {
            if (c->has_psk || !key(value, nullptr, c->psk)) return "psk";
            c->has_psk = true;
        } else if (section == PEER && is(name, "AllowedIPs")) {
            for (bool last = false; !last;) {
                const sv a = trim(cut(value, ',', &last));
                if (a.find(':') != sv::npos) continue;
                if (c->allowed_count == WgConf::kAllowedMax || !ipv4(a, &c->allowed[c->allowed_count])) return "allowed";
                WgNet& net = c->allowed[c->allowed_count++];
                net.ip &= net.mask;
            }
        } else if (section == PEER && is(name, "Endpoint")) {
            const size_t colon = value.rfind(':');
            if (c->host[0] || colon == sv::npos || !colon || colon >= sizeof c->host || !number(value.substr(colon + 1), 65535, &n) || !n)
                return "endpoint";
            for (const char ch : value.substr(0, colon))
                if (!((ch >= '0' && ch <= '9') || ((ch | 32) >= 'a' && (ch | 32) <= 'z') || ch == '.' || ch == '-')) return "endpoint";
            memcpy(c->host, value.data(), colon);   // the rest is zero already
            c->port = static_cast<uint16_t>(n);
        }
    }
    return !c->private_key[0] ? "private_key" : !c->address.ip ? "address" : !peer ? "peer" : !c->public_key[0] ? "public_key"
         : !c->allowed_count ? "allowed" : !c->host[0] ? "endpoint" : nullptr;
}

}  // namespace

const char* wg_conf_parse(const char* text, size_t len, WgConf* out) {
    *out = {};
    const char* e = parse({text, len}, out);
    if (e) memset(out, 0, sizeof *out);
    return e;
}

bool wg_conf_routes(const WgConf& c, uint32_t ip) {
    const auto in = [ip](const WgNet& n) { return n.mask >= 0xFF000000 && (ip & n.mask) == (n.ip & n.mask); };
    if (in(c.address)) return true;
    for (size_t i = 0; i < c.allowed_count; i++)
        if (in(c.allowed[i])) return true;
    return false;
}
