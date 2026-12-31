// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// main/home_modes.cpp over a small shadow: see run.sh.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

#include "device_shadow.h"
#include "home_modes.h"
#include "local_dev.h"
#include "nvs.h"

void fake_nvs_cut(int writes_left);

static int s_fail = 0;
#define CHECK(c, m) do { if (!(c)) { s_fail++; printf("  FAIL: %s (line %d)\n", m, __LINE__); } else printf("  ok:   %s\n", m); } while (0)

// ── the neighbours ──
static std::map<std::string, ZclAttribute> s_shadow;
static int     s_events = 0, s_soon = 0;
static uint8_t s_last_hop = 0;
static bool    s_device = false, s_announced = false;
static int     s_reloads = 0;
static device_cmd_local_fn   s_set = nullptr;
static zhac_local_exposes_fn s_exposes = nullptr;

bool device_shadow_keep(uint64_t ieee, const ZclAttribute* a) {
    if (ieee != kHomeIeee) return false;
    auto it = s_shadow.find(a->key);
    if (it != s_shadow.end() && it->second.val_type == a->val_type &&
        (a->val_type == VAL_STR ? !strcmp(it->second.str_val, a->str_val) : it->second.int_val == a->int_val)) return true;
    s_shadow[a->key] = *a;
    s_last_hop = a->hop;
    s_events++;
    return true;
}
bool device_shadow_get_attr(uint64_t, const char* key, ShadowAttr* out) {
    auto it = s_shadow.find(key);
    if (it == s_shadow.end()) return false;
    *out = ShadowAttr{};
    snprintf(out->key, sizeof(out->key), "%s", key);
    out->val_type = it->second.val_type;
    if (out->val_type == VAL_STR) snprintf(out->str_val, sizeof(out->str_val), "%s", it->second.str_val);
    else out->int_val = it->second.int_val;
    return true;
}
ShadowAttr* device_shadow_copy_attrs(uint64_t ieee, uint16_t* n) {
    *n = static_cast<uint16_t>(s_shadow.size());
    auto* a = static_cast<ShadowAttr*>(calloc(s_shadow.size() + 1, sizeof(ShadowAttr)));
    size_t i = 0;
    for (auto& kv : s_shadow) device_shadow_get_attr(ieee, kv.first.c_str(), &a[i++]);
    return a;
}
bool device_shadow_remove_attr(uint64_t, const char* key) { return s_shadow.erase(key) > 0; }
void device_shadow_persist_soon(uint64_t) { s_soon++; }
uint8_t device_cmd_hop() { return 3; }
void local_dev_register(uint64_t, device_cmd_local_fn cmd, zhac_local_exposes_fn exposes) { s_set = cmd; s_exposes = exposes; }
void local_dev_reconcile(uint64_t, const char*, const char*, bool want, bool announce) {
    s_device = want || (s_device && !announce);
    if (s_device == false) s_shadow.clear();   // the shadow of a removed device goes with it
    s_announced = announce;
}

void simple_rules_reload() { s_reloads++; }

// ── what the tests do ──
static std::string s_err;
static bool save(const char* json) {
    static HomeModes c;
    char err[128] = "";
    const bool ok = home_modes_from_json(json, strlen(json), &c, err, sizeof(err)) && home_modes_apply(c, err, sizeof(err));
    s_err = err;
    return ok;
}
static void boot() { home_modes_early_init(); home_modes_attach_device(); home_modes_start(); }
static std::string value(const char* key) {
    ShadowAttr a{};
    if (!device_shadow_get_attr(kHomeIeee, key, &a)) return "none";
    return a.val_type == VAL_STR ? a.str_val : std::to_string(a.int_val);
}
static DevCmdResult set(const char* key, DevCmdValue v) { return s_set(kHomeIeee, key, &v); }
static std::string state() {
    JsonDocument d;
    home_modes_state(d.to<JsonArray>());
    std::string s;
    serializeJson(d, s);
    return s;
}

static const char* kThree = R"({"modes":[{"name":"mode","type":"list","options":["home","away","night"]},)"
                            R"({"name":"guests","type":"switch"},{"name":"target","type":"number","min":5,"max":30}]})";

int main() {
    boot();
    CHECK(!s_device && s_shadow.empty() && state() == "[]", "nothing set up: no device");
    CHECK(set("mode", device_cmd_str("home")) == DEVCMD_NO_CONVERTER, "a write then finds nothing");

    CHECK(save(kThree) && s_device && s_announced && s_reloads == 1, "a save brings the device, and the rules look for it again");
    CHECK(value("mode") == "home" && value("guests") == "0" && value("target") == "5", "with a first value for each mode");
    char buf[512];
    const size_t n = s_exposes(kHomeIeee, buf, sizeof(buf));
    CHECK(std::string(buf, n) == R"([{"name":"mode","type":"enum","access":7,"values":["home","away","night"]},)"
                                 R"({"name":"guests","type":"binary","access":7},)"
                                 R"({"name":"target","type":"numeric","access":7,"value_min":5,"value_max":30,"value_step":1}])", "and its exposes");
    CHECK(s_exposes(kHomeIeee, buf, 40) == 0, "exposes that do not fit are none, not cut");

    s_events = s_soon = 0;
    CHECK(set("mode", device_cmd_str("away")) == DEVCMD_OK && value("mode") == "away" && s_events == 1 && s_last_hop == 3, "a write is kept, with the rule hops behind it");
    CHECK(s_soon == 1, "and written to flash soon");
    CHECK(set("mode", device_cmd_str("away")) == DEVCMD_OK && s_events == 1, "the same value again is no event");
    CHECK(set("mode", device_cmd_str("party")) == DEVCMD_BAD_VALUE && value("mode") == "away", "a word that is no option changes nothing");
    CHECK(set("guests", device_cmd_bool(true)) == DEVCMD_OK && value("guests") == "1" && set("guests", device_cmd_int(0)) == DEVCMD_OK && value("guests") == "0", "a switch takes a bool and 0/1");
    CHECK(set("target", device_cmd_float(21.0)) == DEVCMD_OK && value("target") == "21" && set("target", device_cmd_int(31)) == DEVCMD_BAD_VALUE, "a number takes its range");
    s_soon = 0;
    CHECK(set("target", device_cmd_float(20.9999999)) == DEVCMD_BAD_VALUE && value("target") == "21", "a decimal is refused, not rounded");
    CHECK(set("target", device_cmd_int(22)) == DEVCMD_OK && s_soon == 0 && set("target", device_cmd_int(21)) == DEVCMD_OK, "a number goes to flash with the other states");
    CHECK(set("nope", device_cmd_bool(true)) == DEVCMD_NO_CONVERTER, "an unknown mode is refused");
    CHECK(state().find(R"("options":["home","away","night"],"value":"away")") != std::string::npos && state().find(R"("value":false)") != std::string::npos &&
          state().find(R"("value":21)") != std::string::npos, "the page gets the values");

    boot();
    CHECK(s_device && value("mode") == "away" && value("target") == "21", "a restart keeps the values");

    CHECK(save(R"({"modes":[{"name":"mode","type":"list","options":["home","away"]},{"name":"target","type":"number","min":22,"max":30}]})") &&
          value("mode") == "away" && value("target") == "22" && value("guests") == "none", "a save keeps what still fits, resets what does not, drops what is gone");
    CHECK(save(R"({"modes":[{"name":"mode","type":"list","options":["day","dark"]}]})") && value("mode") == "day", "an option that is gone falls back to the first");

    fake_nvs_cut(0);
    CHECK(!save(kThree) && !s_err.empty() && value("mode") == "day" && value("guests") == "none", "a save the flash refuses changes nothing");
    fake_nvs_cut(-1);

    CHECK(save(R"({"modes":[]})") && !s_device && s_shadow.empty() && state() == "[]", "an empty save takes the device away");
    boot();
    CHECK(!s_device, "and it stays away");
    s_device = true;
    nvs_set_blob(1, "cfg", "junk", 4);
    boot();
    CHECK(s_device && state() == "[]", "a stored setup this firmware cannot read leaves the device record (its name) alone");

    if (s_fail) printf("%d mismatch(es)\n", s_fail);
    return s_fail;
}
