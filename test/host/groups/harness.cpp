// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Group JSON at the sizes the store allows (review F10): grp_to_json() and
// group_list_json() are cut verbatim out of main/ (run.sh); the store under
// them is a plain array here. Every output must be complete, valid JSON that
// fits its buffer, or a reported failure (0) -- never a broken list or a
// length past the buffer.
#include <ArduinoJson.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <initializer_list>
#include "groups_store.h"
#include "device_cmd.h"
#include "zap_common.h"

size_t group_list_json(char* out, size_t cap);
size_t group_cmd(const char* body, size_t len, char* out, size_t cap);
bool   group_update(const char* body, size_t len, char* out, size_t cap, size_t* n, bool* found);

GrpRecord g_store[GRP_MAX_GROUPS];
uint16_t  g_count = 0;
uint16_t grp_load_all(GrpRecord* out, uint16_t max) {
    const uint16_t n = g_count < max ? g_count : max;
    std::memcpy(out, g_store, n * sizeof(GrpRecord));
    return n;
}

bool grp_find(uint16_t id, GrpRecord& out) {
    for (uint16_t i = 0; i < g_count; i++) if (g_store[i].id == id) { out = g_store[i]; return true; }
    return false;
}
static bool g_save_ok = true;
bool grp_save(const GrpRecord& r) {
    for (uint16_t i = 0; g_save_ok && i < g_count; i++) if (g_store[i].id == r.id) { g_store[i] = r; return true; }
    return false;
}
// The device layer: remember what each member was sent.
DevCmdValue device_cmd_number(double d) { DevCmdValue v{}; v.kind = DEVCMD_FLOAT; v.f = d; return v; }
static std::string g_sent;
// A command's transition (tenths) is written "@25" after the value; -1 (the device's option) leaves nothing.
DevCmdResult device_cmd_set_attr_ex(uint64_t, uint8_t, const char* key, const DevCmdValue* v, int32_t transition_ds) {
    char one[64], tr[16] = "";
    if (transition_ds != -1) std::snprintf(tr, sizeof(tr), "@%d", (int)transition_ds);
    if (v->kind == DEVCMD_STR) std::snprintf(one, sizeof(one), "%s=%s%s;", key, v->s, tr);
    else if (v->kind == DEVCMD_BOOL) std::snprintf(one, sizeof(one), "%s=%s%s;", key, v->b ? "true" : "false", tr);
    else std::snprintf(one, sizeof(one), "%s=%lld%s;", key, (long long)v->i, tr);
    g_sent += one;
    return DEVCMD_OK;
}
DevCmdResult device_cmd_set_attr(uint64_t ieee, uint8_t ep, const char* key, const DevCmdValue* v) {
    return device_cmd_set_attr_ex(ieee, ep, key, v, -1);
}
// device_cmd_json.cpp's set message (W6-T2) links against it; no group command sends one.
DevCmdResult device_cmd_set_many(uint64_t ieee, uint8_t ep, const DevCmdKeyValue* kv, size_t n, int32_t transition_ds,
                                 DevCmdResult*) {
    DevCmdResult r = DEVCMD_OK;
    for (size_t i = 0; i < n; ++i) if (r == DEVCMD_OK) r = device_cmd_set_attr_ex(ieee, ep, kv[i].key, &kv[i].v, transition_ds);
    return r;
}
const char* device_cmd_result_str(DevCmdResult) { return "value must be bool / number / string"; }
// The members' own fade option (device_shadow_set_transition_ds): 0xFFFF = none.
static uint64_t g_fading = 0;   // the member that has one
uint16_t device_shadow_get_transition_ds(uint64_t ieee) { return ieee == g_fading ? 20 : 0xFFFF; }
// Native ZCL groups (research 2026-11-18 B5): the group the mirror matches, who sleeps, what went out as a
// groupcast ("gid/cmd;"), and whether the radio took it.
static uint16_t    g_native = 0;
static std::string g_asked, g_gc;
static uint64_t    g_sleepy = 0;
static bool        g_gc_ok = true;
uint16_t dgm_group_of(const uint64_t* ieee, const uint8_t* ep, uint8_t n) {
    char one[40];
    for (uint8_t i = 0; i < n; i++) {
        std::snprintf(one, sizeof(one), "%s%llx/%u", i ? "," : "", (unsigned long long)ieee[i], ep[i]);
        g_asked += one;
    }
    g_asked += ";";
    return g_native;
}
bool esp_zb_is_sleepy(uint64_t ieee) { return ieee == g_sleepy; }
// The pool: each member's server clusters per endpoint (review 2026-11-19 P4 #1).
static ZapDevice g_devs[4];
static uint8_t   g_dev_count = 0;
static void pool_device(uint64_t ieee, uint8_t ep, std::initializer_list<uint16_t> clusters) {
    ZapDevice& d = g_devs[g_dev_count++];
    d = ZapDevice{};
    d.ieee_addr = ieee;
    d.endpoint_count = 1;
    d.endpoints[0] = ep;
    uint8_t n = 0;
    for (uint16_t c : clusters) d.clusters[0][n++] = c;
}
bool zigbee_pool_with_device(uint64_t ieee, void (*fn)(ZapDevice*, void*), void* ctx) {
    for (uint8_t i = 0; i < g_dev_count; i++) {
        if (g_devs[i].ieee_addr == ieee) { fn(&g_devs[i], ctx); return true; }
    }
    return false;
}
bool esp_zb_groupcast_onoff(uint16_t gid, uint8_t c) {
    g_gc += std::to_string(gid) + "/" + std::to_string(c) + ";";
    return g_gc_ok;
}
static std::string g_alarm;   // what a groupcast told the alarm (a command per member passes device_cmd's hook instead)
void alarm_command_seen(uint64_t ieee, const char* key, const DevCmdValue& v) {
    g_alarm += std::to_string(ieee & 0xF) + ":" + key + "=" + (v.kind == DEVCMD_INT ? std::to_string(v.i) : "?") + ";";
}
static std::string cmd(const char* body) {
    g_alarm.clear();
    char out[128];
    g_sent.clear();
    g_asked.clear();
    g_gc.clear();
    const size_t n = group_cmd(body, std::strlen(body), out, sizeof(out));
    return std::string(out, n);
}

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}
static GrpRecord group(uint16_t id, const char* name, uint8_t members) {
    GrpRecord r{};
    r.id = id;
    std::strncpy(r.name, name, sizeof(r.name) - 1);
    r.member_count = members;
    for (uint8_t i = 0; i < members; i++) r.members[i] = {0xA4C1380000000000ull + i, 255};
    return r;
}
static bool valid(const char* s, size_t n, size_t want_groups) {
    JsonDocument d;
    return !deserializeJson(d, s, n) && d["groups"].as<JsonArray>().size() == want_groups;
}

// group.update: a group that is not there and a save that flash refused are two answers.
static void test_update() {
    char out[GRP_JSON_MAX];
    size_t n = 0;
    bool found = true;
    const auto update = [&](const char* body) { return group_update(body, std::strlen(body), out, sizeof(out), &n, &found); };
    g_count = 0;
    g_store[g_count++] = group(3, "hall", 2);
    expect("update: saved and answered", update("{\"id\":3,\"name\":\"porch\"}") && found && !std::strcmp(g_store[0].name, "porch") &&
                                             g_store[0].member_count == 2 && std::strstr(out, "porch"));
    expect("update: no such group", !update("{\"id\":4,\"name\":\"x\"}") && !found);
    g_save_ok = false;
    expect("update: there, but not saved", !update("{\"id\":3,\"name\":\"x\"}") && found);
    g_save_ok = true;
    g_count = 0;
}

int main() {
    test_update();
    static char big[GRP_LIST_JSON_MAX];
    char one[GRP_JSON_MAX];

    // The worst single record: 16 members, a name that is all escapes.
    GrpRecord worst = group(65535, "", GRP_MAX_MEMBERS);
    std::memset(worst.name, 0x01, sizeof(worst.name) - 1);
    const size_t n1 = grp_to_json(worst, one, sizeof(one));
    JsonDocument d1;
    expect("the largest record fits GRP_JSON_MAX", n1 > 0 && !deserializeJson(d1, one, n1) &&
                                                   d1["members"].as<JsonArray>().size() == GRP_MAX_MEMBERS);

    g_count = 0;
    g_store[g_count++] = group(1, "a", 7);       // 290 bytes: past the old 256-byte row buffer
    g_store[g_count++] = group(2, "b", 1);
    size_t n = group_list_json(big, sizeof(big));
    expect("a seven-member group is listed, valid JSON", n > 0 && n < sizeof(big) && valid(big, n, 2));

    g_count = 0;
    for (uint16_t i = 0; i < GRP_MAX_GROUPS; i++) g_store[g_count++] = group(i + 1, "kitchn", 4);
    n = group_list_json(big, 4096);               // the old REST buffer
    expect("a list that does not fit is a failure, not a length past the buffer", n == 0);
    n = group_list_json(big, sizeof(big));
    expect("32 groups fit GRP_LIST_JSON_MAX", n > 0 && valid(big, n, GRP_MAX_GROUPS));

    g_count = 0;
    for (uint16_t i = 0; i < GRP_MAX_GROUPS; i++) { g_store[g_count++] = worst; g_store[i].id = i + 1; }
    n = group_list_json(big, sizeof(big));
    expect("32 worst-case groups fit GRP_LIST_JSON_MAX", n > 0 && valid(big, n, GRP_MAX_GROUPS));

    // Group commands (review F34), two members.
    g_count = 0;
    g_store[g_count++] = group(7, "hall", 2);
    cmd("{\"id\":7,\"ep\":1,\"cluster\":6,\"cmd\":1}");
    expect("the On button turns members on", g_sent == "state=ON;state=ON;");
    cmd("{\"id\":7,\"ep\":1,\"cluster\":6,\"cmd\":0}");
    expect("the Off button turns them off", g_sent == "state=OFF;state=OFF;");
    cmd("{\"id\":7,\"ep\":1,\"cluster\":6,\"cmd\":2}");
    expect("Toggle toggles", g_sent == "state=TOGGLE;state=TOGGLE;");
    cmd("{\"id\":7,\"key\":\"brightness\",\"val\":128}");
    expect("a key/val set reaches every member", g_sent == "brightness=128;brightness=128;");
    for (const char* bad : {"{\"id\":7}", "{\"id\":7,\"val\":null}", "{\"id\":7,\"val\":{}}",
                            "{\"id\":7,\"val\":[1]}", "{\"id\":7,\"cluster\":8,\"cmd\":1}"}) {
        const std::string r = cmd(bad);
        expect(bad, g_sent.empty() && r.find("\"ok\":false") != std::string::npos);
    }

    // A native ZCL group holding exactly the members (B5): one groupcast instead of a command per member.
    pool_device(0xA4C1380000000000ull, 255, {0x0000, 0x0004, 0x0006});
    pool_device(0xA4C1380000000001ull, 255, {0x0000, 0x0004, 0x0006, 0x0008});
    g_native = 101;
    std::string res = cmd("{\"id\":7,\"ep\":1,\"cluster\":6,\"cmd\":1}");
    expect("On to a collection that is a native group: one groupcast, no command per member",
           g_gc == "101/1;" && g_sent.empty() && res == "{\"ok\":true,\"sent\":2,\"failed\":0}");
    expect("  the alarm hears of it for each member", g_alarm == "0:state=1;1:state=1;");
    expect("  the mirror was asked about exactly the members", g_asked == "a4c1380000000000/255,a4c1380000000001/255;");
    cmd("{\"id\":7,\"ep\":1,\"cluster\":6,\"cmd\":0}");
    const std::string off = g_gc;
    cmd("{\"id\":7,\"ep\":1,\"cluster\":6,\"cmd\":2}");
    expect("Off and Toggle: commands 0 and 2", off == "101/0;" && g_gc == "101/2;" && g_sent.empty());
    cmd("{\"id\":7,\"key\":\"state\",\"val\":\"OFF\"}");
    expect("state OFF by key and value: the same groupcast", g_gc == "101/0;" && g_sent.empty());
    cmd("{\"id\":7,\"key\":\"state\",\"val\":true}");
    expect("state true (a boolean): a command per member, as before", g_gc.empty() && g_sent == "state=true;state=true;");
    cmd("{\"id\":7,\"key\":\"brightness\",\"val\":128}");
    expect("brightness: a command per member", g_gc.empty() && g_sent == "brightness=128;brightness=128;");
    cmd("{\"id\":7,\"cluster\":3,\"cmd\":0}");
    expect("Identify: a command per member", g_gc.empty() && g_sent == "identify=identify;identify=identify;");
    g_sleepy = 0xA4C1380000000001ull;
    cmd("{\"id\":7,\"cluster\":6,\"cmd\":1}");
    expect("a member that sleeps (it would miss a groupcast): a command per member",
           g_gc.empty() && g_sent == "state=ON;state=ON;" && g_alarm.empty());
    g_sleepy = 0;
    g_gc_ok = false;
    res = cmd("{\"id\":7,\"cluster\":6,\"cmd\":1}");
    expect("the groupcast not sent (budget, radio): a command per member after all",
           g_gc == "101/1;" && g_sent == "state=ON;state=ON;" && res == "{\"ok\":true,\"sent\":2,\"failed\":0}");
    g_gc_ok = true;
    // Review P4 #1: only members that switch through genOnOff and can hold a group (both servers on the member's
    // endpoint) take the groupcast; otherwise every member gets its own command, as before B5.
    g_devs[1].clusters[0][2] = 0xEF00;   // the second member: a Tuya data-point switch (Basic, Groups, 0xEF00)
    cmd("{\"id\":7,\"cluster\":6,\"cmd\":0}");
    expect("a member without genOnOff (a Tuya data-point switch): a command per member",
           g_gc.empty() && g_sent == "state=OFF;state=OFF;");
    g_devs[1].clusters[0][2] = 0x0006;
    g_devs[1].clusters[0][1] = 0x0005;   // Scenes instead of Groups
    cmd("{\"id\":7,\"cluster\":6,\"cmd\":0}");
    expect("a member without a Groups server: a command per member", g_gc.empty() && g_sent == "state=OFF;state=OFF;");
    g_devs[1].clusters[0][1] = 0x0004;
    g_devs[1].endpoints[0] = 1;          // Groups and genOnOff on endpoint 1; the collection names 255
    cmd("{\"id\":7,\"cluster\":6,\"cmd\":0}");
    expect("Groups and genOnOff on another endpoint than the member's: a command per member",
           g_gc.empty() && g_sent == "state=OFF;state=OFF;");
    g_devs[1].endpoints[0] = 255;
    g_devs[1].ieee_addr = 0xA4C13800000000FFull;   // the pool does not know the second member
    cmd("{\"id\":7,\"cluster\":6,\"cmd\":0}");
    expect("a member the pool does not know: a command per member", g_gc.empty() && g_sent == "state=OFF;state=OFF;");
    g_devs[1].ieee_addr = 0xA4C1380000000001ull;
    cmd("{\"id\":7,\"cluster\":6,\"cmd\":0}");
    expect("  both able again: one groupcast", g_gc == "101/0;" && g_sent.empty());
    g_native = 0;
    cmd("{\"id\":7,\"cluster\":6,\"cmd\":1}");
    expect("no native group holds exactly the members: a command per member",
           !g_asked.empty() && g_gc.empty() && g_sent == "state=ON;state=ON;");
    g_native = 101;
    g_store[g_count++] = group(8, "lamp", 1);
    cmd("{\"id\":8,\"cluster\":6,\"cmd\":1}");
    expect("a collection of one: its command, no broadcast", g_asked.empty() && g_gc.empty() && g_sent == "state=ON;");

    // Per-command transition (spec 2026-12-02 §5): the same one goes to every member, as tenths; a bad one is
    // refused before anything is sent. A groupcast cannot fade, so a command with a transition -- or to a
    // member whose own option fades -- goes member by member even to a collection that is a native group.
    g_native = 0;
    cmd("{\"id\":7,\"cluster\":6,\"cmd\":1,\"transition\":2.5}");
    expect("On with a transition: every member gets it, in tenths", g_sent == "state=ON@25;state=ON@25;");
    cmd("{\"id\":7,\"key\":\"brightness\",\"val\":128,\"transition\":0}");
    expect("a key/val set carries it too; 0 is an instant change, not 'none'", g_sent == "brightness=128@0;brightness=128@0;");
    cmd("{\"id\":7,\"key\":\"brightness\",\"val\":128,\"transition\":null}");
    expect("null: the device option decides", g_sent == "brightness=128;brightness=128;");
    for (const char* bad : {"\"transition\":6553.5", "\"transition\":-1", "\"transition\":\"2\"", "\"transition\":true"}) {
        const std::string body = std::string("{\"id\":7,\"cluster\":6,\"cmd\":1,") + bad + "}";
        const std::string r = cmd(body.c_str());
        expect(body.c_str(), g_sent.empty() && g_gc.empty() && r.find("\"ok\":false") != std::string::npos);
    }
    g_native = 101;
    res = cmd("{\"id\":7,\"cluster\":6,\"cmd\":1,\"transition\":1}");
    expect("a native group with a transition: a command per member, no groupcast",
           g_gc.empty() && g_sent == "state=ON@10;state=ON@10;" && res == "{\"ok\":true,\"sent\":2,\"failed\":0}");
    cmd("{\"id\":7,\"cluster\":6,\"cmd\":1}");
    expect("  without one it is the groupcast again", g_gc == "101/1;" && g_sent.empty());
    g_fading = 0xA4C1380000000001ull;
    cmd("{\"id\":7,\"cluster\":6,\"cmd\":0}");
    expect("a member whose option fades: a command per member (each applies its own option)",
           g_gc.empty() && g_sent == "state=OFF;state=OFF;");
    g_fading = 0;

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\ngroup JSON and commands OK\n", g_fail);
    return g_fail;
}
