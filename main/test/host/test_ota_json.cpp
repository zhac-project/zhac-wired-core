// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The `ota` object of device.get and the answer of device.ota.get (ota_json.h, R10): what the hub knows of a device's
// firmware, the list's update, the last check, the policy and, for device.ota.get, the engine's session.
#include "ota_json.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace otajson;
using otafeed::Check;
using otafeed::Info;

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

static constexpr uint64_t kIeee = 0x00158D0007A1B2C3ULL;
static constexpr uint32_t kNow = 10000;

static std::string dump(const Info* e, const devota::Session& s, bool with_session) {
    JsonDocument d;
    fill(d.to<JsonObject>(), e, s, kNow, with_session);
    std::string out;
    serializeJson(d, out);
    return out;
}
static bool has(JsonVariantConst v, const char* key) { return !v[key].isUnbound(); }   // the key is there, null or not

static JsonDocument parsed(const std::string& s) {
    JsonDocument d;
    deserializeJson(d, s);
    return d;
}

static Info identified() {
    Info e;
    e.ieee = kIeee;
    e.ident = true;
    e.manuf = 0x1286;
    e.type = 0x0001;
    e.cur_ver = 0x00010002;
    e.seen_s = kNow - 90;
    return e;
}

int main() {
    const devota::Session idle{};

    // ── no identity: current is null ──
    {
        const std::string j = dump(nullptr, idle, false);
        JsonDocument d = parsed(j);
        CHECK(d["current"].isNull() && has(d, "current"), "no entry: \"current\":null");
        CHECK(d["available"].isNull() && has(d, "available"), "no entry: \"available\":null");
        CHECK(d["check"]["state"] == "idle" && !has(d["check"], "reason") && !has(d["check"], "age_s"),
              "no entry: check idle, no reason, no age");
        CHECK(d["policy"] == "manual" && !has(d, "start") && !has(d, "end"), "no entry: manual, no window");
        CHECK(!has(d, "session"), "device.get's object has no session");
        CHECK(d["update_start"]["queued"] == false && d["update_start"]["reason"].isNull() && has(d["update_start"], "reason"),
              "no entry: nothing queued, \"reason\":null");
        CHECK(j.size() < 200, "no entry: a short object");

        Info e;   // an entry made by a check request only: no identity yet
        e.ieee = kIeee;
        JsonDocument d2 = parsed(dump(&e, idle, false));
        CHECK(d2["current"].isNull() && d2["available"].isNull(), "an entry without identity: current and available null");
    }

    // ── identity, an update from the list ──
    {
        Info e = identified();
        e.has_avail = true;
        e.avail.manuf = 0x1286;
        e.avail.type = 0x0001;
        e.avail.version = 0x00010003;
        e.avail.size = 312345;
        e.check = Check::Ok;
        e.checked_s = kNow - 30;
        JsonDocument d = parsed(dump(&e, idle, false));
        CHECK(d["current"]["manuf"] == 0x1286 && d["current"]["image_type"] == 1 && d["current"]["file_version"] == 0x00010002 &&
                  d["current"]["seen_s"] == 90,
              "current: manufacturer, image type, version and how long ago the device asked");
        CHECK(d["available"]["file_version"] == 0x00010003 && d["available"]["size"] == 312345 &&
                  d["available"]["source"] == "SONOFF",
              "available: version, size and the list's name");
        CHECK(d["check"]["state"] == "ok" && d["check"]["age_s"] == 30 && !has(d["check"], "reason"),
              "check ok: its age, no reason");
        CHECK(d["policy"] == "manual", "the default policy is manual");
    }

    // ── a version that is no update for what the device runs now is not offered ──
    {
        Info e = identified();
        e.has_avail = true;
        e.avail.manuf = 0x1286;
        e.avail.type = 0x0001;
        e.avail.version = 0x00010002;   // the version the device runs
        JsonDocument d = parsed(dump(&e, idle, false));
        CHECK(d["available"].isNull(), "an equal version is no update");
        e.avail.version = 1;
        CHECK(parsed(dump(&e, idle, false))["available"].isNull(), "an older version is no update");
        e.avail.version = 0x00010003;
        e.has_avail = false;
        CHECK(parsed(dump(&e, idle, false))["available"].isNull(), "a list entry that was dropped is not offered");
    }

    // ── a failed check carries its code ──
    {
        Info e = identified();
        e.check = Check::Failed;
        e.reason = "unreachable";
        e.checked_s = kNow - 5;
        JsonDocument d = parsed(dump(&e, idle, false));
        CHECK(d["check"]["state"] == "failed" && d["check"]["reason"] == "unreachable" && d["check"]["age_s"] == 5,
              "a failed check: state, reason and age");
        e.check = Check::Checking;
        e.reason = "";
        e.checked_s = 0;
        d = parsed(dump(&e, idle, false));
        CHECK(d["check"]["state"] == "checking" && !has(d["check"], "age_s"), "a running check: no age yet");
    }

    // ── the policy ──
    {
        Info e = identified();
        e.has_policy = true;
        e.pol = otapol::Policy{true, 120, 300};
        JsonDocument d = parsed(dump(&e, idle, false));
        CHECK(d["policy"] == "auto" && d["start"] == "02:00" && d["end"] == "05:00", "auto adds \"start\":\"02:00\",\"end\":\"05:00\"");
        e.pol = otapol::Policy{true, 1320, 1440};
        d = parsed(dump(&e, idle, false));
        CHECK(d["start"] == "22:00" && d["end"] == "24:00", "a window to the end of the day reads 24:00");
        e.pol = otapol::Policy{true, 7, 65};
        d = parsed(dump(&e, idle, false));
        CHECK(d["start"] == "00:07" && d["end"] == "01:05", "minutes are zero padded");
        e.pol = otapol::Policy{};   // manual: a stored window is ignored
        e.has_policy = false;
        d = parsed(dump(&e, idle, false));
        CHECK(d["policy"] == "manual" && !has(d, "start") && !has(d, "end"), "manual has neither");
        e.has_policy = true;   // held but manual: still no window
        e.pol = otapol::Policy{false, 120, 300};
        d = parsed(dump(&e, idle, false));
        CHECK(d["policy"] == "manual" && !has(d, "start"), "a manual policy shows no window whatever it holds");
    }

    // ── what became of "Update to": queued while the worker has the start, the reason it stopped once it has not ──
    {
        Info e = identified();
        e.has_job = true;
        e.job_start = true;
        JsonDocument d = parsed(dump(&e, idle, false));
        CHECK(d["update_start"]["queued"] == true && d["update_start"]["reason"].isNull(), "a start queued or running: queued, no reason yet");
        e.has_job = false;
        e.start_reason = "no_update";
        d = parsed(dump(&e, idle, false));
        CHECK(d["update_start"]["queued"] == false && d["update_start"]["reason"] == "no_update",
              "the worker's refusal reaches the page: not queued, the reason");
        e.has_job = true;
        e.job_start = false;   // a check is what runs: the start's own reason stays visible, nothing is queued
        e.start_reason = "busy";
        d = parsed(dump(&e, idle, false));
        CHECK(d["update_start"]["queued"] == false && d["update_start"]["reason"] == "busy", "a queued check is not a queued start");
        e.start_reason = "";
        CHECK(parsed(dump(&e, idle, true))["update_start"]["reason"].isNull(), "device.ota.get has it too, an empty reason is null");
    }

    // ── the session, for device.ota.get ──
    {
        JsonDocument idle_doc = parsed(dump(nullptr, idle, true));
        CHECK(idle_doc["session"].isNull() && has(idle_doc, "session"), "device.ota.get: \"session\":null while the engine is idle");
        devota::Session s;
        s.state = devota::State::Sending;
        s.ieee = kIeee;
        s.h.manuf = 0x1286;
        s.h.image_type = 1;
        s.h.file_version = 0x00010003;
        s.h.total = 1000;
        s.offset = 250;
        s.since = kNow - 120;
        s.has_query = true;
        s.dev = devota::Query{0x1286, 1, 0x00010002};
        JsonDocument d = parsed(dump(nullptr, s, true));
        const JsonObject o = d["session"];
        CHECK(o["state"] == "sending" && o["ieee"] == "0x00158D0007A1B2C3" && o["manuf"] == 0x1286 && o["image_type"] == 1 &&
                  o["file_version"] == 0x00010003 && o["size"] == 1000 && o["offset"] == 250 && o["pct"] == 25 &&
                  o["fits"] == true && o["reason"] == "" && o["device_status"] == 0 && o["elapsed_s"] == 120,
              "session: the REST fields");
        CHECK(o["device_manuf"] == 0x1286 && o["device_image_type"] == 1 && o["device_version"] == 0x00010002,
              "  and what the device asked for");
        s.has_query = false;
        CHECK(!has(parsed(dump(nullptr, s, true))["session"], "device_version"), "  none before it asked");
        s.state = devota::State::Fetching;
        s.h.total = 312345;
        s.offset = 0;
        d = parsed(dump(nullptr, s, true));
        CHECK(d["session"]["state"] == "fetching" && d["session"]["pct"] == 0, "fetching: the new state, nothing sent yet");
        s.state = devota::State::Failed;
        s.reason = "window_closed";
        CHECK(parsed(dump(nullptr, s, true))["session"]["reason"] == "window_closed", "a failed session keeps its reason");
        // another device's session is shown as it is (the page compares the ieee), the device's own object is not touched
        s.ieee = 0x0000000000000002ULL;
        d = parsed(dump(nullptr, s, true));
        CHECK(d["session"]["ieee"] == "0x0000000000000002" && d["current"].isNull(), "the engine's session whichever device it is for");
        CHECK(!has(parsed(dump(nullptr, s, false)), "session"), "device.get's object never has it");
    }

    // ── the longest object stays small (device.get adds it to every Zigbee device's document) ──
    {
        Info e = identified();
        e.has_avail = true;
        e.avail.manuf = 0x1286;
        e.avail.type = 1;
        e.avail.version = 0xFFFFFFFF;
        e.avail.size = 0xFFFFFFFF;
        e.check = Check::Failed;
        e.reason = "index_too_large";
        e.checked_s = 1;
        e.has_policy = true;
        e.pol = otapol::Policy{true, 1439, 1438};
        e.has_job = e.job_start = true;
        e.start_reason = "too_many";
        const std::string j = dump(&e, idle, false);
        CHECK(j.size() < 420, "device.get's object at its longest is under 420 bytes");
        std::printf("INFO: longest ota object %zu bytes\n", j.size());
    }

    std::printf("%s\n", g_fail ? "FAILED" : "all ok");
    return g_fail != 0;
}
