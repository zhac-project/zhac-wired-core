// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Zigbee library's calls on top of a stick (see include/esp_zigbee.h). Command numbers and layouts are those of
// TI's "Z-Stack Monitor and Test API"; the way a network is formed is the one the hub's first radio, a CC2652P, used.
#include "esp_zigbee.h"
#include "znp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <unistd.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "ezbee/platform/radio.h"
#include "freertos/task.h"
#include "nvs.h"

using znp::Frame;
using znp::In;
using znp::Out;

static const char* TAG = "stick";

static int64_t now_ms() { return esp_timer_get_time() / 1000; }

// ── State ────────────────────────────────────────────────────────────────
static const char*      s_error = nullptr;
static bool             s_may_erase = false;
static bool             s_form = false;      // start() makes a new network
static bool             s_new = false;       // it did
static const char*      s_partition = nullptr;
static uint32_t         s_channels = 0;
static uint64_t         s_ieee = 0;          // the stick's address
static znp::Network     s_net;               // running now; pan 0xFFFF: none
static std::atomic<int> s_resets{0};
static std::atomic<bool> s_started{false};

static ezb_apsde_data_indication_callback_t s_on_frame = nullptr;
static ezb_apsde_data_confirm_callback_t    s_on_confirm = nullptr;
static ezb_app_signal_handler_t             s_on_signal = nullptr;

// ── The loop: events and posted work, one at a time under the library's lock ─────────────────────────────────
static std::timed_mutex                  s_lib;
static std::mutex                        s_qm;
static std::condition_variable           s_qcv;
static std::deque<std::function<void()>> s_jobs;
static bool                              s_quit = false;

static bool post(std::function<void()> job) {
    const std::lock_guard q(s_qm);
    if (s_jobs.size() >= 1000) return false;   // the loop is stuck; the hub's supervisor sees that by the heartbeat
    s_jobs.push_back(std::move(job));
    s_qcv.notify_one();
    return true;
}
static void quit() {
    const std::lock_guard q(s_qm);
    s_quit = true;
    s_qcv.notify_one();
}

// The port ZHAC_RADIO names, "" while it is not there. auto: found by the names of the ports that are.
static std::string port() {
    const std::string set = std::getenv("ZHAC_RADIO");
    if (set != "auto") return ::access(set.c_str(), F_OK) == 0 ? set : "";
    static const std::string kDir = "/dev/serial/by-id/";   // there only while a port is
    std::vector<std::string> names;
    std::error_code gone;
    for (std::filesystem::directory_iterator i(kDir, gone), end; !gone && i != end; i.increment(gone)) names.push_back(i->path().filename());
    const std::string name = znp::pick_port(names);
    return name.empty() ? "" : kDir + name;
}

// Start the hub again once a stick is plugged in; not at the next try in ten minutes, or never after a refused one.
static std::string s_port;   // the one opened
static void task_wait_for_stick(void*) {
    while (!s_port.empty() && ::access(s_port.c_str(), F_OK) == 0) vTaskDelay(pdMS_TO_TICKS(300));   // just pulled out: its name goes a moment later
    while (port().empty()) vTaskDelay(pdMS_TO_TICKS(2000));
    ESP_LOGW(TAG, "the stick is there now -- starting again");
    vTaskDelay(pdMS_TO_TICKS(1000));   // its access rights come a moment later
    esp_restart();
}
static void wait_for_stick() { xTaskCreate(task_wait_for_stick, "TaskStickWait", 4096, nullptr, 1, nullptr); }
static void lost() {   // on the reading task: the port is gone
    if (s_started) quit();
    wait_for_stick();
}

static void on_event(const Frame& f);
static void event(const Frame& f) {   // on the reading task
    if (f.cmd0 == (znp::kEvent | znp::SYS) && f.cmd1 == 0x80) {   // SYS_RESET_IND
        s_resets++;
        if (s_started) {
            ESP_LOGE(TAG, "the stick restarted by itself");
            quit();
        }
        return;
    }
    post([f] { on_event(f); });
}

// ── Questions to devices (ZDO). The stick says at once whether it sent one; the device's answer is an event ─────
using Answer = std::function<void(ezb_err_t, In&)>;
struct Asked { uint8_t answer; uint64_t from; int part; int64_t until; Answer done; };   // part: see znp::answer_part
static std::list<Asked> s_asked;
static constexpr int    kAnswerMs = 8000;

static ezb_err_t ask(uint8_t cmd, const Out& o, uint64_t from, Answer done, int part = -1) {
    Frame a;
    if (!znp::call(znp::ZDO, cmd, o, a) || a.len < 1) return EZB_ERR_FAIL;
    if (a.data[0]) return EZB_MAKE_ERROR(EZB_ERR_CATEGORY_NWK, a.data[0]);
    s_asked.push_front({static_cast<uint8_t>(cmd | 0x80), from, part, now_ms() + kAnswerMs, std::move(done)});
    return EZB_ERR_NONE;
}
static void finish(std::list<Asked>::iterator it, ezb_err_t e, In in) {
    const Answer done = std::move(it->done);
    s_asked.erase(it);   // first: `done` may ask again
    done(e, in);
}
static void answered(const Frame& f) {
    In in(f);
    // Every answer starts with the short address it came from, NWK_addr_rsp with status and the address asked for.
    const bool     by_ieee = f.cmd1 == 0x80;
    const uint64_t from = by_ieee ? (In(f).u8(), In(f.data + 1, f.len ? f.len - 1u : 0u).u64()) : in.u16();
    // Newest first: whoever asked before has given up by now, only its question is still in the list.
    const int  part = znp::answer_part(f);
    const auto it = std::find_if(s_asked.begin(), s_asked.end(), [&](const Asked& a) {
        return a.answer == f.cmd1 && a.from == from && (part < 0 || a.part < 0 || a.part == part);
    });
    if (it != s_asked.end()) finish(it, EZB_ERR_NONE, in);
}
static void give_up_old() {
    const int64_t now = now_ms();
    for (auto it = s_asked.begin(); it != s_asked.end();) {
        const auto one = it++;
        if (one->until > now) continue;
        finish(one, EZB_ERR_TIMEOUT, In(nullptr, 0));
        it = s_asked.begin();   // the answer's receiver may have changed the list
    }
}

// ── Addresses: short to IEEE, from what devices said and the stick's own table ───────────────────────────────
struct Known { uint64_t ieee; int64_t until; };   // then the stick is asked again: an address can go to another device
static std::unordered_map<uint16_t, Known>    s_ieee_of;
static std::unordered_map<uint16_t, int64_t>  s_unknown;   // short addresses the stick did not know, until when

static void learn(uint16_t nwk, uint64_t ieee) {
    std::erase_if(s_ieee_of, [&](const auto& e) { return e.second.ieee == ieee; });
    s_ieee_of[nwk] = {ieee, now_ms() + 10 * 60000};
    s_unknown.erase(nwk);
}

ezb_err_t ezb_address_extended_by_short(ezb_shortaddr_t nwk, ezb_extaddr_t* ext) {
    uint64_t old = 0;
    if (const auto it = s_ieee_of.find(nwk); it != s_ieee_of.end()) {
        ext->u64 = old = it->second.ieee;
        if (it->second.until > now_ms()) return EZB_ERR_NONE;
    }
    if (const auto it = s_unknown.find(nwk); it != s_unknown.end() && it->second > now_ms()) return EZB_ERR_NOT_FOUND;
    static int64_t silent_until = 0;   // no answer: many addresses are asked for in a row, and each would wait as long
    if (now_ms() < silent_until) return old ? EZB_ERR_NONE : EZB_ERR_NOT_FOUND;
    Frame a;   // UTIL_ADDRMGR_NWK_ADDR_LOOKUP
    const bool answered = znp::call(znp::UTIL, 0x41, Out{}.u16(nwk), a);
    if (!answered) silent_until = now_ms() + 10000;
    uint64_t ieee = answered ? In(a).u64() : 0;
    if (old && (ieee == 0 || ieee == UINT64_MAX)) ieee = old;
    if (ieee == 0 || ieee == UINT64_MAX) {
        s_unknown[nwk] = now_ms() + 60000;
        return EZB_ERR_NOT_FOUND;
    }
    learn(nwk, ieee);
    ext->u64 = ieee;
    return EZB_ERR_NONE;
}

// ── Neighbours and routes: the stick's own tables, asked once a minute as any device's are ───────────────────
static std::vector<ezb_nwk_neighbor_info_t> s_near, s_near_new;

// The stick gives a link quality made from the signal: 0 at -87 dBm, 255 at -10.
static int8_t rssi_of(uint8_t lqi) { return static_cast<int8_t>(lqi * 77 / 255 - 87); }

static ezb_zdp_nwk_mgmt_lqi_neighbor_table_entry_t read_neighbour(In& in) {
    ezb_zdp_nwk_mgmt_lqi_neighbor_table_entry_t n{};
    n.extended_pan_id.u64 = in.u64();
    n.extended_addr.u64 = in.u64();
    n.nwk_addr = in.u16();
    const uint8_t kind = in.u8();
    n.device_type = kind & 3;
    n.rx_on_when_idle = kind >> 2 & 3;
    n.affinity = kind >> 4 & 7;
    n.permit_joining = in.u8() & 3;
    n.device_depth = in.u8();
    n.lqa = in.u8();
    return n;
}
static std::vector<ezb_nwk_route_info_t> s_routes, s_routes_new;
static void ask_routes(uint8_t start) {
    ask(0x32, Out{}.u16(0).u8(start), 0, [start](ezb_err_t e, In& in) {
        if (e || in.u8()) return;
        const uint8_t total = in.u8();
        in.u8();
        const uint8_t count = in.u8();
        for (uint8_t i = 0; i < count; i++) {
            ezb_nwk_route_info_t r{};
            r.dest_addr = in.u16();
            r.flags.status = in.u8() & 7;   // the numbers of ezb_nwk_route_state_t
            r.next_hop_addr = in.u16();
            if (in.bad) return;
            s_routes_new.push_back(r);
        }
        if (count && start + count < total) ask_routes(static_cast<uint8_t>(start + count));
        else s_routes.swap(s_routes_new);
    }, start);
}
static void ask_neighbours(uint8_t start) {
    ask(0x31, Out{}.u16(0).u8(start), 0, [start](ezb_err_t e, In& in) {
        if (e || in.u8()) return;
        const uint8_t total = in.u8();
        in.u8();
        const uint8_t count = in.u8();
        for (uint8_t i = 0; i < count && !in.bad; i++) {
            const auto n = read_neighbour(in);
            if (in.bad) return;
            ezb_nwk_neighbor_info_t v{};
            v.ieee_addr = n.extended_addr;
            v.short_addr = n.nwk_addr;
            v.device_type = n.device_type;
            v.depth = n.device_depth;
            v.rx_on_when_idle = n.rx_on_when_idle;
            v.relationship = n.affinity;
            v.lqi = n.lqa;
            v.rssi = rssi_of(n.lqa);
            s_near_new.push_back(v);
        }
        if (count && start + count < total) ask_neighbours(static_cast<uint8_t>(start + count));
        else { s_near.swap(s_near_new); ask_routes(0); }
    }, start);
}
static void refresh_neighbours() {
    static int64_t next = 0;
    if (now_ms() < next) return;
    next = now_ms() + 60000;
    s_near_new.clear();
    s_routes_new.clear();
    ask_neighbours(0);
}
ezb_err_t ezb_nwk_get_next_neighbor(ezb_nwk_info_iterator_t* it, ezb_nwk_neighbor_info_t* out) {
    const auto i = reinterpret_cast<uintptr_t>(*it);
    if (i >= s_near.size()) return EZB_ERR_NOT_FOUND;
    *out = s_near[i];
    *it = reinterpret_cast<void*>(i + 1);
    return EZB_ERR_NONE;
}
ezb_err_t ezb_nwk_get_next_route(ezb_nwk_info_iterator_t* it, ezb_nwk_route_info_t* out) {
    const auto i = reinterpret_cast<uintptr_t>(*it);
    if (i >= s_routes.size()) return EZB_ERR_NOT_FOUND;
    *out = s_routes[i];
    *it = reinterpret_cast<void*>(i + 1);
    return EZB_ERR_NONE;
}
// shortcut: no route records, so the map names only the next router on the way to a device; SRC_RTG_IND (0x45C4) brings them,
// to be added once the order of its relays was seen on a real network.
ezb_err_t ezb_nwk_get_next_route_record(ezb_nwk_info_iterator_t*, ezb_nwk_route_record_info_t*) { return EZB_ERR_NOT_FOUND; }

// ── Which network is this hub's ──────────────────────────────────────────
// The stick, the network's extended PAN id, and whether the network was finished: from then on a stick without one has
// lost it, before that it was never made.
struct Mine { uint64_t ieee; uint8_t ext[8]; uint64_t made; };
static constexpr char kNs[] = "zb_stick", kKey[] = "network";

static bool mine_load(Mine& m) {
    nvs_handle_t h;
    if (nvs_open_from_partition(s_partition, kNs, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = sizeof m;
    const bool ok = nvs_get_blob(h, kKey, &m, &n) == ESP_OK && n == sizeof m;
    nvs_close(h);
    return ok;
}
bool storage_save();   // linux/main/storage.h: on a read-only card nvs_commit says yes, and the next start would not know the network
static bool mine_save(const uint8_t ext[8], bool made) {
    Mine m{s_ieee, {}, made};
    std::memcpy(m.ext, ext, 8);
    nvs_handle_t h;
    if (nvs_open_from_partition(s_partition, kNs, NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = nvs_set_blob(h, kKey, &m, sizeof m) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok && storage_save();
}
// Firmware versions differ in the byte order they keep it in; 64 random bits match backwards only when they are ours.
static bool same(const uint8_t a[8], const uint8_t b[8]) { return std::equal(a, a + 8, b) || std::equal(a, a + 8, std::reverse_iterator(b + 8)); }

// ── Starting the stick ───────────────────────────────────────────────────
enum : uint16_t {   // items in the stick's memory
    NV_NIB = 0x0021, NV_STARTUP_OPTION = 0x0003, NV_EXTENDED_PAN_ID = 0x002D, NV_PRECFGKEY = 0x0062,
    NV_PRECFGKEYS_ENABLE = 0x0063, NV_PANID = 0x0083, NV_CHANLIST = 0x0084, NV_LOGICAL_TYPE = 0x0087,
    NV_ZDO_DIRECT_CB = 0x008F, NV_APS_USE_EXT_PANID = 0x0047, NV_CONFIGURED = 0x0060, NV_CONFIGURED_OLD = 0x0F00,
    NV_ON_A_NETWORK = 0x0055,
};

static bool ok(uint8_t subsystem, uint8_t cmd, const Out& o) {
    Frame a;
    return znp::call(subsystem, cmd, o, a) && a.len >= 1 && a.data[0] == 0;
}
static bool nv_put(uint16_t id, const void* p, uint8_t n) {
    Frame a;   // OSAL_NV_ITEM_INIT makes the item when there is none, OSAL_NV_WRITE_EXT sets it either way
    return znp::call(znp::SYS, 0x07, Out{}.u16(id).u16(n).u8(n).bytes(p, n), a) &&
           ok(znp::SYS, 0x1D, Out{}.u16(id).u16(0).u16(n).bytes(p, n));
}
static bool nv_put8(uint16_t id, uint8_t v) { return nv_put(id, &v, 1); }

// Signs that somebody had a network here, whatever became of its record. No answer counts as one.
static bool used_before() {
    for (const uint16_t id : {NV_ON_A_NETWORK, NV_CONFIGURED, NV_CONFIGURED_OLD}) {
        Frame a;
        if (!znp::call(znp::SYS, 0x1C, Out{}.u16(id).u16(0), a)) return true;
        if (a.len >= 3 && a.data[0] == 0 && a.data[2] != 0) return true;
    }
    return false;
}

struct Info { uint8_t state; znp::Network net; };
static constexpr uint8_t kCoordinatorUp = 9;
static bool info(Info& i) {   // ZDO_EXT_NWK_INFO
    Frame a;
    if (!znp::call(znp::ZDO, 0x50, Out{}, a)) return false;
    In in(a);
    in.u16();
    i.state = in.u8();
    i.net.pan = in.u16();
    in.u16();
    if (const uint8_t* ext = in.bytes(8)) std::memcpy(i.net.ext, ext, 8);
    in.bytes(8);
    i.net.channel = in.u8();
    return !in.bad;
}
static int  s_resets_up = 0;   // s_resets when the network was seen running
static bool is_up() {
    const int resets = s_resets;
    Info i{};
    if (!info(i) || i.state != kCoordinatorUp || !i.net.there()) return false;
    s_net = i.net;
    s_resets_up = resets;
    return true;
}
static bool wait_up(int seconds) {
    for (const int64_t end = now_ms() + seconds * 1000; now_ms() < end; vTaskDelay(pdMS_TO_TICKS(200)))
        if (is_up()) return true;
    return false;
}
static bool reset_stick() {
    const int before = s_resets;
    znp::send_event(znp::SYS, 0x00, Out{}.u8(1));
    for (int i = 0; i < 200; i++, vTaskDelay(pdMS_TO_TICKS(50)))
        if (s_resets != before) return true;
    ESP_LOGE(TAG, "the stick did not restart");
    return false;
}

static bool form() {
    uint8_t ext[8], key[16];
    esp_fill_random(ext, sizeof ext);
    esp_fill_random(key, sizeof key);
    const uint16_t pan = static_cast<uint16_t>(1 + esp_random() % 0xFFFD);
    if (!mine_save(ext, false)) {   // before the stick has it: a network nobody knows would be refused at the next start
        ESP_LOGE(TAG, "cannot save which network is this hub's");
        return false;
    }
    ESP_LOGW(TAG, "making a new network on the stick");
    Frame a;
    const uint8_t  chan[4] = {uint8_t(s_channels), uint8_t(s_channels >> 8), uint8_t(s_channels >> 16), uint8_t(s_channels >> 24)};
    const uint8_t  pan_le[2] = {uint8_t(pan), uint8_t(pan >> 8)};
    if (znp::call(znp::SYS, 0x13, Out{}.u16(NV_NIB), a) && In(a).u16())
        znp::call(znp::SYS, 0x12, Out{}.u16(NV_NIB).u16(In(a).u16()), a);
    // Startup option 1: forget the settings, done at the reset. 2: forget the network, done when forming starts; without
    // it there the children of the network before stay in the stick's table.
    const bool set = nv_put8(NV_STARTUP_OPTION, 3) && reset_stick() && nv_put8(NV_STARTUP_OPTION, 2) &&
                     nv_put8(NV_LOGICAL_TYPE, 0) && nv_put8(NV_PRECFGKEYS_ENABLE, 1) && nv_put8(NV_ZDO_DIRECT_CB, 1) &&
                     nv_put(NV_PANID, pan_le, 2) && nv_put(NV_CHANLIST, chan, 4) && nv_put(NV_PRECFGKEY, key, 16) &&
                     nv_put(NV_EXTENDED_PAN_ID, ext, 8) && nv_put(NV_APS_USE_EXT_PANID, ext, 8) &&
                     ok(znp::APP_CNF, 0x08, Out{}.u8(1).u32(s_channels)) && ok(znp::APP_CNF, 0x08, Out{}.u8(0).u32(0));
    explicit_bzero(key, sizeof key);
    if (!set) return false;
    znp::call(znp::APP_CNF, 0x05, Out{}.u8(4), a);   // form; some firmware answers only once it is done
    if (!wait_up(40)) {
        ESP_LOGE(TAG, "the stick did not make a network");
        return false;
    }
    if (!nv_put8(NV_STARTUP_OPTION, 0)) return false;   // the stick has done it by now; left set, it would forget this network too
    if (!same(s_net.ext, ext)) ESP_LOGW(TAG, "the stick did not take the network id it was given");
    if (!mine_save(s_net.ext, true)) return false;
    // The mark other hub software looks for: without it, one that gets this stick would make a network over ours.
    nv_put8(NV_CONFIGURED, 0x55);
    znp::call(znp::APP_CNF, 0x05, Out{}.u8(2), a);   // the last step of forming; it opens the network
    if (ezb_bdb_open_network(0) && ezb_bdb_open_network(0)) ESP_LOGE(TAG, "the new network could not be closed: it stays open for a few minutes");   // only a person may open it
    return true;
}

static bool resume() {
    if (!is_up()) {   // else it ran on while the hub restarted
        Frame a;
        znp::call(znp::ZDO, 0x40, Out{}.u16(100), a);   // some firmware answers only once it is up
        if (!wait_up(30)) {
            ESP_LOGE(TAG, "the stick did not start its network");
            return false;
        }
    }
    Mine m{};
    if (mine_load(m) && same(s_net.ext, m.ext)) return m.made || mine_save(s_net.ext, true);
    ESP_LOGE(TAG, "the stick started another network than its memory said");
    return false;
}

static bool register_endpoints() {
    // The endpoints the boards have (register_coordinator_endpoint in esp_zigbee_backend.cpp): 1 with Basic, Groups
    // and OTA Upgrade, 11 and 110 with Basic alone. Home Automation, device id 5.
    const auto add = [](uint8_t ep, std::initializer_list<uint16_t> in, std::initializer_list<uint16_t> out) {
        Out o;
        o.u8(ep).u16(0x0104).u16(5).u8(0).u8(0).u8(static_cast<uint8_t>(in.size()));
        for (const uint16_t c : in) o.u16(c);
        o.u8(static_cast<uint8_t>(out.size()));
        for (const uint16_t c : out) o.u16(c);
        Frame a;
        return znp::call(znp::AF, 0x00, o, a) && a.len && (a.data[0] == 0 || a.data[0] == 0x02 || a.data[0] == 0xB8);   // has it already: B8 on a real stick, 02 in TI's 3.0.x source
    };
    return add(1, {0x0000, 0x0004, 0x0019}, {0x0004}) && add(11, {0x0000}, {}) && add(110, {0x0000}, {});
}

static bool ping() {
    Frame a;
    return znp::call(znp::SYS, 0x01, Out{}, a, 1000);
}
static bool answers() {
    if (ping() || ping()) return true;
    znp::wake_bootloader();
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (ping()) return true;
    if (Mine m{}; !mine_load(m)) return false;   // a hub that has no stick yet does not reset one it cannot ask
    znp::pull_reset();
    vTaskDelay(pdMS_TO_TICKS(2000));
    return ping() || ping();
}

const char* esp_zigbee_stick_error(void) { return s_error; }
void        esp_zigbee_stick_may_erase(void) { s_may_erase = true; }

esp_err_t esp_zigbee_init(const esp_zigbee_config_t* cfg) {
    const auto stop = [](esp_err_t e, const char* word, const char* why) {
        s_error = word;
        ESP_LOGE(TAG, "%s", why);
        return e;
    };
    s_partition = cfg->platform_config.storage_partition_name;
    if (const char* set = std::getenv("ZHAC_RADIO"); !set || !*set) return stop(ESP_ERR_INVALID_STATE, "no_radio", "no Zigbee stick set: start the hub with ZHAC_RADIO=/dev/serial/by-id/...");
    s_port = port();
    if (s_port.empty()) {
        wait_for_stick();
        return stop(ESP_FAIL, "stick_not_found", "the Zigbee stick is not plugged in (ZHAC_RADIO=auto: or there are several serial ports and it cannot be told which)");
    }
    switch (znp::open(s_port.c_str(), event, lost)) {
        case znp::Open::NOT_FOUND: return stop(ESP_FAIL, "stick_not_found", "the Zigbee stick cannot be opened");
        case znp::Open::DENIED:    return stop(ESP_FAIL, "stick_no_access", "no permission to open the Zigbee stick: is the hub's user in the port's group (dialout)?");
        case znp::Open::BUSY:      return stop(ESP_FAIL, "stick_busy", "another program uses the Zigbee stick");
        case znp::Open::OK:        break;
    }
    if (!answers()) return stop(ESP_FAIL, "stick_silent", "the stick does not answer: not one with TI's coordinator firmware?");
    Frame a;
    if (!znp::call(znp::SYS, 0x02, Out{}, a) || a.len < 5) return stop(ESP_FAIL, "stick_silent", "the stick does not say its version");
    In v(a);
    v.u8();
    const uint8_t product = v.u8(), major = v.u8(), minor = v.u8(), fix = v.u8();
    ESP_LOGI(TAG, "%s: Z-Stack product %u, %u.%u.%u, revision %u", s_port.c_str(), product, major, minor, fix, (unsigned)v.u32());
    if (product != 1 && product != 2)   // 1: Z-Stack 3.x.0 (CC2652, CC1352); 2: 3.0.x (CC2538, CC2530); 0 is 1.2
        return stop(ESP_ERR_INVALID_STATE, "stick_firmware", "the stick's firmware is not Z-Stack 3");
    if (!znp::call(znp::SYS, 0x04, Out{}, a) || a.len < 8 || (s_ieee = In(a).u64()) == 0)
        return stop(ESP_FAIL, "stick_silent", "the stick does not say its address");

    // What is on it? Only read: nothing is changed or sent on the air yet.
    znp::Network on;
    if (!znp::call(znp::SYS, 0x13, Out{}.u16(NV_NIB), a) || a.len < 2) return stop(ESP_FAIL, "stick_silent", "the stick's memory cannot be read");
    const uint16_t len = In(a).u16();
    const bool readable = len == 0 || (znp::call(znp::SYS, 0x1C, Out{}.u16(NV_NIB).u16(0), a) && a.len == len + 2u && a.data[0] == 0 &&
                                       znp::read_nib(a.data + 2, a.data[1], on));
    if (len == 0 || (readable && !on.there())) {   // an error reads as "nothing there" too: ask the radio as well
        Info now{};
        if (!info(now)) return stop(ESP_FAIL, "stick_silent", "the stick does not say what network it is in");
        on = now.net;
    }
    Mine mine{};
    const bool known = mine_load(mine);
    if (s_may_erase) {
        s_form = true;
    } else if (!readable) {
        return stop(ESP_ERR_INVALID_STATE, "stick_firmware", "the stick keeps its network in a form this hub cannot read -- left alone");
    } else if (on.there() && !(known && same(on.ext, mine.ext))) {
        ESP_LOGE(TAG, "the stick holds a network that is not this hub's (pan 0x%04x, channel %u)", on.pan, on.channel);
        return stop(ESP_ERR_INVALID_STATE, "stick_foreign_network", "left alone: it may be the one your home runs on. \"Reset Zigbee network\" erases it");
    } else if (!known && !on.there() && used_before()) {
        return stop(ESP_ERR_INVALID_STATE, "stick_foreign_network", "the stick was used by another system, but its network cannot be read -- left alone. \"Reset Zigbee network\" erases it");
    } else if (known && mine.ieee != s_ieee && (mine.made || on.there())) {
        return stop(ESP_ERR_INVALID_STATE, "stick_other", "this is not the stick the hub's network is on -- left alone. Put the old one back, or reset the Zigbee network");
    } else if (known && mine.made && !on.there()) {
        return stop(ESP_ERR_INVALID_STATE, "stick_empty", "the hub's network is gone from the stick (new firmware?). \"Reset Zigbee network\" makes a new one");
    } else {
        s_form = !on.there();
    }
    return ESP_OK;
}

esp_err_t esp_zigbee_start(bool) {
    s_new = s_form;
    if ((s_form ? form() : resume()) && register_endpoints()) {
        s_started = true;
        if (s_resets == s_resets_up) return ESP_OK;   // else it restarted in between, and nobody has noticed
        s_started = false;
    }
    s_error = "radio_init_failed";
    s_net = {};
    return ESP_FAIL;
}

esp_err_t esp_zigbee_launch_mainloop(void) {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock q(s_qm);
            s_qcv.wait_for(q, std::chrono::seconds(1), [] { return s_quit || !s_jobs.empty(); });
            if (s_quit) return ESP_FAIL;
            if (!s_jobs.empty()) {
                job = std::move(s_jobs.front());
                s_jobs.pop_front();
            }
        }
        const std::lock_guard l(s_lib);
        if (job) job();
        give_up_old();
        refresh_neighbours();
        static int64_t next_ping = 0;
        if (now_ms() < next_ping) continue;
        next_ping = now_ms() + 10000;
        if (ping() || ping() || ping()) continue;
        ESP_LOGE(TAG, "the stick stopped answering");
        return ESP_FAIL;
    }
}

bool esp_zigbee_lock_acquire(TickType_t ticks) {
    if (ticks != portMAX_DELAY) return s_lib.try_lock_for(std::chrono::milliseconds(pdTICKS_TO_MS(ticks)));
    s_lib.lock();
    return true;
}
void      esp_zigbee_lock_release(void) { s_lib.unlock(); }
esp_err_t esp_zigbee_task_queue_post(esp_zigbee_callback_t cb, void* ctx) { return post([cb, ctx] { cb(ctx); }) ? ESP_OK : ESP_FAIL; }

// ── Frames to and from devices ───────────────────────────────────────────
struct Sent { bool waiting; uint8_t src, dst, len; uint16_t nwk, cluster; uint8_t data[100]; };
static Sent    s_sent[256];   // by the number the stick gives back with the outcome
static uint8_t s_number = 0;

void ezb_apsde_data_indication_handler_register(ezb_apsde_data_indication_callback_t cb) { s_on_frame = cb; }
void ezb_apsde_data_confirm_handler_register(ezb_apsde_data_confirm_callback_t cb) { s_on_confirm = cb; }

ezb_err_t ezb_apsde_data_request(const ezb_apsde_data_req_t* r) {
    // shortcut: a stick sends a frame under its endpoint's profile, and all of ours are Home Automation; another profile (Shelly 0xC001) needs an endpoint of its own.
    if (r->profile_id != 0x0104) return EZB_ERR_NOT_SUPPORTED;
    const bool group = r->dst_address.addr_mode == EZB_ADDR_MODE_GROUP;
    if (!group && r->dst_address.addr_mode != EZB_ADDR_MODE_SHORT) return EZB_ERR_INV_ARG;
    if (r->asdu_length > sizeof Sent::data) return EZB_ERR_INV_SIZE;
    const uint8_t number = ++s_number;
    const uint8_t options = (r->tx_options & EZB_APSDE_TX_OPT_ACK_TX ? 0x10 : 0) | 0x20;   // ask for an APS ack; find a route
    const uint8_t radius = r->radius ? r->radius : 30;
    Sent& s = s_sent[number];
    s = {!group, r->src_endpoint, r->dst_endpoint, static_cast<uint8_t>(r->asdu_length), r->dst_address.u.short_addr, r->cluster_id, {}};
    std::memcpy(s.data, r->asdu, r->asdu_length);
    Frame a;
    const bool answered = group
        ? znp::call(znp::AF, 0x02, Out{}.u8(1).u64(r->dst_address.u.group_addr.group).u8(0xFF).u16(0).u8(r->src_endpoint).u16(r->cluster_id)
                                       .u8(number).u8(0).u8(radius).u16(r->asdu_length).bytes(r->asdu, r->asdu_length), a)
        : znp::call(znp::AF, 0x01, Out{}.u16(s.nwk).u8(r->dst_endpoint).u8(r->src_endpoint).u16(r->cluster_id)
                                       .u8(number).u8(options).u8(radius).u8(s.len).bytes(r->asdu, r->asdu_length), a);
    const uint8_t status = answered && a.len ? a.data[0] : 0xFF;
    if (status == 0) return EZB_ERR_NONE;
    s.waiting = false;
    if (status == 0x10 || status == 0x11 || status == 0x1A) return EZB_ERR_NO_MEM;   // out of buffers: again in a moment
    return EZB_MAKE_ERROR(EZB_ERR_CATEGORY_APS, status);
}

static void on_confirm(In in) {
    const uint8_t status = in.u8();
    in.u8();
    Sent& s = s_sent[in.u8()];
    if (in.bad || !s.waiting) return;
    s.waiting = false;
    const Sent copy = s;   // the receiver may send, and the numbers go round
    ezb_apsde_data_confirm_t c{};
    c.dst_address.addr_mode = EZB_ADDR_MODE_SHORT;
    c.dst_address.u.short_addr = copy.nwk;
    c.src_endpoint = copy.src;
    c.dst_endpoint = copy.dst;
    c.cluster_id = copy.cluster;
    c.profile_id = 0x0104;
    c.status = status;
    c.asdu_length = copy.len;
    c.asdu = const_cast<uint8_t*>(copy.data);
    if (s_on_confirm) s_on_confirm(&c);
}

static void on_frame(In in, bool ext) {
    ezb_apsde_data_ind_t d{};
    const uint16_t group = in.u16();
    d.cluster_id = in.u16();
    if (ext && in.u8() != EZB_ADDR_MODE_SHORT) return;   // from outside the network, or by IEEE address: not ours
    d.src_address.addr_mode = EZB_ADDR_MODE_SHORT;
    d.src_address.u.short_addr = ext ? static_cast<uint16_t>(in.u64()) : in.u16();
    d.src_endpoint = in.u8();
    if (ext) in.u16();
    d.dst_endpoint = in.u8();
    in.u8();
    d.lqi = std::max<uint8_t>(in.u8(), 1);   // 0 would read as "not measured"
    d.security_status = in.u8();
    in.u32();
    in.u8();
    d.asdu_length = ext ? in.u16() : in.u8();
    d.asdu = const_cast<uint8_t*>(in.bytes(d.asdu_length));
    if (in.bad) return;
    d.rssi = rssi_of(d.lqi);
    d.profile_id = 0x0104;   // the stick does not say; it hands over only what matches the endpoint's
    d.dst_address.addr_mode = group ? EZB_ADDR_MODE_GROUP : EZB_ADDR_MODE_SHORT;
    if (group) d.dst_address.u.group_addr.group = group;
    if (!s_on_frame || s_on_frame(&d)) return;
    // Left to the library: a device asks for new firmware (OTA Query Next Image). There is none here; one that gets no
    // answer stays awake and asks again.
    if (d.cluster_id != 0x0019 || d.asdu_length < 3 || (d.asdu[0] & 0x0F) != 0x01 || d.asdu[2] != 0x01) return;
    uint8_t none[] = {0x19, d.asdu[1], 0x02, 0x98};
    ezb_apsde_data_req_t r{};
    r.dst_address = d.src_address;
    r.dst_endpoint = d.src_endpoint;
    r.src_endpoint = 1;
    r.cluster_id = d.cluster_id;
    r.profile_id = 0x0104;
    r.asdu = none;
    r.asdu_length = sizeof none;
    ezb_apsde_data_request(&r);
}

extern "C" int aps_group_table_add(uint16_t group, uint8_t endpoint) {   // not in any header; declared where it is used
    const uint8_t no_name[17] = {};
    Frame a;
    if (!znp::call(znp::ZDO, 0x4B, Out{}.u8(endpoint).u16(group).bytes(no_name, sizeof no_name), a) || !a.len) return EZB_ERR_FAIL;
    return a.data[0] == 0xB8 ? 0 : a.data[0];   // B8: in it already
}

// ── What happens in the network ──────────────────────────────────────────
struct Signal { ezb_app_signal_type_t type; const void* params; };

static void raise(ezb_app_signal_type_t type, const void* params) {
    Signal s{type, params};
    const ezb_app_signal_t p = &s;
    if (s_on_signal) s_on_signal(&p);
}
ezb_err_t ezb_app_signal_add_handler(ezb_app_signal_handler_t h) { s_on_signal = h; return EZB_ERR_NONE; }
const void* ezb_app_signal_get_params(const ezb_app_signal_t* s) { return static_cast<const Signal*>(*s)->params; }
ezb_app_signal_type_t ezb_app_signal_get_type(const ezb_app_signal_t* s) { return static_cast<const Signal*>(*s)->type; }
const char* ezb_app_signal_to_string(ezb_app_signal_type_t) { return "stick"; }

static void on_event(const Frame& f) {
    In in(f);
    switch (f.cmd0 << 8 | f.cmd1) {
        case 0x4480: return on_confirm(in);
        case 0x4481: return on_frame(in, false);
        case 0x4482: return on_frame(in, true);
        case 0x45C1: {   // END_DEVICE_ANNCE_IND
            in.u16();
            ezb_zdo_signal_device_annce_params_t p{};
            p.short_addr = in.u16();
            p.device_addr.u64 = in.u64();
            p.capability = in.u8();
            if (in.bad) return;
            learn(p.short_addr, p.device_addr.u64);
            return raise(EZB_ZDO_SIGNAL_DEVICE_ANNCE, &p);
        }
        case 0x45CA: {   // TC_DEV_IND: the trust centre let a device in
            ezb_zdo_signal_device_authorized_params_t p{};
            p.short_addr = in.u16();
            p.device_addr.u64 = in.u64();
            if (in.bad) return;
            learn(p.short_addr, p.device_addr.u64);
            return raise(EZB_ZDO_SIGNAL_DEVICE_AUTHORIZED, &p);
        }
        case 0x45C9: {   // LEAVE_IND
            ezb_zdo_signal_leave_indication_params_t p{};
            p.short_addr = in.u16();
            p.device_addr.u64 = in.u64();
            in.u16();
            p.leave_type = in.u8() ? EZB_ZDO_LEAVE_TYPE_REJOIN : EZB_ZDO_LEAVE_TYPE_RESET;
            if (p.device_addr.u64) raise(EZB_ZDO_SIGNAL_LEAVE_INDICATION, &p);
            return;
        }
        case 0x45CB: {   // PERMIT_JOIN_IND
            const ezb_nwk_signal_permit_join_status_params_t p{in.u8()};
            return raise(EZB_NWK_SIGNAL_PERMIT_JOIN_STATUS, &p);
        }
        case 0x45C0:   // STATE_CHANGE_IND
            if (const uint8_t state = in.u8(); state < kCoordinatorUp - 1) ESP_LOGW(TAG, "the stick's network state is %u", state);
            return;
        default:
            if (f.cmd0 == (znp::kEvent | znp::ZDO) && f.cmd1 >= 0x80 && f.cmd1 < 0xC0) answered(f);
    }
}

// ── Forming and opening the network ──────────────────────────────────────
ezb_err_t ezb_bdb_set_primary_channel_set(uint32_t mask) { s_channels = mask & 0x07FFF800; return EZB_ERR_NONE; }
ezb_err_t ezb_bdb_set_secondary_channel_set(uint32_t) { return EZB_ERR_NONE; }
ezb_bdb_comm_status_t ezb_bdb_get_commissioning_status(void) { return s_net.there() ? EZB_BDB_STATUS_SUCCESS : EZB_BDB_STATUS_NOT_ON_A_NETWORK; }

// The network was made or taken up in esp_zigbee_start(); what is left is to tell the hub which of the two.
ezb_err_t ezb_bdb_start_top_level_commissioning(ezb_bdb_comm_mode_mask_t) {
    if (!s_net.there()) return EZB_ERR_INV_STATE;
    post([] {
        const ezb_bdb_signal_simple_params_t p{EZB_BDB_STATUS_SUCCESS};
        raise(std::exchange(s_new, false) ? EZB_BDB_SIGNAL_FORMATION : EZB_BDB_SIGNAL_DEVICE_REBOOT, &p);
    });
    return EZB_ERR_NONE;
}
ezb_err_t ezb_bdb_open_network(uint8_t seconds) {   // every router and the stick; 255 would be for ever
    const Out o = Out{}.u8(0x0F).u16(0xFFFC).u8(std::min<uint8_t>(seconds, 254)).u8(1);
    return ok(znp::ZDO, 0x36, o) ? EZB_ERR_NONE : EZB_ERR_FAIL;
}

// ── The network's particulars ────────────────────────────────────────────
ezb_panid_t ezb_nwk_get_panid(void) { return s_net.pan; }
uint8_t     ezb_nwk_get_current_channel(void) { return s_net.channel; }
void        ezb_nwk_get_extended_panid(ezb_extpanid_t* e) { std::memcpy(e->u8, s_net.ext, 8); }
void        ezb_nwk_get_extended_address(ezb_extaddr_t* e) { e->u64 = s_ieee; }
void        ezb_plat_radio_get_macaddr(uint8_t* mac) { std::memcpy(mac, &s_ieee, 8); }
void        ezb_nwk_set_extended_address(const ezb_extaddr_t* e) {
    if (e->u64 != s_ieee) ESP_LOGE(TAG, "the network was made under another address; the stick keeps its own");
}

// Not on a stick yet: importing a network, install codes, a new key or channel, the noise scan, the frame counter.
// The hub's page does not offer them on Linux.
void      ezb_nwk_set_panid(ezb_panid_t) {}
void      ezb_set_use_extended_panid(const ezb_extpanid_t*) {}
ezb_err_t ezb_nwk_set_update_id(uint8_t) { return EZB_ERR_NOT_SUPPORTED; }
uint8_t   ezb_nwk_get_update_id(void) { return 0; }
ezb_err_t ezb_nwk_set_frame_counter(uint32_t) { return EZB_ERR_NOT_SUPPORTED; }
uint32_t  ezb_nwk_get_frame_counter(void) { return 0; }
ezb_err_t ezb_nwk_scan(const ezb_nwk_scan_req_t*) { return EZB_ERR_NOT_SUPPORTED; }
ezb_err_t ezb_secur_set_network_key(const uint8_t*) { return EZB_ERR_NOT_SUPPORTED; }
ezb_err_t ezb_secur_get_network_key(uint8_t*) { return EZB_ERR_NOT_SUPPORTED; }
ezb_err_t ezb_secur_switch_network_key(const uint8_t*, uint8_t) { return EZB_ERR_NOT_SUPPORTED; }
ezb_err_t ezb_secur_broadcast_network_key(const uint8_t*, uint8_t) { return EZB_ERR_NOT_SUPPORTED; }
ezb_err_t ezb_secur_broadcast_switch_network_key(uint8_t) { return EZB_ERR_NOT_SUPPORTED; }
ezb_err_t ezb_secur_ic_add(const ezb_extaddr_t*, ezb_secur_ic_type_t, const uint8_t*) { return EZB_ERR_NOT_SUPPORTED; }
ezb_err_t ezb_zdo_nwk_mgmt_nwk_update_req(const ezb_zdo_nwk_mgmt_nwk_update_req_t*) { return EZB_ERR_NOT_SUPPORTED; }
extern "C" uint8_t nwk_secur_get_current_key_seq(void) { return 0; }
extern "C" int     nwk_request_channel_change(uint32_t, uint8_t) { return EZB_ERR_NOT_SUPPORTED; }

// ── Questions to devices, as the hub asks them ───────────────────────────
ezb_err_t ezb_zdo_nwk_addr_req(const ezb_zdo_nwk_addr_req_t* r) {
    const uint64_t ieee = r->field.ieee_addr_of_interest.u64;
    return ask(0x00, Out{}.u64(ieee).u8(r->field.request_type).u8(r->field.start_index), ieee, [cb = r->cb, ctx = r->user_ctx](ezb_err_t e, In& in) {
        ezb_zdp_address_rsp_field_t p{};
        p.status = in.u8();
        p.ieee_addr_remote_dev.u64 = in.u64();
        p.nwk_addr_remote_dev = in.u16();
        if (!e && in.bad) e = EZB_ERR_PARSE;
        if (!e && p.status == 0) learn(p.nwk_addr_remote_dev, p.ieee_addr_remote_dev.u64);
        const ezb_zdo_nwk_addr_req_result_t res{e, e ? nullptr : &p};
        if (cb) cb(&res, ctx);
    });
}

ezb_err_t ezb_zdo_node_desc_req(const ezb_zdo_node_desc_req_t* r) {
    return ask(0x02, Out{}.u16(r->dst_nwk_addr).u16(r->field.nwk_addr_of_interest), r->dst_nwk_addr, [cb = r->cb, ctx = r->user_ctx](ezb_err_t e, In& in) {
        ezb_zdp_node_desc_rsp_field_t p{};
        p.status = in.u8();
        p.nwk_addr_of_interest = in.u16();
        const bool cut = in.bad;
        p.node_desc.node_flags = in.u16();
        p.node_desc.mac_capability_flags = in.u8();
        p.node_desc.manufacturer_code = in.u16();
        p.node_desc.max_buf_size = in.u8();
        p.node_desc.max_incoming_transfer_size = in.u16();
        p.node_desc.server_mask = in.u16();
        p.node_desc.max_outgoing_transfer_size = in.u16();
        p.node_desc.desc_capability_field = in.u8();
        if (!e && (cut || (p.status == 0 && in.bad))) e = EZB_ERR_PARSE;   // a refusal has no descriptor
        const ezb_zdo_node_desc_req_result_t res{e, e ? nullptr : &p};
        if (cb) cb(&res, ctx);
    });
}

ezb_err_t ezb_zdo_active_ep_req(const ezb_zdo_active_ep_req_t* r) {
    return ask(0x05, Out{}.u16(r->dst_nwk_addr).u16(r->field.nwk_addr_of_interest), r->dst_nwk_addr, [cb = r->cb, ctx = r->user_ctx](ezb_err_t e, In& in) {
        ezb_zdp_active_ep_rsp_field_t p{};
        p.status = in.u8();
        p.nwk_addr_of_interest = in.u16();
        if (p.status == 0) p.active_ep_count = in.u8();
        p.active_ep_list = const_cast<uint8_t*>(in.bytes(p.active_ep_count));
        if (!e && in.bad) e = EZB_ERR_PARSE;
        const ezb_zdo_active_ep_req_result_t res{e, e ? nullptr : &p};
        if (cb) cb(&res, ctx);
    });
}

ezb_err_t ezb_zdo_simple_desc_req(const ezb_zdo_simple_desc_req_t* r) {
    return ask(0x04, Out{}.u16(r->dst_nwk_addr).u16(r->field.nwk_addr_of_interest).u8(r->field.endpoint), r->dst_nwk_addr, [cb = r->cb, ctx = r->user_ctx](ezb_err_t e, In& in) {
        ezb_zdp_simple_desc_rsp_field_t p{};
        std::vector<uint16_t> clusters;
        p.status = in.u8();
        p.nwk_addr_of_interest = in.u16();
        p.length = in.u8();
        if (p.status == 0) {
            p.desc.ep_id = in.u8();
            p.desc.app_profile_id = in.u16();
            p.desc.app_device_id = in.u16();
            p.desc.app_device_version = in.u8() & 0x0F;
            for (uint8_t n = p.desc.app_input_cluster_count = in.u8(); n && !in.bad; n--) clusters.push_back(in.u16());
            for (uint8_t n = p.desc.app_output_cluster_count = in.u8(); n && !in.bad; n--) clusters.push_back(in.u16());
        }
        p.desc.app_cluster_list = clusters.data();
        if (!e && in.bad) e = EZB_ERR_PARSE;
        const ezb_zdo_simple_desc_req_result_t res{e, e ? nullptr : &p};
        if (cb) cb(&res, ctx);
    }, r->field.endpoint);
}

static ezb_err_t bind(uint8_t cmd, const ezb_zdo_bind_req_t* r) {
    const auto& b = r->field;
    const uint64_t to = b.dst_addr_mode == EZB_ADDR_MODE_EXT ? b.dst_addr.extended_addr.u64 : b.dst_addr.group_addr.group;
    return ask(cmd, Out{}.u16(r->dst_nwk_addr).u64(b.src_addr.u64).u8(b.src_ep).u16(b.cluster_id).u8(b.dst_addr_mode).u64(to).u8(b.dst_ep), r->dst_nwk_addr,
               [cb = r->cb, ctx = r->user_ctx](ezb_err_t e, In& in) {
        ezb_zdp_bind_rsp_field_t p{in.u8()};
        if (!e && in.bad) e = EZB_ERR_PARSE;
        const ezb_zdp_bind_req_result_t res{e, e ? nullptr : &p};
        if (cb) cb(&res, ctx);
    });
}
ezb_err_t ezb_zdo_bind_req(const ezb_zdo_bind_req_t* r) { return bind(0x21, r); }
ezb_err_t ezb_zdo_unbind_req(const ezb_zdo_unbind_req_t* r) { return bind(0x22, r); }

ezb_err_t ezb_zdo_nwk_mgmt_leave_req(const ezb_zdo_nwk_mgmt_leave_req_t* r) {
    const uint8_t options = (r->field.rejoin ? 1 : 0) | (r->field.remove_children ? 2 : 0);
    return ask(0x34, Out{}.u16(r->dst_nwk_addr).u64(r->field.device_addr.u64).u8(options), r->dst_nwk_addr, [cb = r->cb, ctx = r->user_ctx](ezb_err_t e, In& in) {
        ezb_zdp_nwk_mgmt_leave_rsp_field_t p{in.u8()};
        const ezb_zdo_nwk_mgmt_leave_req_result_t res{e, e ? nullptr : &p};
        if (cb) cb(&res, ctx);
    });
}

ezb_err_t ezb_zdo_nwk_mgmt_lqi_req(const ezb_zdo_nwk_mgmt_lqi_req_t* r) {
    return ask(0x31, Out{}.u16(r->dst_nwk_addr).u8(r->field.start_index), r->dst_nwk_addr, [cb = r->cb, ctx = r->user_ctx](ezb_err_t e, In& in) {
        ezb_zdp_nwk_mgmt_lqi_rsp_field_t p{};
        std::vector<ezb_zdp_nwk_mgmt_lqi_neighbor_table_entry_t> list;
        p.status = in.u8();
        if (!e && in.bad) e = EZB_ERR_PARSE;
        if (p.status == 0) {
            p.neighbor_table_entries = in.u8();
            p.start_index = in.u8();
            for (uint8_t n = in.u8(); n && !in.bad; n--) list.push_back(read_neighbour(in));
            if (!e && in.bad) e = EZB_ERR_PARSE;
        }
        p.neighbor_table_list_count = static_cast<uint8_t>(list.size());
        p.neighbor_table_list = list.data();
        const ezb_zdo_nwk_mgmt_lqi_req_result_t res{e, e ? nullptr : &p};
        if (cb) cb(&res, ctx);
    }, r->field.start_index);
}
