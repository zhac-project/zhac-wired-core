// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Vendor update feeds (ota_feed_core.h, R10): the per-format parsers, the match rules, the image check, the LEDVANCE
// URLs and the identity table. Fixtures are invented, in the shapes of the vendors' lists (fixtures/ota_feed/).
#include "ota_feed_core.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace otafeed;

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

static std::string fixture(const char* name) {
    std::string path = std::string(OTA_FIXTURES) + "/" + name, s;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { std::printf("FAIL: fixture %s missing\n", path.c_str()); g_fail++; return s; }
    char b[512];
    size_t n;
    while ((n = std::fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    std::fclose(f);
    return s;
}

struct One { Parse p; Cand c; size_t skipped; };

// One wanted pair against one body.
static One run(const Feed* f, const std::string& body, uint16_t manuf, uint16_t type, uint32_t cur) {
    One r{};
    r.c = Cand{};
    const Want w{manuf, type, cur};
    r.skipped = 99;
    r.p = parse_index(*f, body.data(), body.size(), &w, 1, &r.c, 1, &r.skipped);
    return r;
}

static const uint8_t kAbc[32] = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
                                 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};

static std::string sonoff_one(const std::string& url, unsigned type, unsigned long ver, unsigned long size,
                              unsigned manuf = 4742) {
    char b[512];
    std::snprintf(b, sizeof b,
                  "{\"model_id\":\"T\",\"fw_binary_url\":\"%s\",\"fw_file_version\":%lu,\"fw_filesize\":%lu,"
                  "\"fw_image_type\":%u,\"fw_manufacturer_id\":%u}", url.c_str(), ver, size, type, manuf);
    return b;
}

int main() {
    const Feed* sonoff = feed_for(4742);
    const Feed* ikea = feed_for(4476);
    const Feed* tr = feed_for(5127);
    const Feed* inov = feed_for(4655);
    const Feed* led = feed_for(4489);

    // ── feed_for: which manufacturer code has which list ──
    CHECK(ikea && std::strcmp(ikea->id, "ikea") == 0, "feed_for: 4476 is IKEA");
    CHECK(sonoff && std::strcmp(sonoff->id, "sonoff") == 0, "feed_for: 4742 is SONOFF");
    CHECK(tr && std::strcmp(tr->id, "thirdreality") == 0, "feed_for: 5127 is Third Reality");
    CHECK(inov && std::strcmp(inov->id, "inovelli") == 0, "feed_for: 4655 is Inovelli");
    CHECK(led && std::strcmp(led->id, "ledvance") == 0, "feed_for: 4489 is LEDVANCE");
    CHECK(feed_for(0x100B) == nullptr && feed_for(0) == nullptr, "feed_for: Philips (0x100B) and 0 have none");
    CHECK(feed_enabled(*sonoff, false) && feed_enabled(*tr, false) && feed_enabled(*inov, false),
          "feed_for: SONOFF, Third Reality and Inovelli are on by default");
    CHECK(!feed_enabled(*ikea, false) && !feed_enabled(*led, false), "feed_for: IKEA and LEDVANCE are off by default");
    CHECK(feed_enabled(*ikea, true) && feed_enabled(*led, true), "feed_for: and on with the setting");
    {
        bool ok = true;
        for (const Feed* f : {sonoff, ikea, tr, inov, led}) {
            ok = ok && f->host && f->manuf && (f->per_device ? f->index_url == nullptr : f->index_url != nullptr);
            // every index is https, the one documented exception is IKEA's, and only IKEA rewrites image URLs
            if (f->index_url) ok = ok && (std::strncmp(f->index_url, "https://", 8) == 0 || (f->plain_index && f == ikea));
            ok = ok && (f->plain_index == (f == ikea)) && (f->http_images == (f == ikea));
            ok = ok && (f->default_on == (f != ikea && f != led));
        }
        CHECK(ok, "feed_for: the table is consistent (https index except IKEA's, per-device only LEDVANCE)");
        CHECK(led->per_device && !ikea->per_device && !sonoff->per_device, "feed_for: LEDVANCE is queried per device");
    }

    // ── sonoff_parse ──
    {
        const std::string body = fixture("sonoff.json");
        One a = run(sonoff, body, 4742, 16, 0x1000);
        CHECK(a.p == Parse::Ok && has(a.c), "sonoff_parse: a wanted pair gives a candidate");
        CHECK(a.c.manuf == 4742 && a.c.type == 16 && a.c.version == 4097 && a.c.size == 200100,
              "sonoff_parse: manufacturer, version and size as given");
        CHECK(std::strcmp(a.c.url, "https://zigbee-ota.sonoff.tech/releases/test-a.zigbee") == 0, "sonoff_parse: the https URL is kept");
        CHECK(!a.c.has_sha, "sonoff_parse: no checksum in this list");
        One b = run(sonoff, body, 4742, 17, 0x1000);
        CHECK(has(b.c) && std::strcmp(b.c.url, a.c.url) == 0, "sonoff_parse: a second model sharing the URL gets it too");
        CHECK(a.skipped == 1, "sonoff_parse: the http:// entry is counted as skipped");
        One c = run(sonoff, body, 4742, 18, 0);
        CHECK(c.p == Parse::Ok && !has(c.c), "sonoff_parse: the http:// entry is not offered");
        One d = run(sonoff, body, 4742, 99, 0);
        CHECK(d.p == Parse::Ok && !has(d.c), "sonoff_parse: a pair that is not in the list gets nothing");
        One e = run(sonoff, body, 4742, 16, 4097);
        CHECK(e.p == Parse::Ok && !has(e.c), "sonoff_parse: a device on the listed version gets nothing");

        // the wanted pairs are filled by position, and one body serves all of them
        const Want w[3] = {{4742, 17, 0}, {4742, 99, 0}, {4742, 16, 0}};
        Cand out[3] = {};
        size_t sk = 0;
        CHECK(parse_index(*sonoff, body.data(), body.size(), w, 3, out, 3, &sk) == Parse::Ok && has(out[0]) && !has(out[1]) &&
              has(out[2]) && out[0].type == 17 && out[2].type == 16, "sonoff_parse: out[i] answers want[i]");

        // highest version wins
        std::string two = "[" + sonoff_one("https://zigbee-ota.sonoff.tech/a", 5, 100, 1000) + "," +
                          sonoff_one("https://zigbee-ota.sonoff.tech/b", 5, 300, 1000) + "," +
                          sonoff_one("https://zigbee-ota.sonoff.tech/c", 5, 200, 1000) + "]";
        One h = run(sonoff, two, 4742, 5, 50);
        CHECK(h.p == Parse::Ok && h.c.version == 300 && std::strcmp(h.c.url, "https://zigbee-ota.sonoff.tech/b") == 0,
              "sonoff_parse: the highest version wins, wherever it is listed");
    }

    // ── ikea_parse ──
    {
        const std::string body = fixture("ikea.json");
        One a = run(ikea, body, 4476, 10005, 0x23000000);
        CHECK(a.p == Parse::Ok && has(a.c), "ikea_parse: a wanted pair gives a candidate");
        CHECK(a.c.version == ((8968u << 16) | 38449u) && a.c.version == 0x23089631u, "ikea_parse: version is MSB<<16 | LSB = 0x23089631");
        CHECK(std::strcmp(a.c.url, "https://fw.ota.homesmart.ikea.net/files/test-1.ota") == 0,
              "ikea_parse: http:// is rewritten to https for the feed host");
        CHECK(a.c.size == 250000 && a.c.manuf == 4476 && a.c.type == 10005, "ikea_parse: size, manufacturer and type as given");
        One b = run(ikea, body, 4476, 10006, 0);
        CHECK(b.p == Parse::Ok && !has(b.c), "ikea_parse: the entry on a foreign host is skipped");
        CHECK(b.skipped == 1, "ikea_parse: and counted");
        // the rewrite is for IKEA's feed host only: SONOFF's http:// stays refused (sonoff_parse), and a bare http host is no match
        char out[kUrlCap];
        CHECK(!url_ok(*ikea, "http://fw.ota.homesmart.ikea.net.evil.example/x", out, sizeof out) &&
              !url_ok(*ikea, "http://user@fw.ota.homesmart.ikea.net/x", out, sizeof out) &&
              !url_ok(*ikea, "http://fw.ota.homesmart.ikea.net:8080/x", out, sizeof out) &&
              !url_ok(*ikea, "http://fw.ota.homesmart.ikea.net", out, sizeof out),
              "ikea_parse: lookalike hosts, user info, a port and a missing path are refused");
        CHECK(url_ok(*ikea, "HTTP://FW.OTA.HOMESMART.IKEA.NET/x", out, sizeof out) && std::strncmp(out, "https://", 8) == 0,
              "ikea_parse: the host compares without case");
    }

    // ── thirdreality_parse_match ──
    {
        const std::string body = fixture("thirdreality.json");
        One a = run(tr, body, 5127, 13, 41);
        CHECK(a.p == Parse::Ok && has(a.c) && a.c.version == 60 && std::strcmp(a.c.url, "https://tr-zha.s3.amazonaws.com/test/b.ota") == 0,
              "thirdreality_parse_match: a device at 41 matches the second range entry");
        CHECK(a.c.min_cur == 41 && a.c.max_cur == 0xFFFFFFFFu, "thirdreality_parse_match: min only: max stays open");
        One b = run(tr, body, 5127, 13, 10);
        CHECK(has(b.c) && b.c.version == 50 && b.c.max_cur == 40 && b.c.min_cur == 0,
              "thirdreality_parse_match: a device at 10 matches the first (the higher 60 is not for it)");
        CHECK(run(tr, body, 5127, 13, 40).c.version == 50, "thirdreality_parse_match: max is inclusive (40)");
        CHECK(run(tr, body, 5127, 13, 45).c.version == 60, "thirdreality_parse_match: 45 is past the first range");
        CHECK(!has(run(tr, body, 5127, 13, 60).c), "thirdreality_parse_match: a device on the newest gets nothing");
        One z = run(tr, body, 5127, 0, 0);
        CHECK(z.p == Parse::Ok && !has(z.c) && z.skipped == 1, "thirdreality_parse_match: image type 0 is skipped and counted");
    }

    // ── inovelli_parse ──
    {
        const std::string body = fixture("inovelli.json");
        One a = run(inov, body, 4655, 257, 0x02000200);
        CHECK(a.p == Parse::Ok && has(a.c) && a.c.version == 0x02120212u, "inovelli_parse: production only (the beta 0x02130213 is not offered)");
        CHECK(std::strcmp(a.c.url, "https://files.inovelli.com/firmware/TEST-1/Production/2.18/t_2.18.ota") == 0,
              "inovelli_parse: the files.inovelli.com URL is kept");
        CHECK(!has(run(inov, body, 4655, 258, 0).c), "inovelli_parse: a GitHub URL is skipped");
        One s = run(inov, body, 4655, 259, 0);
        CHECK(!has(s.c) && s.skipped == 2, "inovelli_parse: a short link is skipped; the two are counted (the beta is not a fault)");
    }

    // ── ledvance_parse ──
    {
        const std::string body = fixture("ledvance_newer.json");
        One a = run(led, body, 4489, 17, 0x01050000);
        CHECK(a.p == Parse::Ok && has(a.c), "ledvance_parse: a wanted pair gives a candidate");
        CHECK(a.c.version == 0x01066400u, "ledvance_parse: identity 1.6.100.0 is 0x01066400");
        CHECK(a.c.size == 123456, "ledvance_parse: length is the size");
        CHECK(a.c.has_sha && std::memcmp(a.c.sha256, kAbc, 32) == 0, "ledvance_parse: 64 hex chars are 32 bytes");
        CHECK(std::strcmp(a.c.url,
                          "https://api.update.ledvance.com/v1/zigbee/firmwares/download?company=4489&product=17&version=1.6.100.0") == 0,
              "ledvance_parse: the download URL is built from the identity");
        CHECK(a.c.version > 0x01050000u, "ledvance_parse: the first entry (the newest) wins");
        One e = run(led, fixture("ledvance_empty.json"), 4489, 17, 0);
        CHECK(e.p == Parse::Ok && !has(e.c), "ledvance_parse: the empty list gives no candidate");

        char u[160];
        CHECK(ledvance_download_url(4489, 17, 0x01066400u, u, sizeof u) &&
              std::strcmp(u, "https://api.update.ledvance.com/v1/zigbee/firmwares/download?company=4489&product=17&version=1.6.100.0") == 0,
              "ledvance_parse: download URL for company 4489, product 17, version 1.6.100.0, exactly");
        CHECK(ledvance_query_url(4489, 17, 0x01050000u, u, sizeof u) &&
              std::strcmp(u, "https://api.update.ledvance.com/v1/zigbee/firmwares/newer?company=4489&product=17&version=1.5.0.0") == 0,
              "ledvance_parse: the query URL carries the device's version as a.b.c.d");
        CHECK(ledvance_query_url(1, 2, 0xFF00FF01u, u, sizeof u) && std::strstr(u, "version=255.0.255.1") != nullptr,
              "ledvance_parse: bytes 0 and 255 print as such");
        char tiny[20];
        CHECK(!ledvance_query_url(4489, 17, 1, tiny, sizeof tiny) && !ledvance_download_url(4489, 17, 1, tiny, sizeof tiny),
              "ledvance_parse: a buffer too small is refused, not cut");
        // a malformed field in one entry drops that entry, not the list
        const std::string two =
            "{\"firmwares\":[{\"identity\":{\"company\":4489,\"product\":17,\"version\":{\"major\":300,\"minor\":0,\"build\":0,\"revision\":0}}},"
            "{\"identity\":{\"company\":4489,\"product\":17,\"version\":{\"major\":1,\"minor\":7,\"build\":0,\"revision\":0}},\"shA256\":\"zz\"},"
            "{\"identity\":{\"company\":4489,\"product\":17,\"version\":{\"major\":1,\"minor\":8,\"build\":0,\"revision\":0}},\"length\":5},"
            "{\"identity\":{\"company\":4489,\"product\":17,\"version\":{\"major\":1,\"minor\":9,\"build\":0,\"revision\":0}},"
            "\"shA256\":\"248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1\",\"length\":5}]}";
        One m = run(led, two, 4489, 17, 0);
        CHECK(m.p == Parse::Ok && m.skipped == 3 && m.c.version == 0x01090000u && m.c.has_sha,
              "ledvance_parse: a version byte over 255, a bad checksum and a missing one drop their entries; the rest parses");
        // LEDVANCE is the one list that checksums its files: an entry without a SHA-256 is refused, not sent unchecked
        One ns = run(led, fixture("ledvance_nosum.json"), 4489, 17, 0x01050000);
        CHECK(ns.p == Parse::Ok && ns.skipped == 1 && ns.c.version == 0x01066400u && ns.c.has_sha,
              "ledvance_parse: the newer entry without a checksum is skipped, the older one with it is offered");
        const std::string only =
            "{\"firmwares\":[{\"identity\":{\"company\":4489,\"product\":17,\"version\":{\"major\":1,\"minor\":7,\"build\":0,\"revision\":0}},\"length\":5}]}";
        One no = run(led, only, 4489, 17, 0);
        CHECK(no.p == Parse::Ok && !has(no.c) && no.skipped == 1, "ledvance_parse: with no checksum at all there is no candidate");
    }

    // ── index_limits ──
    {
        std::string big(kIndexMax + 1, ' ');
        big[0] = '[';
        One a = run(sonoff, big, 4742, 16, 0);
        CHECK(a.p == Parse::TooLarge, "index_limits: 64 KiB + 1 is TooLarge");
        std::string fit(kIndexMax, ' ');
        const std::string e = "[" + sonoff_one("https://zigbee-ota.sonoff.tech/a", 5, 100, 1000) + "]";
        fit.replace(0, e.size(), e);
        CHECK(run(sonoff, fit, 4742, 5, 0).p == Parse::Ok, "index_limits: exactly 64 KiB is read");
        // the size gate comes first: a huge length with a body that is not even JSON
        One t = {};
        const Want w{4742, 5, 0};
        Cand c;
        size_t sk = 7;
        t.p = parse_index(*sonoff, nullptr, kIndexMax + 1, &w, 1, &c, 1, &sk);
        CHECK(t.p == Parse::TooLarge && sk == 0, "index_limits: the length alone decides, no byte is read");
        CHECK(parse_index(*sonoff, nullptr, 0, &w, 1, &c, 1, &sk) == Parse::Bad, "index_limits: nothing is Bad");

        CHECK(run(sonoff, fixture("bad.json"), 4742, 16, 0).p == Parse::Bad, "index_limits: not JSON is Bad");
        CHECK(run(sonoff, "{\"fw\":[]}", 4742, 16, 0).p == Parse::Bad, "index_limits: SONOFF's list as an object is Bad");
        CHECK(run(sonoff, "\"x\"", 4742, 16, 0).p == Parse::Bad && run(sonoff, "42", 4742, 16, 0).p == Parse::Bad &&
              run(sonoff, "null", 4742, 16, 0).p == Parse::Bad, "index_limits: a bare string, number or null is Bad");
        CHECK(run(sonoff, "[{\"fw_binary_url\":", 4742, 16, 0).p == Parse::Bad, "index_limits: a cut-off body is Bad");
        CHECK(run(tr, "[]", 5127, 13, 0).p == Parse::Bad && run(tr, "{\"versions\":{}}", 5127, 13, 0).p == Parse::Bad &&
              run(tr, "{\"versions\":[]}", 5127, 13, 0).p == Parse::Ok, "index_limits: Third Reality needs {versions:[...]}");
        CHECK(run(inov, "[]", 4655, 1, 0).p == Parse::Bad && run(inov, "{}", 4655, 1, 0).p == Parse::Ok,
              "index_limits: Inovelli needs an object");
        CHECK(run(led, "{}", 4489, 1, 0).p == Parse::Bad && run(led, "[]", 4489, 1, 0).p == Parse::Bad,
              "index_limits: LEDVANCE needs {firmwares:[...]}");
        CHECK(run(sonoff, "[]", 4742, 16, 0).p == Parse::Ok, "index_limits: an empty list is fine, with nothing in it");
        std::string deep(40, '[');
        deep += std::string(40, ']');
        CHECK(run(sonoff, deep, 4742, 16, 0).p == Parse::Bad, "index_limits: nesting past the limit is Bad");

        // hostile entries: skipped and counted, the rest of the feed parses
        const std::string url190 = "https://zigbee-ota.sonoff.tech/" + std::string(160, 'a');   // 31 + 160 = 191
        const std::string url192 = "https://zigbee-ota.sonoff.tech/" + std::string(161, 'a');   // 192
        CHECK(url190.size() == 191 && url192.size() == 192, "index_limits: (test setup: URLs of 191 and 192 bytes)");
        const std::string hostile =
            "[" + sonoff_one(url192, 1, 10, 100) + "," +                                          // too long
            sonoff_one("https://evil.example.net/x", 2, 10, 100) + "," +                          // off host
            sonoff_one("http://evil.example.net/x", 3, 10, 100) + "," +                           // http on a foreign host
            sonoff_one("https://zigbee-ota.sonoff.tech/x", 0, 10, 100) + "," +                    // image type 0
            sonoff_one("https://zigbee-ota.sonoff.tech/x", 5, 10, 1048577) + "," +                // 1 MiB + 1
            sonoff_one("https://zigbee-ota.sonoff.tech/x y", 6, 10, 100) + "," +                  // a space in the URL
            sonoff_one("https://zigbee-ota.sonoff.tech/x", 7, 10, 100, 4476) + "," +              // another manufacturer's entry
            "{\"fw_binary_url\":\"https://zigbee-ota.sonoff.tech/x\"}," +                         // fields missing
            "17," +                                                                               // not an object
            "{\"fw_binary_url\":42,\"fw_file_version\":1,\"fw_image_type\":11,\"fw_manufacturer_id\":4742}," +   // URL not text
            sonoff_one("https://zigbee-ota.sonoff.tech/x", 8, 4294967296ul, 100) + "," +          // version past 32 bits
            sonoff_one(url190, 9, 10, 1048576) + "," +                                            // fits: 191 B URL, size 1 MiB
            sonoff_one("https://zigbee-ota.sonoff.tech/ok", 4, 77, 100) + "]";                    // fine
        const Want w10[12] = {{4742, 1, 0}, {4742, 2, 0}, {4742, 3, 0}, {4742, 0, 0}, {4742, 5, 0}, {4742, 6, 0},
                              {4742, 7, 0}, {4742, 8, 0}, {4742, 11, 0}, {4742, 9, 0}, {4742, 4, 0}, {4742, 10, 0}};
        Cand o[12] = {};
        size_t skipped = 0;
        const Parse p = parse_index(*sonoff, hostile.data(), hostile.size(), w10, 12, o, 12, &skipped);
        CHECK(p == Parse::Ok, "index_limits: a feed with hostile entries still parses");
        CHECK(!has(o[0]) && !has(o[1]) && !has(o[2]) && !has(o[3]) && !has(o[4]) && !has(o[5]) && !has(o[6]) && !has(o[7]) && !has(o[8]),
              "index_limits: URL over 191 B, off-host, http foreign, type 0, size over 1 MiB, bad characters, another manufacturer, 33-bit version, a URL that is not text: none offered");
        CHECK(skipped == 11, "index_limits: and each of the eleven is counted");
        CHECK(has(o[9]) && o[9].size == 1048576 && std::strlen(o[9].url) == 191, "index_limits: a 191 B URL and a 1 MiB size are within the limits");
        CHECK(has(o[10]) && o[10].version == 77, "index_limits: the sound entry after the bad ones is read");
        CHECK(!has(o[11]), "index_limits: a pair that is not listed gets nothing");

        // more wanted pairs than room for candidates: the extra ones are ignored, nothing is written past `cap`
        Cand two[2] = {};
        size_t sk2 = 0;
        CHECK(parse_index(*sonoff, hostile.data(), hostile.size(), w10, 12, two, 2, &sk2) == Parse::Ok, "index_limits: cap smaller than the wants is fine");
    }

    // ── match_rules ──
    {
        Cand c{};
        c.manuf = 1; c.type = 2; c.version = 10;
        CHECK(newer(c, 9) && !newer(c, 10) && !newer(c, 11), "match_rules: strictly greater: equal and lower are no");
        c.version = 0xFFFFFFFFu;
        CHECK(newer(c, 1) && !newer(c, 0xFFFFFFFFu), "match_rules: unsigned: 0xFFFFFFFF is newer than 1");
        c.version = 1;
        CHECK(!newer(c, 0xFFFFFFFFu) && newer(c, 0), "match_rules: and 1 is not newer than 0xFFFFFFFF");
        c.version = 100; c.min_cur = 20; c.max_cur = 40;
        CHECK(!newer(c, 19) && newer(c, 20) && newer(c, 30) && newer(c, 40) && !newer(c, 41), "match_rules: min and max are inclusive");
        c.min_cur = 0; c.max_cur = 0xFFFFFFFFu;
        CHECK(newer(c, 0) && newer(c, 99), "match_rules: no range = every version");

        // manufacturer and image type must both equal
        const std::string body = "[" + sonoff_one("https://zigbee-ota.sonoff.tech/a", 5, 100, 1000) + "]";
        CHECK(has(run(sonoff, body, 4742, 5, 0).c) && !has(run(sonoff, body, 4742, 6, 0).c) && !has(run(sonoff, body, 4476, 5, 0).c),
              "match_rules: the type and the manufacturer must both equal");
        CHECK(!has(Cand{}), "match_rules: a fresh Cand is no candidate");
    }

    // ── image_check ──
    {
        Cand c{};
        c.manuf = 0x1286; c.type = 16; c.version = 4097;
        c.has_sha = true;
        std::memcpy(c.sha256, kAbc, 32);
        devota::Header h;
        h.manuf = 0x1286; h.image_type = 16; h.file_version = 4097;
        CHECK(check_image(c, h, kAbc) == Img::Ok, "image_check: the \"abc\" digest is accepted");
        uint8_t flipped[32];
        std::memcpy(flipped, kAbc, 32);
        flipped[17] ^= 0x01;
        CHECK(check_image(c, h, flipped) == Img::BadSum, "image_check: one flipped bit is BadSum");
        devota::Header t = h;
        t.image_type = 17;
        CHECK(check_image(c, t, kAbc) == Img::Mismatch, "image_check: a header type that differs is Mismatch");
        t = h; t.manuf = 0x1287;
        CHECK(check_image(c, t, kAbc) == Img::Mismatch, "image_check: and the manufacturer");
        t = h; t.file_version = 4098;
        CHECK(check_image(c, t, kAbc) == Img::Mismatch, "image_check: and the version");
        c.has_sha = false;
        uint8_t zero[32] = {};
        CHECK(check_image(c, h, zero) == Img::Ok, "image_check: with no checksum in the list the digest is not compared");
        t = h; t.image_type = 99;
        CHECK(check_image(c, t, zero) == Img::Mismatch, "image_check: but the header still must match");
    }

    // ── identity_table ──
    {
        Info tab[3];
        auto q = [](uint16_t m, uint16_t t, uint32_t v) { devota::Query x; x.manuf = m; x.image_type = t; x.version = v; return x; };
        Info* a = info_on_query(tab, 3, 0xA, q(0x1286, 16, 5), 100);
        CHECK(a && a->ieee == 0xA && a->ident && a->manuf == 0x1286 && a->type == 16 && a->cur_ver == 5 && a->seen_s == 100,
              "identity_table: a query makes an entry");
        a->has_avail = true;
        a->avail.version = 6;
        a->avail.manuf = 0x1286; a->avail.type = 16;
        Info* b = info_on_query(tab, 3, 0xA, q(0x1286, 16, 5), 200);
        CHECK(b == a && b->seen_s == 200 && b->has_avail, "identity_table: a newer query replaces the entry, in place, keeping what was found");
        b = info_on_query(tab, 3, 0xA, q(0x1286, 16, 6), 300);
        CHECK(b == a && b->cur_ver == 6 && !b->has_avail, "identity_table: the device runs the found version now: nothing more is available");
        a->has_avail = true; a->avail.version = 9; a->avail.manuf = 0x1286; a->avail.type = 16;
        b = info_on_query(tab, 3, 0xA, q(0x1286, 17, 6), 310);
        CHECK(b == a && b->type == 17 && !b->has_avail, "identity_table: another image type drops what was found for the old one");
        CHECK(info_find(tab, 3, 0xA) == a && info_find(tab, 3, 0xB) == nullptr && info_find(tab, 3, 0) == nullptr,
              "identity_table: find by IEEE");

        Info* bb = info_on_query(tab, 3, 0xB, q(1, 2, 3), 400);
        Info* cc = info_on_query(tab, 3, 0xC, q(1, 2, 3), 500);
        CHECK(bb && cc && bb != a && cc != a && cc != bb, "identity_table: three devices fill the table");
        // full: 0xA (seen 310) has a policy, 0xB (400) is the oldest without one, 0xC (500) is newer
        a->has_policy = true;
        Info* d = info_on_query(tab, 3, 0xD, q(1, 2, 3), 600);
        CHECK(d == bb && d->ieee == 0xD && info_find(tab, 3, 0xB) == nullptr,
              "identity_table: a full table evicts the oldest entry that has no policy and no job");
        CHECK(info_find(tab, 3, 0xA) == a && info_find(tab, 3, 0xC) == cc, "identity_table: the others stay");
        CHECK(d->ident && !d->has_avail && !d->has_policy && !d->has_job && d->check == Check::Idle, "identity_table: the new entry starts clean");
        d->has_job = true;                       // 0xD is newest and busy, 0xA has a policy: only 0xC can go
        Info* e = info_on_query(tab, 3, 0xE, q(1, 2, 3), 700);
        CHECK(e == cc && e->ieee == 0xE, "identity_table: an entry with a job is not evicted either");
        e->has_job = true;
        CHECK(info_on_query(tab, 3, 0xF, q(1, 2, 3), 800) == nullptr && info_find(tab, 3, 0xF) == nullptr,
              "identity_table: every entry held (policy or job): the query is dropped, nothing is evicted");
        CHECK(info_on_query(tab, 3, 0xA, q(1, 2, 3), 900) == a, "identity_table: a held entry still takes its own queries");

        // an entry made for a job before the device was heard: no identity, and the first oldest to go
        Info t2[2];
        Info* n1 = info_add(t2, 2, 0x1);
        CHECK(n1 && n1->ieee == 1 && !n1->ident && n1->seen_s == 0, "identity_table: an entry can exist before the device was heard");
        Info* n2 = info_on_query(t2, 2, 0x2, q(1, 1, 1), 20);
        Info* n3 = info_on_query(t2, 2, 0x3, q(1, 1, 1), 30);
        CHECK(n2 && n3 && n3 == n1 && info_find(t2, 2, 0x2) == n2, "identity_table: the one never heard is the first to go");
        CHECK(ident_fresh(*n2, 20 + kIdentMaxAge) && !ident_fresh(*n2, 21 + kIdentMaxAge) && ident_fresh(*n2, 20),
              "identity_table: an identity is used up to 24 h");
        Info none;
        CHECK(!ident_fresh(none, 5), "identity_table: no identity is never fresh");
    }

    // ── body_count: the length accounting of one response body ──
    {
        BodyCount b;
        const size_t kMax = 1000, kChunk = 400;
        CHECK(body_begin(&b, kMax, -1) == Begin::Bad && body_begin(&b, kMax, -0x7007) == Begin::Bad,
              "body_count: a client error for the length is Bad");
        CHECK(body_begin(&b, kMax, 1001) == Begin::TooLarge && body_begin(&b, kMax, (int64_t)1 << 40) == Begin::TooLarge,
              "body_count: a Content-Length past max is TooLarge before any buffer");
        CHECK(body_begin(&b, kMax, 1000) == Begin::Ok && b.known && b.room == 1000 && b.got == 0, "body_count: Content-Length = max: a buffer of max");
        CHECK(body_begin(&b, kMax, 1) == Begin::Ok && b.room == 1, "body_count: and of 1");

        // a known length: asks in pieces, never past the length, whole at the length
        body_begin(&b, kMax, 1000);
        size_t ask = 0;
        size_t reads = 0;
        while (body_step(b, kChunk, &ask) == Step::Read) {
            if (ask > kChunk || ask == 0 || b.got + ask > b.room) { reads = 99; break; }
            body_add(&b, ask);
            reads++;
        }
        CHECK(reads == 3 && b.got == 1000 && body_step(b, kChunk, &ask) == Step::Whole, "body_count: 1000 B in 400 + 400 + 200, then whole");
        // a short body: the client says it ended (0 bytes) before the length
        body_begin(&b, kMax, 100);
        body_add(&b, 40);
        CHECK(body_step(b, kChunk, &ask) == Step::Read && ask == 60 && !body_ended_ok(b, true) && !body_ended_ok(b, false),
              "body_count: a Content-Length that lies (body shorter) is never ok, whatever the client says");

        // no length (chunked, or until the server closes): room for max + 1 to see it go past
        CHECK(body_begin(&b, kMax, 0) == Begin::Ok && !b.known && b.room == 1001, "body_count: no length: room is max + 1");
        body_add(&b, 1000);   // exactly max
        CHECK(body_step(b, kChunk, &ask) == Step::Read && ask == 1 && body_ended_ok(b, true) && body_shrinks(b),
              "body_count: no length, exactly max: one more byte is asked, a finished body is ok, the buffer shrinks");
        CHECK(!body_ended_ok(b, false), "body_count: no length, the client not done: not ok");
        body_add(&b, 1);      // max + 1
        CHECK(body_step(b, kChunk, &ask) == Step::TooLarge && !body_shrinks(b), "body_count: no length, max + 1: TooLarge");
        body_begin(&b, kMax, 0);
        CHECK(body_ended_ok(b, true) && !body_shrinks(b), "body_count: an empty body of no length is ok and has nothing to shrink");
        body_add(&b, 300);
        CHECK(body_shrinks(b) && b.got == 300, "body_count: a short chunked body shrinks to what came");
        // pieces never ask past the buffer
        body_begin(&b, 10, 0);
        body_add(&b, 8);
        CHECK(body_step(b, kChunk, &ask) == Step::Read && ask == 3, "body_count: the last piece is cut to the buffer (max 10: room 11)");
    }

    std::printf("%s\n", g_fail ? "SOME CHECKS FAILED" : "all checks passed");
    return g_fail ? 1 : 0;
}
