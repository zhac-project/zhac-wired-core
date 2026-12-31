// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_net_change.cpp -- a new network key or another channel for the running network, and how loud the channels are
// (steps: esp_zb_net_change.h).
//
// THE KEY passes through here: it is never logged, and every copy is wiped once it is used.
#include "esp_zb_net_change.h"

#include <atomic>
#include <cstring>

#include "esp_log.h"
#include "esp_zb_lock.h"
#include "esp_zigbee_backend.h"
#include "ezbee/nwk.h"
#include "ezbee/secur.h"
#include "ezbee/zdo/zdo_nwk_mgmt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "zb_import_stage.h"   // zbstage::wipe
#include "zhac_task.h"

// Not in esp-zigbee-lib 2.1.0's headers, though its libraries export both; a version without them fails to link.
// The first is the number of the key in use (ezb_secur_get_network_key gives the key alone). The second is what the
// stack runs on a channel request from the air: 0 = it moves in 9 s, else it refused, known before a device is told.
extern "C" {
uint8_t nwk_secur_get_current_key_seq(void);
int     nwk_request_channel_change(uint32_t channel_mask, uint8_t update_id);
}

static const char* TAG = "zb_change";

namespace {

constexpr char     kNs[]     = "zb_coord";     // esp_zigbee_backend.cpp kPinNs
constexpr char     kRecKey[] = "key_change";   // zbnet::KeyRecord while a change runs
constexpr char     kChanKey[] = "chan_change"; // the channel the network is moving to
constexpr char     kNewKey[] = "key_new";      // 1 = made with hub_random.cpp in the firmware
constexpr uint32_t kStack    = 6144;

std::atomic<bool>        s_busy{false};
std::atomic<bool>        s_key_new{false};
std::atomic<const char*> s_what{nullptr};      // "key" / "channel": the last one since the start
std::atomic<const char*> s_error{nullptr};
std::atomic<bool>        s_scanned{false};     // a scan has begun since the start
std::atomic<const char*> s_scan_error{nullptr};
TaskHandle_t             s_task = nullptr;
enum class Job : uint8_t { KEY, CHANNEL, SCAN };
std::atomic<Job>         s_job{Job::KEY};
uint8_t                  s_channel = 0;
uint8_t                  s_key[16];
int8_t                   s_noise[16];          // of the last scan, read once it is "done"
uint8_t                  s_best = 0;
std::atomic<bool>        s_listening{false};
std::atomic<int>         s_heard{zbnet::kNoValue};

bool nvs_write(esp_err_t (*op)(nvs_handle_t, const void*), const void* arg) {
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = op(h, arg);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

bool record_save(const zbnet::KeyRecord& r) {
    return nvs_write([](nvs_handle_t h, const void* p) { return nvs_set_blob(h, kRecKey, p, sizeof(zbnet::KeyRecord)); }, &r);
}

bool record_load(zbnet::KeyRecord& r) {
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = sizeof r;
    const bool found = nvs_get_blob(h, kRecKey, &r, &len) == ESP_OK && len == sizeof r;
    nvs_close(h);
    return found;
}

void drop(const char* key) {
    nvs_write([](nvs_handle_t h, const void* k) { return nvs_erase_key(h, static_cast<const char*>(k)); }, key);
}

bool switch_self(const uint8_t* key, uint8_t seq) {
    zb_lock::Guard g;
    return g && ezb_secur_switch_network_key(key, seq) == EZB_ERR_NONE && nwk_secur_get_current_key_seq() == seq;
}

struct StackOps {
    uint8_t update_id = 0;

    bool save(const zbnet::KeyRecord& r) { return record_save(r); }
    bool load(zbnet::KeyRecord& r) { return record_load(r); }
    void drop() { ::drop(kRecKey); }
    bool save_channel(uint8_t c) {
        return nvs_write([](nvs_handle_t h, const void* p) { return nvs_set_u8(h, kChanKey, *static_cast<const uint8_t*>(p)); }, &c);
    }
    void drop_channel() { ::drop(kChanKey); }
    void wait_ms(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

    bool send_key(const uint8_t* key, uint8_t seq) {
        zb_lock::Guard g;
        return g && ezb_secur_broadcast_network_key(key, seq) == EZB_ERR_NONE;
    }
    bool send_switch(uint8_t seq) {
        zb_lock::Guard g;
        return g && ezb_secur_broadcast_switch_network_key(seq) == EZB_ERR_NONE;
    }
    bool switch_self(const uint8_t* key, uint8_t seq) {
        for (int i = 0; i < 5; i++) {   // the devices have switched: the lock being busy once is no reason to stay behind
            if (::switch_self(key, seq)) return true;
            wait_ms(1000);
        }
        return false;
    }

    uint8_t channel() {
        zb_lock::Guard g;
        return g ? ezb_nwk_get_current_channel() : 0;
    }
    bool move_self(uint8_t channel) {
        zb_lock::Guard g;
        if (!g) return false;
        update_id = static_cast<uint8_t>(ezb_nwk_get_update_id() + 1);
        return nwk_request_channel_change(1u << channel, update_id) == 0;
    }
    bool move_all(uint8_t channel) {
        ezb_zdo_nwk_mgmt_nwk_update_req_t req{};
        req.dst_nwk_addr = 0xFFFF;             // sleeping devices too, as Zigbee2MQTT sends it
        req.field.scan_channels = 1u << channel;
        req.field.scan_duration = 0xFE;        // "move", not "scan"
        req.field.nwk_update_id = update_id;
        zb_lock::Guard g;
        const int e = g ? static_cast<int>(ezb_zdo_nwk_mgmt_nwk_update_req(&req)) : -1;
        if (e != 0) ESP_LOGW(TAG, "the devices could not be told about channel %u (%d)", (unsigned)channel, e);
        return e == 0;
    }

    // One channel per request: the stack goes back to its own after each, and frames wait only that long.
    int listen(uint8_t channel) {
        static ezb_nwk_scan_req_t req;         // static: whether the stack copies it is not documented
        req = {};
        req.scan_type = EZB_NWK_SCAN_TYPE_ED;
        req.scan_duration = 1;                 // (2^1 + 1) * 15.36 ms
        req.scan_channels = 1u << channel;
        req.ed_scan_cb = [](ezb_nwk_ed_scan_result_t* r, void*) {   // on the stack task; nullptr = the end
            if (r) s_heard.store(r->max_rssi);
            else   s_listening.store(false);
        };
        {
            zb_lock::Guard g;
            if (!g) return zbnet::kNoValue;
            s_heard.store(zbnet::kNoValue);
            s_listening.store(true);
            if (const auto e = ezb_nwk_scan(&req); e != EZB_ERR_NONE) {
                ESP_LOGW(TAG, "channel %u: no scan (%d)", (unsigned)channel, static_cast<int>(e));
                return zbnet::kNoValue;
            }
        }
        for (int i = 0; i < 100 && s_listening.load(); i++) wait_ms(20);
        return s_listening.load() ? zbnet::kNoValue : s_heard.load();
    }
};

void run_job() {
    StackOps ops;
    const char* err;
    if (s_job == Job::SCAN) {
        err = zbnet::scan_noise(ops, s_noise);
        const uint8_t own = ops.channel();
        if (!err) s_best = own ? zbnet::quietest(s_noise, own) : 0;
        s_scan_error.store(err);
        ESP_LOGI(TAG, "scan: %s", err ? err : "done");
        return;
    }
    if (s_job == Job::CHANNEL) {
        err = zbnet::change_channel(ops, s_channel);
    } else {
        uint8_t seq = 0;
        bool ok;
        {
            zb_lock::Guard g;
            ok = static_cast<bool>(g);
            if (ok) seq = nwk_secur_get_current_key_seq();
        }
        err = ok ? zbnet::change_key(ops, s_key, seq) : "not_sent";
        if (!err) esp_zb_net_change_mark_key();
        zbstage::wipe(s_key, sizeof s_key);
    }
    if (err) ESP_LOGE(TAG, "%s: %s", s_what.load(), err);
    else     ESP_LOGW(TAG, "%s: done", s_what.load());
    s_error.store(err);
}

void task_change(void*) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        run_job();
        s_busy.store(false);
    }
}

const char* start(Job job, uint8_t channel, const uint8_t* key) {
    if (!esp_zigbee_backend_network_up()) return "not_ready";
    if (s_busy.exchange(true)) return "busy";
    if (!s_task && zhac_task_create(task_change, "TaskZbChange", kStack, nullptr, 3, &s_task) != pdPASS) {
        s_task = nullptr;
        s_busy.store(false);
        return "oom";
    }
    s_job = job;
    s_channel = channel;
    if (key) memcpy(s_key, key, sizeof s_key);
    if (job == Job::SCAN) {
        s_scan_error.store(nullptr);
        s_scanned.store(true);
    } else {
        s_error.store(nullptr);
        s_what.store(job == Job::KEY ? "key" : "channel");
    }
    xTaskNotifyGive(s_task);
    return nullptr;
}

}  // namespace

const char* esp_zb_change_key(const uint8_t key[16]) { return start(Job::KEY, 0, key); }
const char* esp_zb_change_channel(uint8_t channel) {
    return channel < 11 || channel > 26 ? "bad_channel" : start(Job::CHANNEL, channel, nullptr);
}
const char* esp_zb_scan_noise(void) { return start(Job::SCAN, 0, nullptr); }

ZbNetChange esp_zb_net_change(void) {
    const char* what = s_what.load();
    const char* err = s_error.load();
    return {what, !what ? nullptr : s_busy.load() && s_job != Job::SCAN ? "running" : err ? "failed" : "done", err};
}

ZbNoise esp_zb_noise(void) {
    if (!s_scanned.load()) return {};
    if (s_busy.load() && s_job == Job::SCAN) return {"running", nullptr, nullptr, 0};
    if (const char* err = s_scan_error.load()) return {"failed", err, nullptr, 0};
    return {"done", nullptr, s_noise, s_best};
}

bool esp_zb_net_change_key_running() { return s_busy.load() && s_job == Job::KEY; }

void esp_zb_net_change_forget() {
    drop(kRecKey);
    drop(kChanKey);
}

uint8_t esp_zb_net_change_key_seq() { return nwk_secur_get_current_key_seq(); }

bool esp_zigbee_backend_key_is_new(void) { return s_key_new.load(); }

// shortcut: an imported network counts as new, since only its old hub knows; that hub's own page asks for a new key.
void esp_zb_net_change_mark_key() {
    s_key_new.store(true);
    nvs_write([](nvs_handle_t h, const void*) { return nvs_set_u8(h, kNewKey, 1); }, nullptr);
}

void esp_zb_net_change_resume() {
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READONLY, &h) != ESP_OK) return;
    uint8_t mark = 0, channel = 0;
    s_key_new.store(nvs_get_u8(h, kNewKey, &mark) == ESP_OK && mark == 1);
    if (nvs_get_u8(h, kChanKey, &channel) != ESP_OK) channel = 0;
    nvs_close(h);
    if (channel) {
        ESP_LOGW(TAG, "the restart cut a move to channel %u short -- moving now", (unsigned)channel);
        esp_zb_change_channel(channel);
    }
    zbnet::KeyRecord r;
    if (!record_load(r)) return;
    bool done = true;
    if (zbnet::finish_at_boot(r, nwk_secur_get_current_key_seq())) {
        ezb_secur_broadcast_switch_network_key(r.seq);   // the restart may have come before the first one
        done = switch_self(r.key, r.seq);
        ESP_LOGW(TAG, "new key: %s after the restart", done ? "finished" : "NOT finished, tried again at the next one");
    }
    if (done && r.stage == zbnet::STAGE_SWITCH) esp_zb_net_change_mark_key();
    if (done) drop(kRecKey);
    zbstage::wipe(&r, sizeof r);
}
