// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "wg_conf.h"

static int fails = 0;
static void check(bool ok, const char* what) { if (!ok) { fails++; printf("FAIL: %s\n", what); } }

// Throwaway test keys: 32 bytes of 0x01, 0x02 and 0x03.
#define K1 "AQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQE="
#define K2 "AgICAgICAgICAgICAgICAgICAgICAgICAgICAgICAgI="
#define K3 "AwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwMDAwM="

static const char* parse(const std::string& s, WgConf* c) {   // the exact bytes on the heap: ASan sees a read past them
    std::unique_ptr<char[]> p(new char[s.size()]);
    memcpy(p.get(), s.data(), s.size());
    return wg_conf_parse(p.get(), s.size(), c);
}
static void err(const std::string& s, const char* want, const char* what) {
    WgConf c;
    memset(&c, 0xAA, sizeof c);
    const char* e = parse(s, &c);
    const bool ok = e && !strcmp(e, want);
    if (!ok) printf("  got %s, want %s\n", e ? e : "(accepted)", want);
    check(ok, what);
    check(!c.private_key[0] && !c.has_psk && !c.psk[0], "no key is left after an error");
}
static std::string with(std::string s, const std::string& a, const std::string& b) {
    const size_t i = s.find(a);
    if (i == std::string::npos) { fails++; printf("FAIL: the test text has no '%s'\n", a.c_str()); return s; }
    return s.replace(i, a.size(), b);
}

int main() {
    const std::string good =
        "[Interface]\nPrivateKey = " K1 "\nAddress = 10.8.0.5/24\nDNS = 1.1.1.1\n\n"
        "[Peer]\nPublicKey = " K2 "\nPresharedKey = " K3 "\nAllowedIPs = 10.8.0.0/24, 192.168.50.7/24\n"
        "Endpoint = vpn.example.org:51820\nPersistentKeepalive = 0\n";
    WgConf c;
    check(!parse(good, &c), "a server's usual file is taken");
    check(!strcmp(c.private_key, K1) && !strcmp(c.public_key, K2), "both keys as written");
    check(c.has_psk && c.psk[0] == 3 && c.psk[31] == 3, "the preshared key as bytes");
    check(c.address.ip == 0x0A080005 && c.address.mask == 0xFFFFFF00, "the hub's address and mask");
    check(c.allowed_count == 2 && c.allowed[0].ip == 0x0A080000 && c.allowed[1].ip == 0xC0A83200, "AllowedIPs, host bits cleared");
    check(!strcmp(c.host, "vpn.example.org") && c.port == 51820 && c.mtu == 0, "the endpoint; no MTU given");

    check(!parse(with(good, "PresharedKey = " K3 "\n", ""), &c) && !c.has_psk, "no preshared key");
    check(!parse(with(good, "Address = 10.8.0.5/24", "address=10.8.0.5"), &c) && c.address.mask == 0xFFFFFFFF, "any case, no spaces, no mask = /32");
    check(!parse(with(good, "Address = 10.8.0.5/24", "Address = fd00::5/64, 10.8.0.5/32"), &c) && c.address.ip == 0x0A080005, "an IPv6 address beside it");
    check(!parse(with(good, "Address = 10.8.0.5/24", "Address = 10.8.0.5/24\nMTU = 1380"), &c) && c.mtu == 1380, "MTU");
    check(!parse(with(good, "10.8.0.0/24, 192.168.50.7/24", "0.0.0.0/0, ::/0"), &c) && c.allowed_count == 1 && !c.allowed[0].mask, "everything, IPv6 passed over");
    check(!parse(with(good, "AllowedIPs = 10.8.0.0/24, 192.168.50.7/24", "AllowedIPs = 10.8.0.0/24\nAllowedIPs = 10.9.0.0/16"), &c) && c.allowed_count == 2, "AllowedIPs on two lines");
    std::string crlf;
    for (char ch : "# from the server\r\n" + good) { if (ch == '\n') crlf += '\r'; crlf += ch; }
    check(!parse(crlf, &c), "Windows line ends and a comment");
    check(!parse(with(good, "10.8.0.5/24\n", "10.8.0.5/24  # the hub\n"), &c) && c.address.ip == 0x0A080005, "a comment after a value");
    check(!parse(good.substr(0, good.size() - 1), &c), "no line end at the end");
    check(!parse("\xEF\xBB\xBF" + good, &c), "a byte order mark");

    parse(good, &c);
    check(wg_conf_routes(c, 0x0A080001) && wg_conf_routes(c, 0xC0A83263), "the tunnel's subnet and an allowed range go into the tunnel");
    check(!wg_conf_routes(c, 0x08080808) && !wg_conf_routes(c, 0x0A090001), "nothing else does");
    parse(with(good, "10.8.0.0/24, 192.168.50.7/24", "0.0.0.0/0"), &c);
    check(wg_conf_routes(c, 0x0A080001) && !wg_conf_routes(c, 0x08080808), "0.0.0.0/0 is not the hub's way out");
    parse(with(good, "10.8.0.0/24, 192.168.50.7/24", "0.0.0.0/1, 128.0.0.0/1"), &c);
    check(wg_conf_routes(c, 0x0A080001) && !wg_conf_routes(c, 0x08080808) && !wg_conf_routes(c, 0xCB007105), "nor are its two halves");
    parse(with(good, "10.8.0.0/24, 192.168.50.7/24", "10.0.0.0/8"), &c);
    check(wg_conf_routes(c, 0x0AFF0001), "a whole private network is");
    check(!wg_conf_routes(WgConf{}, 0) && !wg_conf_routes(WgConf{}, 0x08080808), "no file, no route");

    err("", "private_key", "nothing");
    err(with(good, "PrivateKey = " K1 "\n", ""), "private_key", "no private key");
    err(with(good, K1, "AQEB"), "private_key", "a short key");
    err(with(good, K1, K1 "A"), "private_key", "a long key");
    err(with(good, K1, "AQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQF="), "private_key", "bits after the 32 bytes");
    err(with(good, K1, "AQEBAQEBAQEB*QEBAQEBAQEBAQEBAQEBAQEBAQEBAQE="), "private_key", "not base64");
    err(with(good, K1, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="), "private_key", "an all-zero key");
    err(with(good, K2, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="), "public_key", "an all-zero server key");
    err(with(good, "PublicKey = " K2 "\n", ""), "public_key", "no server key");
    err(with(good, K3, "x"), "psk", "a bad preshared key");
    err(good.substr(0, good.find("[Peer]")), "peer", "no server at all");
    err(good + "[Peer]\nPublicKey = " K3 "\n", "peers", "two servers");
    err(with(good, "Address = 10.8.0.5/24\n", ""), "address", "no address");
    err(with(good, "10.8.0.5/24", "fd00::5/64"), "address", "IPv6 only");
    for (const char* a : {"10.8.0.256/24", "10.8.0/24", "10.8.0.5/33", "10.8.0.5/", "10.8.0.5/2x", "0.0.0.0/0", "127.0.0.1/8", "224.0.0.1/24", "10.8.0.05555/24"})
        err(with(good, "10.8.0.5/24", a), "address", a);
    err(with(good, "10.8.0.5/24", "10.8.0.5/24, 10.9.0.5/24"), "address", "two addresses");
    for (const char* a : {"10.8.0.0/24, 10.9.0.0/24, 10.10.0.0/24", "::/0", "", "10.8.0.0/24,,", "home/24"})
        err(with(good, "10.8.0.0/24, 192.168.50.7/24", a), "allowed", *a ? a : "empty AllowedIPs");
    err(with(good, "AllowedIPs = 10.8.0.0/24, 192.168.50.7/24\n", ""), "allowed", "no AllowedIPs");
    for (const char* e : {"vpn.example.org", "vpn.example.org:", ":51820", "vpn.example.org:0", "vpn.example.org:65536", "vpn.example.org:5182x",
                          "[2001:db8::1]:51820", "bad host:51820", "vpn_example/x:51820"})
        err(with(good, "vpn.example.org:51820", e), "endpoint", e);
    err(with(good, "vpn.example.org", std::string(64, 'a')), "endpoint", "a host of 64");
    check(!parse(with(good, "vpn.example.org", std::string(63, 'a')), &c), "a host of 63");
    for (const char* m : {"575", "1421", "x", "", "99999999999"})
        err(with(good, "Address = 10.8.0.5/24", std::string("Address = 10.8.0.5/24\nMTU = ") + m), "mtu", *m ? m : "empty MTU");
    err(with(good, "PrivateKey = " K1, "PrivateKey = " K1 "\nPrivateKey = " K3), "private_key", "two private keys");
    err(with(good, "[Interface]\n", ""), "private_key", "values before any section");
    for (size_t n = 0; n < good.size(); n++) parse(good.substr(0, n), &c);   // cut anywhere: no read past the end
    std::string zero = good;
    zero[good.find("Address")] = '\0';
    err(zero, "address", "a zero byte hides nothing");
    if (!fails) puts("wg_conf: ok");
    return fails > 100 ? 100 : fails;
}
