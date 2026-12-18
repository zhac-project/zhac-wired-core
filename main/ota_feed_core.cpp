// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Vendor update feeds, the pure part (ota_feed_core.h).
#include "ota_feed_core.h"

#include <cstdio>
#include <cstring>
#include <strings.h>

namespace otafeed {
namespace {

constexpr char kLedvanceHost[] = "api.update.ledvance.com";

// Sorted by manufacturer code. IKEA and LEDVANCE are behind a setting, off by default (IKEA's index is documented as
// http:// only, LEDVANCE's download URL form is not confirmed): see the plan's Feeds table.
const Feed kFeeds[] = {
    {"ikea", "IKEA", 0x117C, Fmt::Ikea, "http://fw.ota.homesmart.ikea.net/feed/version_info.json",
     "fw.ota.homesmart.ikea.net", false, false, true, true},
    {"ledvance", "LEDVANCE", 0x1189, Fmt::Ledvance, nullptr, kLedvanceHost, true, false, false, false},
    {"inovelli", "Inovelli", 0x122F, Fmt::Inovelli, "https://files.inovelli.com/firmware/firmware-zha-v2.json",
     "files.inovelli.com", false, true, false, false},
    {"sonoff", "SONOFF", 0x1286, Fmt::Sonoff, "https://zigbee-ota.sonoff.tech/releases/upgrade.json",
     "zigbee-ota.sonoff.tech", false, true, false, false},
    {"thirdreality", "Third Reality", 0x1407, Fmt::ThirdReality, "https://tr-zha.s3.amazonaws.com/firmware.json",
     "tr-zha.s3.amazonaws.com", false, true, false, false},
};

// One entry as a list gives it, before the checks every list shares.
struct Raw {
    bool ok = false;        // every field this list gives was there, and fits its type
    bool quiet = false;     // left out on purpose, not a fault (Inovelli's beta channel)
    uint16_t manuf = 0, type = 0;
    uint32_t version = 0, size = 0, min_cur = 0, max_cur = 0xFFFFFFFFu;
    bool has_sha = false;
    uint8_t sha[32] = {};
    const char* url = nullptr;   // into the JSON document; none for LEDVANCE
};

bool get_u32(JsonVariantConst v, uint32_t* o) {
    if (!v.is<uint32_t>()) return false;
    *o = v.as<uint32_t>();
    return true;
}
bool get_u16(JsonVariantConst v, uint16_t* o) {
    if (!v.is<uint16_t>()) return false;
    *o = v.as<uint16_t>();
    return true;
}
bool get_u8(JsonVariantConst v, uint8_t* o) {
    if (!v.is<uint8_t>()) return false;
    *o = v.as<uint8_t>();
    return true;
}
// A field that may be absent; when it is there it must fit.
bool opt_u32(JsonVariantConst v, uint32_t* o) { return v.isNull() || get_u32(v, o); }

int hexval(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}
bool hex_bytes(const char* s, uint8_t* out, size_t nbytes) {
    if (!s || strlen(s) != nbytes * 2) return false;
    for (size_t i = 0; i < nbytes; i++) {
        const int hi = hexval(s[2 * i]), lo = hexval(s[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)(hi << 4 | lo);
    }
    return true;
}
// Inovelli's `version`: the 32-bit file version as hex text, "02120212" or "0x02120212".
bool hex_u32(const char* s, uint32_t* out) {
    if (!s) return false;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    const size_t n = strlen(s);
    if (n == 0 || n > 8) return false;
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++) {
        const int d = hexval(s[i]);
        if (d < 0) return false;
        v = v << 4 | (uint32_t)d;
    }
    *out = v;
    return true;
}

Raw read_sonoff(JsonObjectConst e) {
    Raw r;
    r.url = e["fw_binary_url"].as<const char*>();
    r.ok = r.url && get_u16(e["fw_manufacturer_id"], &r.manuf) && get_u16(e["fw_image_type"], &r.type) &&
           get_u32(e["fw_file_version"], &r.version) && opt_u32(e["fw_filesize"], &r.size);
    return r;
}

Raw read_ikea(JsonObjectConst e) {
    Raw r;
    uint16_t msb = 0, lsb = 0;
    r.url = e["fw_binary_url"].as<const char*>();
    r.ok = r.url && get_u16(e["fw_manufacturer_id"], &r.manuf) && get_u16(e["fw_image_type"], &r.type) &&
           get_u16(e["fw_file_version_MSB"], &msb) && get_u16(e["fw_file_version_LSB"], &lsb) &&
           opt_u32(e["fw_filesize"], &r.size);
    r.version = (uint32_t)msb << 16 | lsb;
    return r;
}

Raw read_thirdreality(JsonObjectConst e) {
    Raw r;
    r.url = e["url"].as<const char*>();
    r.ok = r.url && get_u16(e["manufacturerId"], &r.manuf) && get_u16(e["imageType"], &r.type) &&
           get_u32(e["fileVersion"], &r.version) && opt_u32(e["min_current_file_version"], &r.min_cur) &&
           opt_u32(e["max_current_file_version"], &r.max_cur);
    return r;
}

Raw read_inovelli(JsonObjectConst e) {
    Raw r;
    const char* channel = e["channel"].as<const char*>();
    if (!channel || strcmp(channel, "production") != 0) {   // beta and anything unnamed: not offered
        r.quiet = true;
        return r;
    }
    r.url = e["firmware"].as<const char*>();
    r.ok = r.url && hex_u32(e["version"].as<const char*>(), &r.version) && get_u16(e["manufacturer_id"], &r.manuf) &&
           get_u16(e["image_type"], &r.type);
    return r;
}

Raw read_ledvance(JsonObjectConst e) {
    Raw r;
    JsonObjectConst id = e["identity"].as<JsonObjectConst>();
    JsonObjectConst v = id["version"].as<JsonObjectConst>();
    uint8_t b[4] = {};
    r.ok = get_u16(id["company"], &r.manuf) && get_u16(id["product"], &r.type) && get_u8(v["major"], &b[0]) &&
           get_u8(v["minor"], &b[1]) && get_u8(v["build"], &b[2]) && get_u8(v["revision"], &b[3]) &&
           opt_u32(e["length"], &r.size);
    r.version = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    // The one list that checksums its files: an entry without a valid SHA-256 is not sent unchecked, it is refused.
    if (r.ok) {
        r.has_sha = hex_bytes(e["shA256"].as<const char*>(), r.sha, 32);
        r.ok = r.has_sha;
    }
    return r;
}

// The checks every list shares, then the offer to each want that it is an update for.
void offer(const Feed& f, const Raw& r, const Want* want, size_t m, Cand* out, size_t* skipped) {
    if (r.quiet) return;
    Cand c;
    bool ok = r.ok && r.manuf == f.manuf && r.type != 0 && r.size <= kFeedImageMax;
    if (ok) {
        if (f.per_device) ok = ledvance_download_url(r.manuf, r.type, r.version, c.url, sizeof c.url);
        else ok = url_ok(f, r.url, c.url, sizeof c.url);
    }
    if (!ok) {
        ++*skipped;
        return;
    }
    c.manuf = r.manuf;
    c.type = r.type;
    c.version = r.version;
    c.size = r.size;
    c.min_cur = r.min_cur;
    c.max_cur = r.max_cur;
    c.has_sha = r.has_sha;
    memcpy(c.sha256, r.sha, sizeof c.sha256);
    for (size_t i = 0; i < m; i++)
        if (want[i].manuf == c.manuf && want[i].type == c.type && newer(c, want[i].cur) &&
            (!has(out[i]) || c.version > out[i].version))
            out[i] = c;
}

// The keys each list's entries are read from; everything else is dropped as the body is read.
void build_filter(Fmt fmt, JsonDocument& filter) {
    auto keys = [](JsonObject o, std::initializer_list<const char*> ks) {
        for (const char* k : ks) o[k] = true;
    };
    switch (fmt) {
    case Fmt::Sonoff:
        keys(filter[0].to<JsonObject>(),
             {"fw_binary_url", "fw_file_version", "fw_filesize", "fw_image_type", "fw_manufacturer_id"});
        break;
    case Fmt::Ikea:
        keys(filter[0].to<JsonObject>(), {"fw_binary_url", "fw_file_version_MSB", "fw_file_version_LSB",
                                          "fw_filesize", "fw_image_type", "fw_manufacturer_id"});
        break;
    case Fmt::ThirdReality:
        keys(filter["versions"][0].to<JsonObject>(), {"url", "fileVersion", "imageType", "manufacturerId",
                                                      "min_current_file_version", "max_current_file_version"});
        break;
    case Fmt::Inovelli:
        keys(filter["*"][0].to<JsonObject>(), {"firmware", "version", "channel", "image_type", "manufacturer_id"});
        break;
    case Fmt::Ledvance:
        keys(filter["firmwares"][0].to<JsonObject>(), {"shA256", "length"});
        keys(filter["firmwares"][0]["identity"].to<JsonObject>(), {"company", "product"});
        keys(filter["firmwares"][0]["identity"]["version"].to<JsonObject>(), {"major", "minor", "build", "revision"});
        break;
    }
}

bool lv_url(const char* what, uint16_t company, uint16_t product, uint32_t v, char* out, size_t cap) {
    if (!out) return false;
    const int n = snprintf(out, cap, "https://%s/v1/zigbee/firmwares/%s?company=%u&product=%u&version=%u.%u.%u.%u",
                           kLedvanceHost, what, (unsigned)company, (unsigned)product, (unsigned)(v >> 24),
                           (unsigned)(v >> 16 & 0xFF), (unsigned)(v >> 8 & 0xFF), (unsigned)(v & 0xFF));
    return n > 0 && (size_t)n < cap;
}

}  // namespace

const Feed* feed_for(uint16_t manuf) {
    for (const Feed& f : kFeeds)
        if (f.manuf == manuf) return &f;
    return nullptr;
}

bool url_ok(const Feed& f, const char* in, char* out, size_t cap) {
    if (!in || !out || cap == 0) return false;
    const size_t n = strlen(in);
    for (size_t i = 0; i < n; i++) {   // printable ASCII, no space: nothing that could break up a request line
        const unsigned char ch = (unsigned char)in[i];
        if (ch < 0x21 || ch > 0x7E || ch == '\\') return false;
    }
    size_t skip;
    if (strncasecmp(in, "https://", 8) == 0) skip = 8;
    else if (f.http_images && strncasecmp(in, "http://", 7) == 0) skip = 7;
    else return false;
    // The authority is the host and nothing else (no user info, no port), and a path follows.
    const char* auth = in + skip;
    const size_t host_len = strlen(f.host);
    const size_t auth_len = strcspn(auth, "/");
    if (auth_len != host_len || strncasecmp(auth, f.host, host_len) != 0 || auth[auth_len] != '/') return false;
    const size_t total = 8 + (n - skip);
    if (total >= cap) return false;
    memcpy(out, "https://", 8);
    memcpy(out + 8, in + skip, n - skip + 1);
    return true;
}

Parse parse_index(const Feed& f, const char* body, size_t n, const Want* want, size_t nw, Cand* out, size_t cap,
                  size_t* skipped, JsonDocument* scratch) {
    size_t sk = 0;
    if (skipped) *skipped = 0;
    if (n > kIndexMax) return Parse::TooLarge;
    if (!body || n == 0) return Parse::Bad;
    const size_t m = nw < cap ? nw : cap;
    for (size_t i = 0; i < m; i++) out[i] = Cand{};

    JsonDocument filter;
    build_filter(f.fmt, filter);
    JsonDocument local;
    JsonDocument& doc = scratch ? *scratch : local;
    const DeserializationError err = deserializeJson(doc, body, n, DeserializationOption::Filter(filter),
                                                     DeserializationOption::NestingLimit(8));
    if (err == DeserializationError::NoMemory) return Parse::TooLarge;
    if (err) return Parse::Bad;

    auto walk = [&](JsonArrayConst a, Raw (*read)(JsonObjectConst)) {
        for (JsonVariantConst v : a) offer(f, read(v.as<JsonObjectConst>()), want, m, out, &sk);
    };
    switch (f.fmt) {
    case Fmt::Sonoff:
    case Fmt::Ikea:
        if (!doc.is<JsonArrayConst>()) return Parse::Bad;
        walk(doc.as<JsonArrayConst>(), f.fmt == Fmt::Sonoff ? read_sonoff : read_ikea);
        break;
    case Fmt::ThirdReality:
        if (!doc["versions"].is<JsonArrayConst>()) return Parse::Bad;
        walk(doc["versions"].as<JsonArrayConst>(), read_thirdreality);
        break;
    case Fmt::Inovelli:
        if (!doc.is<JsonObjectConst>()) return Parse::Bad;
        for (JsonPairConst kv : doc.as<JsonObjectConst>())
            if (kv.value().is<JsonArrayConst>()) walk(kv.value().as<JsonArrayConst>(), read_inovelli);
        break;
    case Fmt::Ledvance:
        if (!doc["firmwares"].is<JsonArrayConst>()) return Parse::Bad;
        walk(doc["firmwares"].as<JsonArrayConst>(), read_ledvance);
        break;
    }
    if (skipped) *skipped = sk;
    return Parse::Ok;
}

Img check_image(const Cand& c, const devota::Header& h, const uint8_t digest[32]) {
    if (h.manuf != c.manuf || h.image_type != c.type || h.file_version != c.version) return Img::Mismatch;
    if (c.has_sha && memcmp(c.sha256, digest, 32) != 0) return Img::BadSum;
    return Img::Ok;
}

Begin body_begin(BodyCount* b, size_t max, int64_t clen) {
    *b = BodyCount{};
    b->max = max;
    if (clen < 0) return Begin::Bad;
    if ((uint64_t)clen > max) return Begin::TooLarge;
    b->known = clen > 0;
    b->room = clen > 0 ? (size_t)clen : max + 1;
    return Begin::Ok;
}

Step body_step(const BodyCount& b, size_t chunk, size_t* ask) {
    if (b.got >= b.room) return b.known ? Step::Whole : Step::TooLarge;
    const size_t left = b.room - b.got;
    *ask = left < chunk ? left : chunk;
    return Step::Read;
}

bool ledvance_query_url(uint16_t company, uint16_t product, uint32_t version, char* out, size_t cap) {
    return lv_url("newer", company, product, version, out, cap);
}
bool ledvance_download_url(uint16_t company, uint16_t product, uint32_t version, char* out, size_t cap) {
    return lv_url("download", company, product, version, out, cap);
}

Info* info_find(Info* tab, size_t cap, uint64_t ieee) {
    if (!ieee) return nullptr;
    for (size_t i = 0; i < cap; i++)
        if (tab[i].ieee == ieee) return &tab[i];
    return nullptr;
}

Info* info_add(Info* tab, size_t cap, uint64_t ieee) {
    if (!ieee) return nullptr;
    if (Info* e = info_find(tab, cap, ieee)) return e;
    Info* pick = nullptr;   // a free slot, else the held-by-nothing entry with the oldest identity
    for (size_t i = 0; i < cap; i++) {
        Info& e = tab[i];
        if (e.ieee == 0) {
            pick = &e;
            break;
        }
        if (e.has_policy || e.has_job) continue;
        if (!pick || e.seen_s < pick->seen_s) pick = &e;
    }
    if (!pick) return nullptr;
    *pick = Info{};
    pick->ieee = ieee;
    return pick;
}

bool info_set_policy(Info* tab, size_t cap, uint64_t ieee, const otapol::Policy& p) {
    if (!ieee) return false;
    Info* e = p.automatic ? info_add(tab, cap, ieee) : info_find(tab, cap, ieee);
    if (!e) return !p.automatic;   // manual with no entry: nothing to release
    e->pol = p;
    e->has_policy = p.automatic;
    e->tries = otapol::Tries{};
    return true;
}

Info* info_on_done(Info* tab, size_t cap, uint64_t ieee, uint16_t manuf, uint16_t type, uint32_t version) {
    Info* e = info_find(tab, cap, ieee);
    if (!e) return nullptr;
    if (e->ident && e->manuf == manuf && e->type == type) {
        if (version > e->cur_ver) e->cur_ver = version;
    } else {
        e->ident = false;
    }
    if (e->has_avail && e->avail.manuf == manuf && e->avail.type == type && e->avail.version <= version) e->has_avail = false;
    return e;
}

Info* info_on_query(Info* tab, size_t cap, uint64_t ieee, const devota::Query& q, uint32_t now) {
    Info* e = info_add(tab, cap, ieee);
    if (!e) return nullptr;
    e->ident = true;
    e->manuf = q.manuf;
    e->type = q.image_type;
    e->cur_ver = q.version;
    e->seen_s = now;
    if (e->has_avail && (e->avail.manuf != q.manuf || e->avail.type != q.image_type || !newer(e->avail, q.version)))
        e->has_avail = false;
    return e;
}

}  // namespace otafeed
