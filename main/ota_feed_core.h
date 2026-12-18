// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Vendor update feeds for Zigbee devices (R10), the pure part: which maker's public list serves a manufacturer code,
// how each list is read, which entry is an update for a device, whether a downloaded image is the one the list named,
// and the table of what the hub knows about each device's firmware. No IDF, no I/O: host-tested in
// main/test/host/test_ota_feed_core.cpp. The fetching is ota_feed.cpp.
//
// The lists are untrusted input. An index is read only up to kIndexMax bytes, through an ArduinoJson filter (the few
// keys per entry that are used), and an entry that does not look right is skipped and counted, never repaired: an
// image URL must be https on the list's own host, a version fits 32 bits, an image type is not 0, a size is within
// kFeedImageMax. The image itself is checked again after the download (check_image).
#pragma once

#include <cstddef>
#include <cstdint>

#include "ArduinoJson.h"
#include "device_ota_core.h"
#include "ota_policy_core.h"

namespace otafeed {

constexpr size_t kIndexMax = 64 * 1024;          // an index body, checked before any parse
constexpr uint32_t kFeedImageMax = 1u << 20;     // a feed image (the vendors' are 180 to 420 KB seen)
constexpr size_t kUrlCap = 192;                  // Cand::url, with its NUL: a URL of up to 191 bytes
constexpr uint32_t kIdentMaxAge = 24 * 3600;     // a Query Next Image is good this long for a check

// One update a list offers: the OTA file's own identity as the list gives it. `version` is the 32-bit OTA file
// version; a device runs it when its Query Next Image says so. min_cur/max_cur bound the versions a device may be
// on to be offered this one (inclusive), as Third Reality's staged updates do.
struct Cand {
    uint16_t manuf = 0, type = 0;
    uint32_t version = 0, size = 0;     // size 0: the list does not say
    uint32_t min_cur = 0, max_cur = 0xFFFFFFFFu;
    bool has_sha = false;
    uint8_t sha256[32] = {};
    char url[kUrlCap] = {};
};

// A found candidate always has a version above the device's, so above 0.
inline bool has(const Cand& c) { return c.version != 0; }

// What one device needs: its image identity and the version it runs.
struct Want { uint16_t manuf, type; uint32_t cur; };

enum class Parse : uint8_t { Ok, Bad, TooLarge };
enum class Fmt : uint8_t { Sonoff, Ikea, ThirdReality, Inovelli, Ledvance };

struct Feed {
    const char* id;          // short, for the log and the page: "sonoff"
    const char* name;        // "SONOFF"
    uint16_t manuf;          // the Zigbee manufacturer code this list serves
    Fmt fmt;
    const char* index_url;   // nullptr for a per-device query (LEDVANCE)
    const char* host;        // the one host image URLs may name
    bool per_device;         // asked for one device at a time, not a whole list
    bool default_on;         // else only with the setting for the lists not yet confirmed (IKEA, LEDVANCE)
    bool plain_index;        // the index is documented as http:// (IKEA); every other URL here is https
    bool http_images;        // an http:// image URL on `host` is read as https:// (IKEA)
};

// The list for a manufacturer code, enabled or not; nullptr when none is known.
const Feed* feed_for(uint16_t manuf);
inline bool feed_enabled(const Feed& f, bool extra) { return f.default_on || extra; }

// An image URL from a list: https (or http on a feed that rewrites it) on the list's host, a path after it, printable
// ASCII only, at most cap - 1 bytes. `out` gets it as https. False for anything else.
bool url_ok(const Feed& f, const char* in, char* out, size_t cap);

// Reads `body` (n bytes, not NUL-terminated) as `f`'s list and, for each want[i], puts into out[i] the highest-version
// entry that is an update for it (newer(), the manufacturer and image type equal); out[i] is a fresh Cand, !has(), when
// there is none. Only min(nw, cap) wants are answered. `skipped` counts entries rejected for what they say (bad URL,
// zero type, size, missing or oversized fields), whatever the wants. n over kIndexMax is TooLarge before a byte is
// read; a body that is not JSON, or not the list's shape, is Bad; running out of memory for the entries is TooLarge.
// `scratch` is the JSON document to read into (the firmware passes one in PSRAM); null: a local one.
Parse parse_index(const Feed& f, const char* body, size_t n, const Want* want, size_t nw, Cand* out, size_t cap,
                  size_t* skipped, JsonDocument* scratch = nullptr);

// An update for a device on `current`: a strictly greater version (unsigned), and `current` within [min_cur, max_cur].
inline bool newer(const Cand& c, uint32_t current) {
    return c.version > current && current >= c.min_cur && current <= c.max_cur;
}

// After the download: the OTA header must carry the manufacturer, image type and version the list named, and, when the
// list gave a SHA-256 (LEDVANCE's always do: an entry without one is refused), the digest of the whole download must
// equal it.
enum class Img : uint8_t { Ok, Mismatch, BadSum };
Img check_image(const Cand& c, const devota::Header& h, const uint8_t digest[32]);

// ── One response body, as the HTTP client reports it ──
// The length accounting of ota_feed.cpp's download, without the client: how big a buffer, what to ask next, and when
// the body is whole, too big or cut short.
struct BodyCount {
    size_t max = 0;        // the most the caller takes
    size_t room = 0;       // the buffer to make: the Content-Length, or max + 1 without one (to see it go past max)
    size_t got = 0;
    bool known = false;    // there was a Content-Length
};
enum class Begin : uint8_t { Ok, TooLarge, Bad };
// `clen` as esp_http_client_fetch_headers answers after the headers: > 0 the Content-Length, 0 none (chunked, or until
// the server closes), < 0 an error. TooLarge and Bad make no buffer.
Begin body_begin(BodyCount* b, size_t max, int64_t clen);
enum class Step : uint8_t { Read, Whole, TooLarge };
// What next: Read (ask for up to *ask bytes: at most `chunk`, never past the buffer), Whole (the Content-Length is
// there), TooLarge (no length, and more than max came).
Step body_step(const BodyCount& b, size_t chunk, size_t* ask);
inline void body_add(BodyCount* b, size_t n) { b->got += n; }
// The client had nothing more to give (a read of 0): right only for a body without a length that it calls complete. A
// body with a Content-Length that ends short, or lies, is never ok.
inline bool body_ended_ok(const BodyCount& b, bool client_complete) { return !b.known && client_complete; }
// A body without a length went into max + 1 bytes: cut the buffer to what came (it is kept for a whole transfer, or an hour).
inline bool body_shrinks(const BodyCount& b) { return !b.known && b.got > 0 && b.got < b.room; }

// LEDVANCE's query API: company = manufacturer code, product = image type, version printed as a.b.c.d from the 32-bit
// OTA file version (major in the top byte). False when `out` is too small.
bool ledvance_query_url(uint16_t company, uint16_t product, uint32_t version, char* out, size_t cap);
bool ledvance_download_url(uint16_t company, uint16_t product, uint32_t version, char* out, size_t cap);

// ── What the hub knows about a device's firmware ──
// Filled by the device's own Query Next Image (the stack hands every one to device_ota's on_frame) and by checks.

enum class Check : uint8_t { Idle, Checking, Ok, Failed };
inline const char* check_name(Check c) {
    return c == Check::Checking ? "checking" : c == Check::Ok ? "ok" : c == Check::Failed ? "failed" : "idle";
}

struct Info {
    uint64_t ieee = 0;                   // 0: a free slot
    bool ident = false;                  // manuf, type, cur_ver and seen_s come from a Query Next Image
    uint16_t manuf = 0, type = 0;
    uint32_t cur_ver = 0;                // the file version the device runs
    uint32_t seen_s = 0;                 // when it asked (seconds of uptime)
    bool has_avail = false;              // `avail` is an update found for it
    Cand avail{};
    Check check = Check::Idle;           // the last or the running check of the index
    const char* reason = "";             // why it failed: a code the page puts in words (a string literal)
    uint32_t checked_s = 0;
    const char* start_reason = "";       // why the last start did not begin or went wrong (a string literal); update_start.reason
    bool has_policy = false;             // an automatic policy is set (info_set_policy): this entry is not evicted
    otapol::Policy pol{};                // the device's OTA policy; manual (the default) when has_policy is false
    otapol::Tries tries{};               // failed automatic starts of one version (RAM only)
    bool has_job = false;                // a check or a start is queued or running for it
    bool job_start = false;              // ... and it is a start (the page polls while one is queued)
};

inline bool ident_fresh(const Info& e, uint32_t now) { return e.ident && now - e.seen_s <= kIdentMaxAge; }

Info* info_find(Info* tab, size_t cap, uint64_t ieee);
// The entry for `ieee`, made if there is none: a free slot, else the one with the oldest identity that has no policy
// and no job (an entry never heard from goes first). nullptr when every entry is held.
Info* info_add(Info* tab, size_t cap, uint64_t ieee);
// The device's OTA policy (from its options, at boot and when saved). An automatic one makes an entry that is held
// (never evicted), with the retries cleared; manual is the default and only releases an entry that exists. False when
// an automatic policy finds every entry held, or `ieee` is 0.
bool info_set_policy(Info* tab, size_t cap, uint64_t ieee, const otapol::Policy& p);
// A device reported a successful Upgrade End for image `manuf`/`type` at `version`: it runs that now (or will after its
// restart), so nothing is found for it. A sleepy device may not ask again for hours, and the scheduler would send it
// the same image again. An identity of another image type is dropped (what it runs is unknown until it asks).
Info* info_on_done(Info* tab, size_t cap, uint64_t ieee, uint16_t manuf, uint16_t type, uint32_t version);
// A device's Query Next Image: its entry takes the new identity; what was found for it is dropped when it no longer
// is an update (the device runs it now, or asks for another image). nullptr when the table is full of held entries.
Info* info_on_query(Info* tab, size_t cap, uint64_t ieee, const devota::Query& q, uint32_t now);

}  // namespace otafeed
