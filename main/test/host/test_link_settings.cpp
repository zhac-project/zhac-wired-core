// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The weak-link settings (link_settings.h, R8): `link_thresholds` of settings.set merged into the current limits, all or
// nothing, and the JSON the hub reports them in (status, the device list's weak flags).
#include "link_settings.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace zblink;

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

static bool apply(const char* json, Thresholds& t) {
    JsonDocument d;
    if (deserializeJson(d, json)) return false;
    return apply_link_thresholds(d.as<JsonVariantConst>(), t);
}

int main() {
    // partial_update_keeps_other_keys
    {
        Thresholds t;
        t.rejoins = 5;   // a limit the owner set earlier
        CHECK(apply(R"({"lqi":70})", t), "a subset of the keys is accepted");
        CHECK(t.lqi == 70 && t.rejoins == 5 && t.rssi == -85 && t.route_changes == 12 && t.fail_pct == 20,
              "  the named key changes, every other limit stays as it was");
        CHECK(apply(R"({"rssi":0,"fail_pct":100,"route_changes":0,"rejoins":99})", t), "every other key, 0 and the edges");
        CHECK(t.rssi == 0 && t.fail_pct == 100 && t.route_changes == 0 && t.rejoins == 99 && t.lqi == 70,
              "  0 turns a flag off, 100 and 99 are the top of their ranges");
        Thresholds before = t;
        CHECK(apply("{}", t) && t == before, "an empty object is accepted and changes nothing");
    }
    // non_object_refused
    {
        Thresholds t;
        const Thresholds def;
        for (const char* j : {"70", "\"lqi\"", "[70]", "true", "null"}) {
            const bool ok = apply(j, t);
            CHECK(!ok && t == def, j);
        }
        JsonDocument d;   // no such key at all: a null variant
        CHECK(!apply_link_thresholds(d["link_thresholds"], t), "a missing value is not an object");
    }
    // float_refused: a decimal, a number in a string, a boolean, a null
    {
        Thresholds t;
        const Thresholds def;
        for (const char* j : {R"({"lqi":80.5})", R"({"lqi":80.0})", R"({"lqi":"80"})", R"({"lqi":true})", R"({"lqi":null})",
                              R"({"lqi":[80]})", R"({"rssi":-85.5})"}) {
            const bool ok = apply(j, t);
            CHECK(!ok && t == def, j);
        }
    }
    // out_of_range_changes_nothing: one bad key in several leaves every key as it was
    {
        Thresholds t;
        t.lqi = 90;
        const Thresholds before = t;
        CHECK(!apply(R"({"lqi":70,"rssi":-111})", t) && t == before, "lqi fine, rssi -111: refused, lqi not applied");
        CHECK(!apply(R"({"rssi":-29})", t) && t == before, "rssi -29: refused");
        CHECK(!apply(R"({"lqi":256})", t) && t == before, "lqi 256: refused");
        CHECK(!apply(R"({"lqi":-1})", t) && t == before, "lqi -1: refused");
        CHECK(!apply(R"({"fail_pct":101})", t) && t == before, "fail_pct 101: refused");
        CHECK(!apply(R"({"route_changes":100})", t) && t == before, "route_changes 100: refused");
        CHECK(!apply(R"({"rejoins":100})", t) && t == before, "rejoins 100: refused");
        CHECK(!apply(R"({"lqi":70,"colour":1})", t) && t == before, "an unknown key: refused, lqi not applied");
        CHECK(!apply(R"({"lqi":99999999999})", t) && t == before, "a number past any range: refused");
    }
    // the JSON the status carries
    {
        Thresholds t;
        JsonDocument d;
        link_thresholds_json(d.to<JsonObject>(), t);
        std::string s;
        serializeJson(d, s);
        CHECK(s == R"({"lqi":80,"rssi":-85,"route_changes":12,"fail_pct":20,"rejoins":3})", "the defaults, in the key names settings.set takes");
        // every key of the report is a key the settings take back: the page can send what it read
        Thresholds back;
        back.lqi = 1; back.rssi = -40; back.route_changes = 1; back.fail_pct = 1; back.rejoins = 1;
        CHECK(apply_link_thresholds(d.as<JsonVariantConst>(), back) && back == t, "  and settings.set takes the report back as it is");
    }
    // the weak array
    {
        JsonDocument d;
        JsonObject o = d.to<JsonObject>();
        link_add_weak(o, 0);
        CHECK(o["weak"].is<JsonArray>() && o["weak"].size() == 0, "no flag: an empty array");
        JsonDocument d2;
        JsonObject o2 = d2.to<JsonObject>();
        link_add_weak(o2, kLqi | kRoutes | kRejoins);
        std::string s;
        serializeJson(d2, s);
        CHECK(s == R"({"weak":["lqi","routes","rejoins"]})", "flags in the order of their bits, by name");
        JsonDocument d3;
        JsonObject o3 = d3.to<JsonObject>();
        link_add_weak(o3, 0x1F);
        s.clear();
        serializeJson(d3, s);
        CHECK(s == R"({"weak":["lqi","rssi","routes","failures","rejoins"]})", "all five");
        CHECK(s.size() < 60, "  44 bytes of names at most, as the list rows budget");
    }

    std::printf("%s (%d failed)\n", g_fail ? "FAILED" : "all passed", g_fail);
    return g_fail ? 1 : 0;
}
