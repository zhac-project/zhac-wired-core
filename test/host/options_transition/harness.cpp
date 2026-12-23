// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The light `transition` (spec 2026-12-02 §5), in seconds for the user and tenths on the wire:
//   attr_set_transition_bounds   the parser every command shares (main/transition_arg.h)
//   options_transition_roundtrip the option through device_options_set, NVS, boot restore and device.get
//   options_transition_null_unsets  `null` takes it back to "none"
//   options_old_blob_restores_unset a record written before the option existed (R-10a)
// device_options.cpp is the real file; the shadow and the pool under it are plain maps here.
#include <ArduinoJson.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "device_options.h"
#include "device_options_key.h"
#include "device_shadow.h"
#include "ota_feed.h"
#include "transition_arg.h"
#include "zap_store.h"
#include "zigbee_pool.h"

// ── fakes ─────────────────────────────────────────────────────────────────────────────────────
struct Shadow {
    int      occupancy = -1, no_occupancy = -1;   // -1: never set
    int64_t  debounce = -1, throttle = -1;
    uint16_t transition = 0xFFFF;                 // none, as in the real entry
};
static std::map<uint64_t, Shadow> g_shadow;
bool device_shadow_set_occupancy_timeout(uint64_t i, uint16_t s) { g_shadow[i].occupancy = s; return true; }
bool device_shadow_set_no_occupancy_since(uint64_t i, uint16_t s) { g_shadow[i].no_occupancy = s; return true; }
bool device_shadow_set_debounce_ms(uint64_t i, uint32_t ms) { g_shadow[i].debounce = ms; return true; }
bool device_shadow_set_throttle_ms(uint64_t i, uint32_t ms) { g_shadow[i].throttle = ms; return true; }
bool device_shadow_set_transition_ds(uint64_t i, uint16_t ds) { g_shadow[i].transition = ds; return true; }
uint16_t device_shadow_get_transition_ds(uint64_t i) { return g_shadow.count(i) ? g_shadow[i].transition : 0xFFFF; }

// The OTA policy table lives in ota_feed.cpp; here it is a map, and `g_policy_calls` counts what reached it.
static std::map<uint64_t, otapol::Policy> g_policy;
static int g_policy_calls = 0;
bool ota_policy_apply(uint64_t ieee, const otapol::Policy& p) {
    g_policy[ieee] = p;
    g_policy_calls++;
    return true;
}

static ZapDevice g_pool[2];
void zigbee_pool_lock() {}
void zigbee_pool_unlock() {}
ZapDevice* pool_find_by_ieee(uint64_t ieee) {
    for (auto& d : g_pool) if (d.ieee_addr == ieee) return &d;
    return nullptr;
}
ZapDevice* pool_all() { return g_pool; }
uint16_t pool_count() { return 2; }
bool zap_store_is_ready() { return true; }

static const uint64_t kLamp = 0x00124B0001020304ull, kOther = 0x00124B00AABBCCDDull;

// ── checks ────────────────────────────────────────────────────────────────────────────────────
static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

static bool set(uint64_t ieee, const char* json) { return device_options_set(ieee, json, std::strlen(json)); }
static std::string stored(uint64_t ieee) {
    char key[16], b[256] = "";
    opt_key(ieee, key);
    nvs_handle_t h = 0;
    nvs_open("zhac_opt", NVS_READONLY, &h);
    size_t n = sizeof(b);
    if (nvs_get_str(h, key, b, &n) != ESP_OK) b[0] = '\0';
    return b;
}
static void put_raw(uint64_t ieee, const char* json) {   // a record as some firmware wrote it
    char key[16];
    opt_key(ieee, key);
    nvs_handle_t h = 0;
    nvs_open("zhac_opt", NVS_READWRITE, &h);
    nvs_set_str(h, key, json);
}
static void fresh() {   // a new boot with an empty store and shadow
    fake_nvs_clear();
    g_shadow.clear();
    g_policy.clear();
    g_policy_calls = 0;
}
static void reboot() {  // the shadow and the policy table are RAM: gone; NVS stays
    g_shadow.clear();
    g_policy.clear();
    device_options_restore_all();
}

// A command's `transition`, as the WebSocket / REST / group parsers read it.
static bool arg(const char* json, int32_t* ds) {
    JsonDocument d;
    if (deserializeJson(d, json)) return false;
    return transition_arg(d["transition"], ds);
}

static void attr_set_transition_bounds() {
    std::printf("-- attr_set_transition_bounds\n");
    int32_t ds = -2;
    expect("0 s is accepted and is 0 (instant), not 'none'", arg("{\"transition\":0}", &ds) && ds == 0);
    expect("2.5 s is 25 tenths", arg("{\"transition\":2.5}", &ds) && ds == 25);
    expect("6553.4 s is the top: 65534", arg("{\"transition\":6553.4}", &ds) && ds == 65534);
    expect("a whole number of seconds", arg("{\"transition\":3}", &ds) && ds == 30);
    expect("0.04 s rounds to the nearest tenth: 0", arg("{\"transition\":0.04}", &ds) && ds == 0);
    expect("0.06 s rounds to 1", arg("{\"transition\":0.06}", &ds) && ds == 1);
    expect("6553.44 s rounds to 65534", arg("{\"transition\":6553.44}", &ds) && ds == 65534);
    expect("absent: -1, the device option applies", (ds = -2, arg("{}", &ds)) && ds == -1);
    expect("null: -1 as well", (ds = -2, arg("{\"transition\":null}", &ds)) && ds == -1);

    expect("6553.5 s is refused (65535 is the 'none' marker)", !arg("{\"transition\":6553.5}", &ds));
    expect("-1 is refused", !arg("{\"transition\":-1}", &ds));
    expect("-0.04 is refused, not rounded to 0", !arg("{\"transition\":-0.04}", &ds));
    expect("the string \"2\" is refused", !arg("{\"transition\":\"2\"}", &ds));
    expect("true is refused", !arg("{\"transition\":true}", &ds));
    expect("an array is refused", !arg("{\"transition\":[2]}", &ds));
    expect("an object is refused", !arg("{\"transition\":{}}", &ds));
    expect("a number past any range is refused", !arg("{\"transition\":99999999999999999999}", &ds));
    JsonDocument d;
    d["transition"] = std::nan("");
    expect("NaN is refused", !transition_arg(d["transition"], &ds));
    d["transition"] = HUGE_VAL;
    expect("infinity is refused", !transition_arg(d["transition"], &ds));
    JsonDocument none;
    expect("a missing JSON value (no such key at all) is 'not given'", (ds = -2, transition_arg(none["transition"], &ds)) && ds == -1);

    // device.get: seconds with one decimal, null for none.
    const struct { uint16_t ds; const char* json; } get[] = {
        {0xFFFF, "{\"transition\":null}"}, {0, "{\"transition\":0}"}, {25, "{\"transition\":2.5}"},
        {1, "{\"transition\":0.1}"}, {65534, "{\"transition\":6553.4}"}};
    for (const auto& g : get) {
        JsonDocument o;
        transition_to_json(o.to<JsonObject>(), g.ds);
        std::string s;
        serializeJson(o, s);
        expect(g.json, s == g.json);
    }
}

static void options_transition_roundtrip() {
    std::printf("-- options_transition_roundtrip\n");
    fresh();
    expect("2.5 s is accepted", set(kLamp, "{\"ieee\":\"0x00124B0001020304\",\"transition\":2.5}"));
    expect("  the shadow has 25 tenths", g_shadow[kLamp].transition == 25);
    expect("  stored as seconds, without the ieee", stored(kLamp) == "{\"transition\":2.5}");
    reboot();
    expect("after a reboot the shadow has 25 tenths again", g_shadow[kLamp].transition == 25);
    expect("  and nothing else was invented", g_shadow[kLamp].occupancy == -1 && g_shadow[kLamp].debounce == -1);

    expect("another option in a later call keeps it", set(kLamp, "{\"occupancy_timeout\":90}") &&
           stored(kLamp) == "{\"transition\":2.5,\"occupancy_timeout\":90}" && g_shadow[kLamp].transition == 25);
    expect("and the transition is changed without touching the others",
           set(kLamp, "{\"transition\":0.04}") && g_shadow[kLamp].transition == 0 && g_shadow[kLamp].occupancy == 90 &&
           stored(kLamp) == "{\"transition\":0,\"occupancy_timeout\":90}");
    expect("0 s is a value (instant), stored", stored(kLamp).find("\"transition\":0,") != std::string::npos);
    expect("6553.4 s is the top", set(kLamp, "{\"transition\":6553.4}") && g_shadow[kLamp].transition == 65534);
    reboot();
    expect("  and survives a reboot", g_shadow[kLamp].transition == 65534 && g_shadow[kLamp].occupancy == 90);
    expect("a value with more digits is stored as the tenth it is used as",
           set(kLamp, "{\"transition\":2.54}") && g_shadow[kLamp].transition == 25 &&
           stored(kLamp).find("\"transition\":2.5,") != std::string::npos);
    expect("another device is not touched", g_shadow.count(kOther) == 0 && stored(kOther).empty());

    // Refused: nothing changes, neither the shadow nor the record -- also not the other fields of the same call.
    set(kLamp, "{\"transition\":1.5}");
    const std::string before = stored(kLamp);
    for (const char* bad : {"{\"transition\":6553.5}", "{\"transition\":-1}", "{\"transition\":\"2\"}",
                            "{\"transition\":true}", "{\"transition\":[]}",
                            "{\"throttle_ms\":500,\"transition\":6553.5}"}) {
        expect(bad, !set(kLamp, bad) && g_shadow[kLamp].transition == 15 && g_shadow[kLamp].throttle == -1 &&
                    stored(kLamp) == before);
    }
    expect("a device that is not paired is refused", !set(0x1122334455667788ull, "{\"transition\":1}"));

    // The longest record: every option at its top still fits the stored text.
    fresh();
    expect("all six options at their top are stored", set(kLamp,
           "{\"occupancy_timeout\":65535,\"no_occupancy_since\":65535,\"flood_protection\":3600000,"
           "\"debounce_ms\":3600000,\"throttle_ms\":3600000,\"transition\":6553.4}"));
    reboot();
    expect("  and restored whole", g_shadow[kLamp].transition == 65534 && g_shadow[kLamp].occupancy == 65535 &&
           g_shadow[kLamp].no_occupancy == 65535 && g_shadow[kLamp].debounce == 3600000 &&
           g_shadow[kLamp].throttle == 3600000);
}

static void options_transition_null_unsets() {
    std::printf("-- options_transition_null_unsets\n");
    fresh();
    set(kLamp, "{\"transition\":2.5,\"debounce_ms\":200}");
    expect("a transition is set", g_shadow[kLamp].transition == 25);
    expect("null is accepted", set(kLamp, "{\"transition\":null}"));
    expect("  the shadow is back to none (0xFFFF), not 0", g_shadow[kLamp].transition == 0xFFFF);
    expect("  the record has no transition, the other option stays", stored(kLamp) == "{\"debounce_ms\":200}");
    reboot();
    expect("after a reboot it is still none", g_shadow[kLamp].transition == 0xFFFF && g_shadow[kLamp].debounce == 200);
    expect("null on a device that never had one is fine", set(kOther, "{\"transition\":null}") &&
           g_shadow[kOther].transition == 0xFFFF && stored(kOther) == "{}");
    set(kLamp, "{\"transition\":1}");
    expect("null in the same call as another option: both apply",
           set(kLamp, "{\"transition\":null,\"throttle_ms\":50}") && g_shadow[kLamp].transition == 0xFFFF &&
           g_shadow[kLamp].throttle == 50);
    expect("an option call without `transition` leaves a set one alone",
           set(kLamp, "{\"transition\":3}") && set(kLamp, "{\"throttle_ms\":60}") && g_shadow[kLamp].transition == 30);
    device_options_forget(kLamp);
    reboot();
    expect("a hard remove forgets it", g_shadow.count(kLamp) == 0 && stored(kLamp).empty());
}

static void options_old_blob_restores_unset() {
    std::printf("-- options_old_blob_restores_unset (R-10a)\n");
    fresh();
    // The longest record the firmware before this option wrote: five options at their top. Plus a shorter one.
    put_raw(kLamp, "{\"occupancy_timeout\":65535,\"no_occupancy_since\":65535,\"flood_protection\":3600000,"
                   "\"debounce_ms\":3600000,\"throttle_ms\":3600000}");
    put_raw(kOther, "{\"occupancy_timeout\":120}");
    device_options_restore_all();
    expect("an old full record restores every option it had", g_shadow[kLamp].occupancy == 65535 &&
           g_shadow[kLamp].no_occupancy == 65535 && g_shadow[kLamp].debounce == 3600000 &&
           g_shadow[kLamp].throttle == 3600000);
    expect("  with the transition unset", g_shadow[kLamp].transition == 0xFFFF);
    expect("an old short record restores, transition unset", g_shadow[kOther].occupancy == 120 &&
           g_shadow[kOther].transition == 0xFFFF);
    expect("nothing was rewritten or dropped", stored(kOther) == "{\"occupancy_timeout\":120}");
    expect("a transition added to the old full record is kept next to all five",
           set(kLamp, "{\"transition\":6553.4}") && g_shadow[kLamp].transition == 65534 &&
           stored(kLamp).find("\"throttle_ms\":3600000") != std::string::npos &&
           stored(kLamp).find("\"occupancy_timeout\":65535") != std::string::npos);
    reboot();
    expect("  and all six come back after a reboot", g_shadow[kLamp].transition == 65534 &&
           g_shadow[kLamp].occupancy == 65535 && g_shadow[kLamp].throttle == 3600000);
    // A record with a transition read by the firmware before it (downgrade) is that firmware's business: its
    // opts_valid ignores keys it does not know and its merge keeps them -- the text is plain JSON.
}

// The per-device OTA policy (R10): three options, kept in the same record and handed to ota_feed at boot and on save.
static void options_ota_policy() {
    std::printf("-- options_ota_policy\n");
    const char* kAuto = "{\"ota_policy\":\"auto\",\"ota_start\":120,\"ota_end\":300}";
    fresh();
    expect("auto 02:00..05:00 is accepted", set(kLamp, kAuto));
    expect("  the table has it", g_policy.count(kLamp) && g_policy[kLamp].automatic && g_policy[kLamp].start == 120 &&
                                  g_policy[kLamp].end == 300);
    expect("  stored with the others' format", stored(kLamp) == kAuto);
    reboot();
    expect("after a reboot the table has it again", g_policy.count(kLamp) && g_policy[kLamp].automatic &&
                                                       g_policy[kLamp].start == 120 && g_policy[kLamp].end == 300);
    expect("  and nothing else was invented", g_policy.size() == 1 && g_shadow[kLamp].occupancy == -1);

    g_policy_calls = 0;
    expect("another option in a later call leaves the policy alone", set(kLamp, "{\"throttle_ms\":50}") && g_policy_calls == 0 &&
           g_policy[kLamp].automatic && stored(kLamp) == "{\"ota_policy\":\"auto\",\"ota_start\":120,\"ota_end\":300,\"throttle_ms\":50}");
    expect("a window across midnight", set(kLamp, "{\"ota_policy\":\"auto\",\"ota_start\":1320,\"ota_end\":360}") &&
           g_policy[kLamp].start == 1320 && g_policy[kLamp].end == 360 && g_shadow[kLamp].throttle == 50);
    expect("0..1440 is always", set(kLamp, "{\"ota_policy\":\"auto\",\"ota_start\":0,\"ota_end\":1440}") &&
           g_policy[kLamp].start == 0 && g_policy[kLamp].end == 1440);
    expect("the other device has none", g_policy.count(kOther) == 0 && stored(kOther).empty());

    // manual: the stored window goes with it
    expect("manual is accepted", set(kLamp, "{\"ota_policy\":\"manual\"}") && !g_policy[kLamp].automatic);
    expect("  stored as manual, the old window dropped", stored(kLamp) == "{\"ota_policy\":\"manual\",\"throttle_ms\":50}");
    reboot();
    expect("  and manual after a reboot", g_policy.count(kLamp) && !g_policy[kLamp].automatic);
    expect("manual with a window sent along keeps no window",
           set(kLamp, "{\"ota_policy\":\"manual\",\"ota_start\":10,\"ota_end\":20}") && !g_policy[kLamp].automatic &&
           stored(kLamp).find("ota_start") == std::string::npos && stored(kLamp).find("ota_end") == std::string::npos);

    // refused: nothing changes, not the table, the record or the other fields of the same call
    set(kLamp, kAuto);
    const std::string before = stored(kLamp);
    g_policy_calls = 0;
    for (const char* bad : {"{\"ota_policy\":\"auto\"}", "{\"ota_policy\":\"auto\",\"ota_start\":120}",
                            "{\"ota_start\":10,\"ota_end\":20}", "{\"ota_start\":10}",
                            "{\"ota_policy\":\"auto\",\"ota_start\":300,\"ota_end\":300}",
                            "{\"ota_policy\":\"auto\",\"ota_start\":0,\"ota_end\":1441}",
                            "{\"ota_policy\":\"auto\",\"ota_start\":-1,\"ota_end\":60}",
                            "{\"ota_policy\":\"auto\",\"ota_start\":\"02:00\",\"ota_end\":\"05:00\"}",
                            "{\"ota_policy\":\"auto\",\"ota_start\":1.5,\"ota_end\":60}",
                            "{\"ota_policy\":\"sometimes\"}", "{\"ota_policy\":true}", "{\"ota_policy\":null}",
                            "{\"ota_start\":null}", "{\"ota_end\":null}", "{\"throttle_ms\":500,\"ota_policy\":null}",
                            "{\"ota_policy\":\"auto\",\"ota_start\":null,\"ota_end\":60}",
                            "{\"throttle_ms\":500,\"ota_policy\":\"auto\"}"}) {
        expect(bad, !set(kLamp, bad) && g_policy_calls == 0 && g_policy[kLamp].start == 120 && g_policy[kLamp].end == 300 &&
                    g_shadow[kLamp].throttle == 50 && stored(kLamp) == before);
    }
    // a refused null left nothing in the record, so the boot restores the device whole (it used to store the null and then
    // lose every option of the device at the next boot)
    reboot();
    expect("after refused nulls the record still restores", g_policy[kLamp].automatic && g_policy[kLamp].start == 120 &&
                                                              g_policy[kLamp].end == 300 && g_shadow[kLamp].throttle == 50 &&
                                                              stored(kLamp) == before);
    expect("a device that is not paired is refused", !set(0x1122334455667788ull, kAuto) && g_policy.count(0x1122334455667788ull) == 0);

    // the longest record: six options at their top and the three keys, under the 255 bytes the store keeps
    fresh();
    expect("all six options and the policy are stored", set(kLamp,
           "{\"occupancy_timeout\":65535,\"no_occupancy_since\":65535,\"flood_protection\":3600000,"
           "\"debounce_ms\":3600000,\"throttle_ms\":3600000,\"transition\":6553.4,"
           "\"ota_policy\":\"auto\",\"ota_start\":1439,\"ota_end\":1440}"));
    std::printf("      longest stored record: %zu bytes\n", stored(kLamp).size());
    expect("  the whole record is there (under 255 bytes)", stored(kLamp).size() > 192 && stored(kLamp).size() < 255);
    reboot();
    expect("  and restored whole", g_shadow[kLamp].transition == 65534 && g_shadow[kLamp].throttle == 3600000 &&
           g_policy[kLamp].automatic && g_policy[kLamp].start == 1439 && g_policy[kLamp].end == 1440);

    // a record from before the policy existed, and one that is not valid, at boot
    fresh();
    put_raw(kLamp, "{\"occupancy_timeout\":65535,\"no_occupancy_since\":65535,\"flood_protection\":3600000,"
                   "\"debounce_ms\":3600000,\"throttle_ms\":3600000}");
    put_raw(kOther, "{\"debounce_ms\":5,\"ota_policy\":\"auto\"}");
    device_options_restore_all();
    expect("an old record restores with no policy call (manual is the default)", g_policy.count(kLamp) == 0 && g_shadow[kLamp].debounce == 3600000);
    expect("a stored record whose policy is not valid is skipped whole, as for the other options",
           g_policy.count(kOther) == 0 && g_shadow.count(kOther) == 0);

    // a hard remove: the policy goes back to manual in the table
    fresh();
    set(kLamp, kAuto);
    device_options_forget(kLamp);
    expect("a hard remove releases the policy", g_policy.count(kLamp) && !g_policy[kLamp].automatic && stored(kLamp).empty());
}

int main() {
    g_pool[0].ieee_addr = kLamp;
    g_pool[1].ieee_addr = kOther;
    attr_set_transition_bounds();
    options_transition_roundtrip();
    options_transition_null_unsets();
    options_old_blob_restores_unset();
    options_ota_policy();
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\ntransition options OK\n", g_fail);
    return g_fail;
}
