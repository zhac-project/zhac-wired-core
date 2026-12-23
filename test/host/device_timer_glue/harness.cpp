// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host check of the device timers' glue (spec 2026-12-03 device timers, SDD ruling R4). It includes
// main/device_timer.cpp itself (run.sh copies it beside this file), runs it on the real dtimer::Core and fakes
// what is around it: device_cmd (which calls the pre-hook first, as device_cmd.cpp does), the pool, the shadow,
// the event bus, NVS and the clocks. The test drives the task's steps itself (restore_when_ready, pass), one
// fake second per pass. Every fake aborts when it is called under the timer mutex, and the mutex aborts when it
// is taken twice, so a send or a shadow write under the lock (ruling R3) fails the run.
#include "device_timer.cpp"

#include <algorithm>
#include <cinttypes>
#include <cstdarg>
#include <map>
#include <string>
#include <utility>
#include <vector>

int         g_lock_depth = 0;
uint64_t    g_now_us = 1000000;
bool        g_log = false;
std::map<std::string, std::string> g_nvs;
bool        g_nvs_fail = false;
int         g_nvs_tries = 0, g_warns = 0;
const char* g_task_name = nullptr;
unsigned    g_task_stack = 0, g_task_prio = 0;
bool        g_task_fail = false;
std::function<void()> g_on_delay, g_on_notify;
void host_log(const char* level, const char* tag, const char* fmt, ...) {
    g_warns += level[0] == 'W';
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    std::fprintf(stderr, "    %s %s: ", level, tag);
    std::vfprintf(stderr, fmt, ap);
    std::fprintf(stderr, "\n");
    va_end(ap);
}

namespace h {

constexpr uint64_t PLUG = 0x11, TWO = 0x12, BAT = 0x13, BAT_BACKUP = 0x14, LOCAL = 0x15, LONG = 0x16, GONE = 0x17,
                   MAINS_UNKNOWN = 0x18;
std::vector<std::string> trace;   // sends, shadow writes and removals, in order
std::map<uint64_t, ZapDevice> pool;
std::map<std::pair<uint64_t, std::string>, ShadowAttr> shadow;
device_cmd_pre_fn pre = nullptr;
EventHandler on_attr, on_leave, on_join;
EventFilter  attr_filter;
uint32_t wall_base = 1764770000;     // wall = wall_base + monotonic seconds, from clock_at on
uint32_t clock_at = 0, net_at = 0;   // monotonic second from which the clock is set / the stack is up
DevCmdResult radio = DEVCMD_OK;      // what a send to a known device answers (NO_CONVERTER: the radio refused it)
std::function<void()> race;          // runs once, between the next write's hook and its send (another task's turn)
int fails = 0, checks = 0;

uint32_t mono() { return static_cast<uint32_t>(g_now_us / 1000000); }
uint32_t wall() { return wall_base + mono(); }
std::string name(uint64_t ieee) { auto it = pool.find(ieee); return it == pool.end() ? "?" : it->second.model_id; }
void dump() { for (const auto& s : trace) std::printf("      %s\n", s.c_str()); }
int cnt(const std::string& s) {
    int n = 0;
    for (const auto& t : trace) n += t == s;
    return n;
}
int idx(const std::string& s) {
    for (size_t i = 0; i < trace.size(); i++) if (trace[i] == s) return static_cast<int>(i);
    return -1;
}
int starts(const std::string& p) {   // entries that start with p
    int n = 0;
    for (const auto& t : trace) n += t.rfind(p, 0) == 0;
    return n;
}
std::string iso(uint32_t w) {
    char b[21];
    dtimer::fmt_iso_utc(w, b);
    return b;
}
#define CHECK(c, what) do { h::checks++; if (!(c)) { std::printf("FAIL: %s: %s (line %d)\n", cur, what, __LINE__); h::fails++; h::dump(); } } while (0)

void add(uint64_t ieee, const char* model, uint8_t power = 1, NcpProtocol proto = PROTO_ZIGBEE) {
    ZapDevice d{};
    d.ieee_addr = ieee;
    d.protocol = proto;
    d.power_source = power;
    std::snprintf(d.model_id, sizeof(d.model_id), "%s", model);
    pool[ieee] = d;
}
void set_state(uint64_t ieee, const char* key, bool on) {
    ShadowAttr a{};
    std::snprintf(a.key, sizeof(a.key), "%s", key);
    a.val_type = VAL_BOOL;
    a.int_val = on;
    shadow[{ieee, key}] = a;
}
std::string text(const DevCmdValue& v) {
    char b[64];
    switch (v.kind) {
        case DEVCMD_BOOL: return v.b ? "true" : "false";
        case DEVCMD_INT: std::snprintf(b, sizeof(b), "%" PRId64, v.i); return b;
        case DEVCMD_FLOAT: std::snprintf(b, sizeof(b), "%g", v.f); return b;
        default: return v.s;
    }
}
// A client's write (WS, REST, MQTT, a rule): device_cmd, which runs the pre-hook first.
DevCmdResult write(uint64_t ieee, const char* key, DevCmdValue v, uint8_t ep = 0) { return device_cmd_set_attr(ieee, ep, key, &v); }
// The task's loop: one second, one pass.
void step(int seconds = 1) {
    for (int i = 0; i < seconds; i++) {
        g_now_us += 1000000;
        pass();
    }
}
void report(uint64_t ieee, const char* key, bool on) {   // the device says so (ZCL_ATTR, on the event pump)
    Event e{};
    e.type = EventType::ZCL_ATTR;
    auto* z = reinterpret_cast<ZclAttrEvent*>(e.data);
    z->ieee = ieee;
    std::snprintf(z->key, sizeof(z->key), "%s", key);
    z->val_type = VAL_BOOL;
    z->int_val = on;
    set_state(ieee, key, on);
    if (!attr_filter || attr_filter(e)) on_attr(e);
}
void leave(uint64_t ieee) {   // a soft remove: tombstoned in the pool, DEVICE_LEAVE published
    pool[ieee].flags |= ZAP_DEV_REMOVED;
    Event e{};
    e.type = EventType::DEVICE_LEAVE;
    std::memcpy(e.data, &ieee, sizeof(ieee));
    on_leave(e);
}
void rejoin(uint64_t ieee) {   // back on its announce: the flag cleared, DEVICE_JOIN published
    pool[ieee].flags = static_cast<uint8_t>(pool[ieee].flags & ~ZAP_DEV_REMOVED);
    Event e{};
    e.type = EventType::DEVICE_JOIN;
    std::memcpy(e.data, &ieee, sizeof(ieee));
    if (on_join) on_join(e);
}
size_t records() {   // timers in the stored blob
    const auto it = g_nvs.find("slots");
    return it == g_nvs.end() || it->second.size() < 2 ? 0 : static_cast<uint8_t>(it->second[1]);
}
// A clean hub with these devices, the clock set, the stack up, nothing pending.
void fresh() {
    s_core = dtimer::Core{};
    trace.clear();
    shadow.clear();
    pool.clear();
    g_nvs.clear();
    g_nvs_fail = false;
    g_on_notify = [] { pass(); };   // the task wakes at once (R02)
    g_now_us = 1000000;
    clock_at = net_at = 0;
    radio = DEVCMD_OK;
    add(PLUG, "plug");
    add(TWO, "2gang");
    add(BAT, "plug", 0x03);
    add(BAT_BACKUP, "plug", 0x83);
    add(LOCAL, "plug", 1, PROTO_LOCAL);
    add(LONG, "long");
    add(MAINS_UNKNOWN, "plug", 0);
}
// A power cut `away` seconds long: a new boot, the monotonic clock from 1 s, the shadow's timer keys gone (they are
// not persisted), the stored timers loaded again. The stack comes up at `net`, the clock is set at `clock`.
void reboot(uint32_t away, uint32_t net, uint32_t clock) {
    const uint32_t w = wall();
    g_now_us = 1000000;
    wall_base = w + away - 1;
    net_at = net;
    clock_at = clock;
    for (auto it = shadow.begin(); it != shadow.end();) it = it->first.second.rfind("state", 0) ? shadow.erase(it) : std::next(it);
    s_core = dtimer::Core{};
    device_timer_init();
}

}  // namespace h

// ---- fakes ----

bool esp_zigbee_backend_network_up() { return h::mono() >= h::net_at; }
uint32_t esp_zigbee_backend_wall_clock_s() { return h::mono() >= h::clock_at ? h::wall() : 0; }
void zigbee_pool_lock() { OUTSIDE_LOCK("zigbee_pool_lock"); }
void zigbee_pool_unlock() {}
ZapDevice* pool_find_by_ieee(uint64_t ieee) {
    auto it = h::pool.find(ieee);
    return it == h::pool.end() ? nullptr : &it->second;
}
// The definitions' gangs, by model: a plug, a 2-gang switch, and one whose second gang is too long for its keys.
static bool g_gangs_no_memory = false;   // the adapter's datapoint synthesis found no memory (C8 review R5)
size_t zhac_adapter_onoff_gangs(uint64_t, const char* model, const char*, char (*out)[ATTR_KEY_MAX], size_t max) {
    OUTSIDE_LOCK("zhac_adapter_onoff_gangs");
    if (g_gangs_no_memory) return ZHAC_ADAPTER_NO_MEMORY;
    std::vector<const char*> g;
    if (!std::strcmp(model, "plug")) g = {"state"};
    else if (!std::strcmp(model, "2gang")) g = {"state_l1", "state_l2"};
    else if (!std::strcmp(model, "long")) g = {"state_short_override", "state_abcdefghijklmnopqrstu"};   // 27 chars
    size_t n = 0;
    for (; n < g.size() && n < max; n++) std::snprintf(out[n], ATTR_KEY_MAX, "%s", g[n]);
    return n;
}
void device_cmd_set_pre_hook(device_cmd_pre_fn fn) { h::pre = fn; }
// The alarm hears of every command through this hook: "<device>:<key>=<value>".
static std::vector<std::string> g_seen;
void alarm_command_seen(uint64_t ieee, const char* key, const DevCmdValue& v) {
    OUTSIDE_LOCK("alarm_command_seen");
    g_seen.push_back(h::name(ieee) + ":" + key + "=" + h::text(v));
}
const char* device_cmd_result_str(DevCmdResult r) { return r == DEVCMD_OK ? "ok" : "failed"; }
DevCmdResult device_cmd_set_attr(uint64_t ieee, uint8_t ep, const char* key, const DevCmdValue* v) {
    OUTSIDE_LOCK("device_cmd_set_attr");
    if (h::pre) {   // as device_cmd_set_attr_ex: the hook first, with no lock held
        DevCmdResult r = DEVCMD_OK;
        if (h::pre(ieee, ep, key, v, &r)) return r;
    }
    if (auto r = std::exchange(h::race, nullptr)) r();
    if (!h::pool.count(ieee)) return DEVCMD_NOT_FOUND;
    h::trace.push_back("send " + h::name(ieee) + ":" + key + "=" + h::text(*v));
    if (h::radio != DEVCMD_OK) return h::radio;
    if (v->kind == DEVCMD_BOOL) h::set_state(ieee, key, v->b);   // the optimistic shadow (SHADOW_OPTIMISTIC)
    return DEVCMD_OK;
}
bool device_shadow_get_attr(uint64_t ieee, const char* key, ShadowAttr* out) {
    OUTSIDE_LOCK("device_shadow_get_attr");
    auto it = h::shadow.find({ieee, key});
    if (it == h::shadow.end()) return false;
    *out = it->second;
    return true;
}
// The real one stores the text and publishes SHADOW_OPTIMISTIC with it, which the MQTT state publisher and the
// Home Assistant topics (mqtt_glue.cpp on_attr) and the web page (ws_bridge.cpp on_zcl_attr) send on.
void device_shadow_update_optimistic_str(uint64_t ieee, const char* key, const char* s) {
    OUTSIDE_LOCK("device_shadow_update_optimistic_str");
    if (!h::pool.count(ieee)) return;   // an unknown device: a no-op, as in the real one
    h::trace.push_back("pub " + h::name(ieee) + ":" + key + "=" + s);
    ShadowAttr a{};
    std::snprintf(a.key, sizeof(a.key), "%s", key);
    a.val_type = VAL_STR;
    std::snprintf(a.str_val, sizeof(a.str_val), "%s", s);
    h::shadow[{ieee, key}] = a;
}
bool device_shadow_remove_attr(uint64_t ieee, const char* key) {
    OUTSIDE_LOCK("device_shadow_remove_attr");
    h::trace.push_back("rm " + h::name(ieee) + ":" + key);
    return h::shadow.erase({ieee, key}) > 0;
}
static bool g_sub_fail_attr = false;          // event_bus_subscribe refuses ZCL_ATTR (its table full)
static const char* g_start_failure = nullptr;  // the first sys_note_start_failure (review 2026-12-16 R13)
void sys_note_start_failure(const char* what) { if (!g_start_failure) g_start_failure = what; }
EventSubHandle event_bus_subscribe(EventType t, EventHandler cb, EventFilter f, uint8_t) {
    if (t == EventType::ZCL_ATTR && g_sub_fail_attr) return EVENT_SUB_INVALID;
    if (t == EventType::ZCL_ATTR) { h::on_attr = cb; h::attr_filter = f; }
    else if (t == EventType::DEVICE_LEAVE) h::on_leave = cb;
    else if (t == EventType::DEVICE_JOIN) h::on_join = cb;
    else return EVENT_SUB_INVALID;
    return 1;
}

// ---- checks ----

using h::PLUG; using h::TWO; using h::step; using h::write;
static const char* cur = "";

static void glue_on_for_sends_on_and_publishes_off_at() {
    cur = __func__;
    h::fresh();
    const uint32_t w0 = h::wall();
    CHECK(write(PLUG, "on_for", device_cmd_int(30)) == DEVCMD_OK, "on_for 30 is taken");
    CHECK((h::trace == std::vector<std::string>{"pub plug:off_at=" + h::iso(w0 + 1800), "send plug:state=true"}),
          "saved and shown first (R02), then the ON goes out at once, through device_cmd");
    step();
    CHECK(h::cnt("pub plug:off_at=" + h::iso(w0 + 1800)) == 1, "off_at = now + 30 min, as clock time");
    CHECK(h::starts("pub plug:on_at") == 0, "no on_at: nothing to turn on");
    CHECK(h::records() == 1, "the timer is in NVS");
    step(1798);
    CHECK(h::cnt("send plug:state=false") == 0, "not off before the 30 minutes");
    step();
    CHECK(h::cnt("send plug:state=false") == 1, "off when the 30 minutes are up");
    CHECK(h::idx("pub plug:off_at=") > h::idx("send plug:state=false"), "off_at goes idle after the fire");
    // The same on a gang of a 2-gang switch, with the key's suffix.
    h::trace.clear();
    CHECK(write(TWO, "on_for_l2", device_cmd_str("15")) == DEVCMD_OK, "on_for_l2 \"15\" is taken");
    step();
    CHECK(h::trace.size() == 2 && h::trace[0] == "pub 2gang:off_at_l2=" + h::iso(h::wall() - 1 + 900) &&
          h::trace[1] == "send 2gang:state_l2=true", "off_at_l2, then state_l2 ON");
}

static void glue_bad_minutes_bad_value() {
    cur = __func__;
    h::fresh();
    const DevCmdValue bad[] = {device_cmd_int(1441), device_cmd_int(-1), device_cmd_float(2.5), device_cmd_str("abc"),
                               device_cmd_bool(true)};
    for (const char* key : {"on_for", "on_in", "off_in"})
        for (const DevCmdValue& v : bad) CHECK(write(PLUG, key, v) == DEVCMD_BAD_VALUE, "out of range: bad value");
    step();
    CHECK(h::trace.empty(), "nothing sent or published");
    CHECK(!g_nvs.count("slots"), "nothing stored");
    // The other two errors.
    CHECK(write(PLUG, "on_in", device_cmd_int(10)) == DEVCMD_OK, "on_in 10");
    CHECK(write(PLUG, "off_in", device_cmd_int(5)) == DEVCMD_TIMER_ORDER, "an off before the on: order");
    int ok = 0;
    DevCmdResult last = DEVCMD_OK;
    for (uint64_t i = 0; i < 16 && last == DEVCMD_OK; i++) {
        h::add(0x100 + i, "2gang");
        for (const char* k : {"on_in_l1", "on_in_l2"}) {
            last = write(0x100 + i, k, device_cmd_int(10));
            if (last != DEVCMD_OK) break;
            ok++;
        }
    }
    CHECK(ok == 31 && last == DEVCMD_TIMER_FULL, "the 33rd timer: too many timers");
    step();
    CHECK(h::records() == 32, "all 32 fit the NVS image");
}

static void glue_battery_no_converter() {
    cur = __func__;
    h::fresh();
    char g[kDeviceTimerMaxGangs][ATTR_KEY_MAX];
    for (uint64_t d : {h::BAT, h::BAT_BACKUP, h::LOCAL, h::GONE}) {
        CHECK(write(d, "on_for", device_cmd_int(5)) == DEVCMD_NO_CONVERTER, "battery, local or unknown: no timers");
        CHECK(device_timer_gangs(d, g, kDeviceTimerMaxGangs) == 0, "and no gangs");
    }
    CHECK(h::trace.empty(), "nothing sent");
    CHECK(device_timer_gangs(h::MAINS_UNKNOWN, g, kDeviceTimerMaxGangs) == 1, "power source unknown counts as mains");
    CHECK(write(h::MAINS_UNKNOWN, "on_in", device_cmd_int(5)) == DEVCMD_OK, "and takes timers");
}

static void glue_unknown_gang_no_converter() {
    cur = __func__;
    h::fresh();
    CHECK(write(TWO, "on_for_l3", device_cmd_int(5)) == DEVCMD_NO_CONVERTER, "no gang l3");
    CHECK(write(TWO, "on_for", device_cmd_int(5)) == DEVCMD_NO_CONVERTER, "a 2-gang has no bare state gang");
    CHECK(write(PLUG, "off_in_l1", device_cmd_int(5)) == DEVCMD_NO_CONVERTER, "a plug has no gang l1");
    // M1.4: a gang whose off_at_<label> would not fit ATTR_KEY_MAX is no gang.
    CHECK(write(h::LONG, "on_for_abcdefghijklmnopqrstu", device_cmd_int(5)) == DEVCMD_NO_CONVERTER, "too long a gang");
    char g[kDeviceTimerMaxGangs][ATTR_KEY_MAX];
    CHECK(device_timer_gangs(h::LONG, g, kDeviceTimerMaxGangs) == 1 && !std::strcmp(g[0], "state_short_override"),
          "only the gang whose keys fit");
    CHECK(h::trace.empty(), "nothing sent");
    CHECK(device_timer_gangs(TWO, g, kDeviceTimerMaxGangs) == 2, "the 2-gang's two gangs");
    // C8 review R5: the adapter out of memory for the gang list is no gangs, and says so to a caller that asks.
    bool whole = false;
    CHECK(device_timer_gangs(TWO, g, kDeviceTimerMaxGangs, &whole) == 2 && whole, "a whole gang list says so");
    g_gangs_no_memory = true;
    CHECK(device_timer_gangs(TWO, g, kDeviceTimerMaxGangs, &whole) == 0 && !whole,
          "no memory for the gang list: none, and not whole");
    g_gangs_no_memory = false;
    CHECK(write(h::LONG, "off_in_short_override", device_cmd_int(5)) == DEVCMD_OK, "a long label that fits");
    // M5.2: cancelling a pending timer needs no gangs; a changed definition (or a failed allocation) must not keep
    // an on waiting.
    h::fresh();
    write(PLUG, "on_in", device_cmd_int(5));
    std::snprintf(h::pool[PLUG].model_id, sizeof(h::pool[PLUG].model_id), "%s", "nogangs");
    CHECK(write(PLUG, "on_in", device_cmd_int(0)) == DEVCMD_OK, "a cancel needs no gangs");
    step(300);
    CHECK(h::starts("send") == 0, "and the on never comes");
    CHECK(write(PLUG, "off_in", device_cmd_int(0)) == DEVCMD_NO_CONVERTER, "nothing pending: no converter, as before");
}

static void glue_other_client_off_cancels() {
    cur = __func__;
    const DevCmdValue offs[] = {device_cmd_bool(false), device_cmd_int(0), device_cmd_str("OFF"), device_cmd_str("off")};
    for (const DevCmdValue& off : offs) {
        h::fresh();
        write(PLUG, "on_for", device_cmd_int(30));
        step(10);   // past on_for's 10 s grace (I2)
        h::trace.clear();
        CHECK(write(PLUG, "state", off) == DEVCMD_OK, "the client's OFF goes out");
        CHECK(h::trace.size() == 1 && h::trace[0].rfind("send plug:state=", 0) == 0, "as sent by the client");
        step();
        CHECK(h::cnt("pub plug:off_at=") == 1 && h::cnt("rm plug:off_at") == 1, "the pending off is cancelled");
        step(1800);
        CHECK(h::starts("send") == 1, "and never sent: the client's OFF is all");
        CHECK(h::records() == 0, "nor kept in NVS");
    }
    // A toggle is no OFF: the timer still turns it off.
    h::fresh();
    write(PLUG, "on_for", device_cmd_int(30));
    write(PLUG, "state", device_cmd_str("TOGGLE"));
    step(1800);
    CHECK(h::cnt("send plug:state=false") == 1, "a toggle cancels nothing");
    // The device's own ON -> OFF report (its button, past the 10 s grace) cancels too.
    h::fresh();
    write(PLUG, "on_for", device_cmd_int(30));
    step(11);
    h::report(PLUG, "state", false);
    step();
    CHECK(h::cnt("pub plug:off_at=") == 1, "a reported ON -> OFF cancels");
    step(1800);
    CHECK(h::cnt("send plug:state=false") == 0, "and nothing is sent");
}

// I2: another task's OFF passes the hook after on_for's set() and reaches the radio before on_for's ON, so the
// device ends on. Inside the grace that OFF cancels nothing: the off stays and turns it off.
static void glue_off_racing_on_for_keeps_off() {
    cur = __func__;
    h::fresh();
    const uint32_t w0 = h::wall();
    h::race = [] { t_own = false; write(PLUG, "state", device_cmd_bool(false)); t_own = true; };
    CHECK(write(PLUG, "on_for", device_cmd_int(30)) == DEVCMD_OK, "on_for 30");
    CHECK((h::trace == std::vector<std::string>{"pub plug:off_at=" + h::iso(w0 + 1800), "send plug:state=false", "send plug:state=true"}),
          "the other OFF lands first: the device is on");
    step();
    CHECK(h::cnt("pub plug:off_at=" + h::iso(w0 + 1800)) == 1 && h::cnt("rm plug:off_at") == 0, "off_at stays");
    step(1799);
    CHECK(h::cnt("send plug:state=false") == 2, "and the off turns it off at 30 min");
}

static void glue_explicit_ep_write_ignored() {
    cur = __func__;
    h::fresh();
    write(PLUG, "on_for", device_cmd_int(30));
    step(10);   // past on_for's 10 s grace (I2), where an auto-endpoint OFF would cancel
    CHECK(write(PLUG, "state", device_cmd_bool(false), 1) == DEVCMD_OK, "a group's fan-out names the endpoint");
    step();
    CHECK(h::cnt("pub plug:off_at=") == 0, "it cancels nothing");
    step(1789);
    CHECK(h::cnt("send plug:state=false") == 2, "the timer's OFF still comes, on time");
}

// The alarm drops a stop it still waits for when somebody switches the device on: it must hear of every command, a
// group's and a timer's own too.
static void glue_alarm_hears_every_command() {
    cur = __func__;
    h::fresh();
    g_seen.clear();
    write(PLUG, "state", device_cmd_str("ON"));
    write(PLUG, "state", device_cmd_bool(false), 1);
    write(PLUG, "on_for", device_cmd_int(1));
    step(61);
    auto seen = [](const char* what) { return std::count(g_seen.begin(), g_seen.end(), std::string(what)); };
    CHECK(seen("plug:state=ON") == 1, "a text write");
    CHECK(seen("plug:state=true") == 1, "an on_for's ON");
    CHECK(seen("plug:state=false") == 2, "a group's OFF (its own endpoint) and the timer's fire");
}

static void glue_own_fire_does_not_cancel() {
    cur = __func__;
    h::fresh();
    write(PLUG, "on_in", device_cmd_int(1));
    write(PLUG, "off_in", device_cmd_int(2));
    step(60);
    CHECK(h::cnt("send plug:state=true") == 1, "the on fires at 1 min");
    step(15);
    CHECK(h::cnt("send plug:state=true") == 2, "no report: resent at +15 s, its own ON ended nothing");
    step(45);
    CHECK(h::cnt("send plug:state=false") == 1, "the off fires at 2 min");
    step(15);
    CHECK(h::cnt("send plug:state=false") == 2, "resent at +15 s, its own OFF ended nothing");
    CHECK(h::cnt("send plug:state=true") == 2, "and the ON is not resent after the OFF");
    // on_for's ON (R13) comes from the client's task: it reaches the radio once, through the re-entered hook,
    // with the mutex free (the fakes abort otherwise), and its off still comes.
    h::fresh();
    CHECK(write(PLUG, "on_for", device_cmd_int(1)) == DEVCMD_OK, "on_for 1");
    CHECK(h::cnt("send plug:state=true") == 1 && h::starts("send") == 1, "one ON");
    step(60);
    CHECK(h::cnt("send plug:state=false") == 1, "its off at 1 min");
    // A fire the radio refused (device_cmd says NO_CONVERTER then too) keeps its resends; a device gone from the
    // pool (NOT_FOUND) ends them.
    h::fresh();
    write(PLUG, "on_in", device_cmd_int(1));
    h::radio = DEVCMD_NO_CONVERTER;
    step(60);
    h::radio = DEVCMD_OK;
    step(15);
    CHECK(h::cnt("send plug:state=true") == 2, "refused by the radio: resent at +15 s");
    h::fresh();
    write(PLUG, "on_in", device_cmd_int(1));
    const ZapDevice plug = h::pool[PLUG];
    h::pool.erase(PLUG);
    step(60);
    h::pool[PLUG] = plug;
    step(300);
    CHECK(h::starts("send") == 0, "not found: no resends");
}

static void glue_idle_publishes_empty_then_removes() {
    cur = __func__;
    h::fresh();
    const uint32_t w0 = h::wall();
    write(PLUG, "on_in", device_cmd_int(5));
    step();
    CHECK(h::trace == std::vector<std::string>{"pub plug:on_at=" + h::iso(w0 + 300)}, "on_at, and no off_at");
    h::trace.clear();
    write(PLUG, "on_in", device_cmd_int(0));
    step();
    CHECK((h::trace == std::vector<std::string>{"pub plug:on_at=", "rm plug:on_at"}), "\"\" first, then removed");
    CHECK(!h::shadow.count({PLUG, "on_at"}), "the key is gone");
    h::trace.clear();
    step(5);
    CHECK(h::trace.empty(), "idle: nothing published again");
    // Set while the clock is unknown: "unknown", then the clock time once it is set.
    h::fresh();
    h::clock_at = 100;
    write(PLUG, "off_in", device_cmd_int(5));
    step();
    CHECK(h::cnt("pub plug:off_at=unknown") == 1, "unknown while the clock is not set");
    step(98);
    CHECK(h::cnt("pub plug:off_at=" + h::iso(h::wall() + 300 - 99)) == 1, "the clock time once it is set");
}

static void glue_nvs_roundtrip_restart() {
    cur = __func__;
    h::fresh();
    const uint32_t w0 = h::wall();
    write(PLUG, "on_for", device_cmd_int(30));
    write(TWO, "on_in_l2", device_cmd_int(10));
    g_nvs_fail = true;
    const int tries = g_nvs_tries, warns = g_warns;
    step(121);
    CHECK(h::records() == 1, "a failed write: flash keeps only on_for's timer, saved before its ON (R02)");
    CHECK(g_nvs_tries - tries == 3 && g_warns - warns == 1, "M5.4: tried again every minute, not every second, logged once");
    g_nvs_fail = false;
    step(60);
    CHECK(h::records() == 2, "and stored once it works");
    // A power cut of 5 minutes; the stack comes up 10 s into the boot, the clock is set.
    h::reboot(300, 11, 0);
    h::trace.clear();
    restore_when_ready();
    CHECK(h::mono() == 11, "restore waits for the stack");
    step();
    CHECK(h::cnt("pub plug:off_at=" + h::iso(w0 + 1800)) == 1, "off_at again, the same time");
    CHECK(h::cnt("pub 2gang:on_at_l2=" + h::iso(w0 + 600)) == 1, "on_at_l2 again, the same time");
    while (h::wall() < w0 + 600 - 1) step();
    CHECK(h::starts("send") == 0, "nothing sent early");
    step();
    CHECK(h::cnt("send 2gang:state_l2=true") == 1, "the on fires at its time");
    while (h::wall() < w0 + 1800) step();
    CHECK(h::cnt("send plug:state=false") == 1, "the off at its time");
    // Again, but the clock is never set: after 2 minutes the offs go at once and the ons are dropped.
    write(PLUG, "on_for", device_cmd_int(30));
    write(TWO, "on_in_l1", device_cmd_int(10));
    step();
    h::reboot(60, 0, 0xFFFFFFFF);
    h::trace.clear();
    restore_when_ready();
    CHECK(h::mono() == 121, "restore waits 2 minutes for the clock");
    step();
    CHECK(h::cnt("send plug:state=false") == 1, "the off goes at once");
    // N1: the new boot's shadow has no on_at / off_at, but MQTT, Home Assistant and the cloud kept the old value.
    CHECK(h::cnt("pub plug:off_at=") == 1 && h::cnt("pub 2gang:on_at_l1=") == 1, "N1: \"\" for both ends all the same");
    step(900);
    CHECK(h::starts("send 2gang") == 0, "the on is dropped");
}

// I1: a timer set while the boot restore still waits (no SNTP: 2 minutes) is saved and shown at once. A second
// restart in that window would otherwise leave the device on with no timer.
static void glue_set_while_restore_waits() {
    cur = __func__;
    h::fresh();
    h::reboot(0, 0, 0xFFFFFFFF);   // the clock never comes
    h::trace.clear();
    int delays = 0, shown = 0;
    size_t stored = 0;
    g_on_delay = [&] {
        if (++delays == 5) write(PLUG, "on_for", device_cmd_int(30));
        if (delays == 7) { stored = h::records(); shown = h::cnt("pub plug:off_at=unknown"); }
    };
    restore_when_ready();
    g_on_delay = nullptr;
    CHECK(h::cnt("send plug:state=true") == 1, "on_for's ON goes out while the restore waits");
    CHECK(stored == 1, "the timer is in NVS before the restore");
    CHECK(shown == 1, "off_at is shown before the restore");
    h::reboot(0, 0, 0xFFFFFFFF);   // the second restart
    restore_when_ready();
    step();
    CHECK(h::cnt("send plug:state=false") == 1, "after a second restart the off goes");
}

// R19: a leave -- also a leave with rejoin -- drops the device's Ons only; its Offs stay and fire.
// A hard remove (the removed hook) drops everything.
static void glue_device_leave_keeps_off() {
    cur = __func__;
    h::fresh();
    write(TWO, "on_for_l1", device_cmd_int(30));   // l1 on now, off later
    write(TWO, "on_in_l2", device_cmd_int(5));     // l2 on in 5 min
    step();
    const uint32_t w = h::wall();
    write(TWO, "on_for_l1", device_cmd_int(20));   // a change the task has not published yet
    h::leave(TWO);
    h::trace.clear();
    step();
    CHECK(h::trace.empty(), "M1.3: nothing is written into a removed device's shadow");
    CHECK(h::records() == 1, "NVS keeps the off, the on goes");
    h::rejoin(TWO);
    CHECK(h::trace.empty(), "N5.1: the rejoin writes nothing itself, the task is the one writer");
    step();
    CHECK(h::cnt("pub 2gang:off_at_l1=" + h::iso(w + 1200)) == 1, "back: off_at_l1 shown again");
    CHECK(h::idx("pub 2gang:on_at_l2=") >= 0 && h::idx("rm 2gang:on_at_l2") > h::idx("pub 2gang:on_at_l2="),
          "back: on_at_l2 \"\" first, then removed");
    h::trace.clear();
    step(300);
    CHECK(h::starts("send 2gang:state_l2") == 0, "the dropped on never comes");
    step(900);
    CHECK(h::cnt("send 2gang:state_l1=false") == 1, "the off still comes");
    // A device that left for good: the off still goes out, nothing is written into its shadow.
    h::fresh();
    write(PLUG, "on_for", device_cmd_int(30));
    step();
    h::leave(PLUG);
    h::trace.clear();
    const int warns = g_warns;
    step(2100);
    CHECK(h::cnt("send plug:state=false") == 4 && h::starts("pub") == 0,
          "left for good: the off and its 3 resends (N5.2), no shadow write");
    CHECK(h::records() == 0 && g_warns - warns == 1, "then nothing is kept, and the give-up is logged (M5.6)");
    // A hard remove: the removed hook.
    h::fresh();
    write(TWO, "on_in_l1", device_cmd_int(5));
    write(TWO, "off_in_l2", device_cmd_int(5));
    step();
    device_timer_forget(TWO);
    h::trace.clear();
    step(400);
    CHECK(h::starts("send") == 0 && h::records() == 0, "hard remove: the on and the off both go");
}

// N2: without the task nothing would ever fire, so the timers' hook goes: an on_for must not switch a device on for
// good. The alarm still hears of every command.
static void glue_no_task_no_hook() {
    cur = __func__;
    g_start_failure = nullptr;
    g_task_fail = true;
    device_timer_init();   // the task starts with the hook (final review #3)
    g_task_fail = false;
    h::fresh();
    g_seen.clear();
    write(PLUG, "on_for", device_cmd_int(30));
    CHECK(h::cnt("send plug:on_for=30") == 1 && h::cnt("send plug:state=true") == 0,
          "the task did not start: on_for is not the hook's, and switches nothing on");
    write(PLUG, "state", device_cmd_bool(true));
    CHECK(std::count(g_seen.begin(), g_seen.end(), "plug:state=true") == 1, "the alarm hears of a command all the same");
    CHECK(g_start_failure && std::strstr(g_start_failure, "timer"), "and it is noted for status and the health check (R13)");
    g_start_failure = nullptr;
}

// R13 (review 2026-12-16): the three subscriptions were chained with ||, so a refused first one skipped the others;
// each is tried now, and a refusal is noted, not only logged.
static void glue_refused_subscription_noted() {
    cur = __func__;
    h::on_leave = nullptr;
    h::on_join = nullptr;
    g_start_failure = nullptr;
    g_sub_fail_attr = true;
    device_timer_start();
    g_sub_fail_attr = false;
    CHECK(h::on_leave && h::on_join, "ZCL_ATTR refused: leaves and joins are still subscribed");
    CHECK(g_start_failure && std::strstr(g_start_failure, "timer"), "the refusal is noted, naming the timers");
    g_start_failure = nullptr;
    device_timer_start();   // as before, for the checks after this one
}

// R02 (review 2026-12-16): the hub sent on_for's ON at once and kept its OFF in RAM until the task's next pass; a
// restart in between left the device on with no timer. The hook now has the task save first, and sends the ON after.
static void glue_on_for_saved_before_on() {
    cur = __func__;
    h::fresh();
    g_on_notify = [] { pass(); h::trace.push_back("task: " + std::to_string(h::records()) + " stored"); };
    CHECK(write(PLUG, "on_for", device_cmd_int(30)) == DEVCMD_OK, "on_for accepted");
    const auto at = [](const std::string& s) { return std::find(h::trace.begin(), h::trace.end(), s) - h::trace.begin(); };
    CHECK(at("task: 1 stored") < at("send plug:state=true") && h::cnt("send plug:state=true") == 1,
          "the timer is in flash before the ON goes out");
    h::fresh();
    g_nvs_fail = true;
    CHECK(write(PLUG, "on_for", device_cmd_int(30)) == DEVCMD_NOT_SAVED, "a timer the hub could not save: an error");
    g_nvs_fail = false;
    CHECK(h::starts("send") == 0, "and no ON");
    step(1900);
    CHECK(h::starts("send") == 0 && h::records() == 0, "and no timer left: no OFF 30 minutes later, nothing stored");
    h::fresh();
    g_on_notify = nullptr;   // the task is busy (a slow send to a far device) for longer than the hook waits
    const uint64_t t0 = g_now_us;
    CHECK(write(PLUG, "on_for", device_cmd_int(30)) == DEVCMD_NOT_SAVED && h::starts("send") == 0,
          "a save that does not come in time: an error, no ON");
    CHECK(g_now_us - t0 >= 2000000 && g_now_us - t0 < 2100000, "the hook waits 2 s for it, not longer");
    g_on_notify = [] { pass(); };
    step(1900);
    CHECK(h::starts("send") == 0, "and the timer it set is gone: no OFF later");
    // A deliberate restart (an update, Settings) writes what the task has not saved yet: the flush handler.
    h::fresh();
    write(PLUG, "on_in", device_cmd_int(10));   // no save of its own: the task's next pass would write it
    device_timer_flush_now();
    CHECK(h::records() == 1, "the restart's flush writes a timer set within the last second");
    // Final review #4: the flush has the task write, never s_blob from a second task (a torn image would drop every
    // timer at the next boot). With the task busy past the 2 s the flush writes nothing itself.
    h::fresh();
    write(PLUG, "on_in", device_cmd_int(10));
    g_on_notify = nullptr;
    device_timer_flush_now();
    g_on_notify = [] { pass(); };
    CHECK(h::records() == 0, "a busy task: the flush does not write the image itself");
}

// Final review #3: the hook is live from device_timer_init, and httpd, MQTT, the cloud link and Lua start before
// device_timer_start. An on_for then must be saved and sent like any other: the task starts with the hook.
static void glue_on_for_before_start() {
    cur = __func__;
    h::fresh();
    s_task = nullptr;   // a new boot: device_timer_init has run, device_timer_start not yet
    device_timer_init();
    CHECK(write(PLUG, "on_for", device_cmd_int(30)) == DEVCMD_OK && h::cnt("send plug:state=true") == 1,
          "an on_for between init and start is saved and sent");
}

// R10 (review 2026-12-16): while the boot restore waited (up to 2 minutes) the task only saved; a timer set then
// fired late, after the wait. Timers set on this boot now fire during it (the stored ones wait for the restore).
static void glue_new_timer_fires_while_restore_waits() {
    cur = __func__;
    h::fresh();
    h::reboot(0, 0, 0xFFFFFFFF);   // the clock never comes: the restore waits 2 minutes
    h::trace.clear();
    int delays = 0;
    bool fired = false;
    g_on_delay = [&] {
        if (++delays == 5) write(PLUG, "on_in", device_cmd_int(1));
        if (delays == 70) fired = h::cnt("send plug:state=true") == 1;
    };
    restore_when_ready();
    g_on_delay = nullptr;
    CHECK(fired, "a one-minute timer set during the wait fires on time, not after it");
}

int main(int argc, char**) {
    g_log = argc > 1;
    device_timer_init();
    device_timer_start();
    cur = "start";
    CHECK(h::pre && h::on_attr && h::on_leave && h::on_join, "the hook and the three subscriptions");
    CHECK(g_task_name && !std::strcmp(g_task_name, "dtimer") && g_task_stack == 8192 && g_task_prio == 3,
          "task dtimer, 8192 B, priority 3");
    CHECK(!g_start_failure, "a normal start notes nothing");
    glue_refused_subscription_noted();
    glue_on_for_sends_on_and_publishes_off_at();
    glue_bad_minutes_bad_value();
    glue_battery_no_converter();
    glue_unknown_gang_no_converter();
    glue_other_client_off_cancels();
    glue_off_racing_on_for_keeps_off();
    glue_explicit_ep_write_ignored();
    glue_alarm_hears_every_command();
    glue_own_fire_does_not_cancel();
    glue_idle_publishes_empty_then_removes();
    glue_nvs_roundtrip_restart();
    glue_set_while_restore_waits();
    glue_device_leave_keeps_off();
    glue_on_for_saved_before_on();
    glue_new_timer_fires_while_restore_waits();
    glue_on_for_before_start();
    glue_no_task_no_hook();   // last: it leaves the hook cleared
    std::printf("%s: %d of %d checks failed\n", h::fails ? "FAILED" : "OK", h::fails, h::checks);
    return h::fails ? 1 : 0;
}
