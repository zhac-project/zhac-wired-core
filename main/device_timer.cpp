// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Device timers: the glue around dtimer::Core. Spec: extra/docs/superpowers/specs/2026-12-03-device-timers-design.md
// (its plan-time amendments win). One mutex guards the core; nothing that can block (a send, the shadow, NVS, the
// pool) is called under it. The glue's own sends (a fire, on_for's ON) carry a per-task mark, so the pre-hook they
// pass through again does not count them as another client's write.
#include "device_timer.h"

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <strings.h>

#include "esp_attr.h"        // EXT_RAM_BSS_ATTR
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "alarm.h"        // alarm_command_seen
#include "device_cmd.h"
#include "device_shadow.h"
#include "device_timer_core.h"
#include "esp_zigbee_backend.h"
#include "event_bus.h"
#include "sys_state.h"
#include "ha_bridge.h"   // ha_battery_powered
#include "zap_common.h"
#include "zhc_adapter.h"
#include "zigbee_pool.h"

namespace {

constexpr char TAG[] = "dtimer";
constexpr char kNs[] = "dev_timer", kKey[] = "slots";

EXT_RAM_BSS_ATTR dtimer::Core s_core;                         // ~4.3 KB: static (PSRAM), never on a stack
uint8_t           s_blob[2 + dtimer::Core::kSlots * 42];      // the NVS image (core blob: 2 + 42 B per slot)
SemaphoreHandle_t s_mu = nullptr;
bool              s_save_failed = false;                      // the task's: the last NVS write failed
uint32_t          s_save_wait = 0;                            // the task's: passes since that failure
bool              s_force_idle = false;                       // the task's: the next sync is the first after restore()
TaskHandle_t      s_task = nullptr;
// R02: an "on for" hook's save. Under s_mu: the last save a hook asked for, the last the task did, how that went.
uint32_t          s_save_asked = 0, s_save_done = 0;
bool              s_save_ok = false;
thread_local bool t_own = false;                              // this task is sending the glue's own command

struct Lock {
    Lock() { xSemaphoreTake(s_mu, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(s_mu); }
};
struct Own {   // around the glue's own device_cmd_set_attr (ruling R13)
    Own() { t_own = true; }
    ~Own() { t_own = false; }
};

dtimer::Clock now() {
    return {static_cast<uint32_t>(esp_timer_get_time() / 1000000), esp_zigbee_backend_wall_clock_s()};
}

// 1 on, 0 off, -1 neither (a toggle, a level, a fraction).
int on_off(const DevCmdValue& v) {
    switch (v.kind) {
        case DEVCMD_BOOL: return v.b;
        case DEVCMD_INT: return v.i == 0 ? 0 : v.i == 1 ? 1 : -1;
        case DEVCMD_STR: return !strcasecmp(v.s, "on") ? 1 : !strcasecmp(v.s, "off") ? 0 : -1;
        default: return -1;
    }
}
// The same for a shadow value or a report; str_val need not be terminated.
int on_off(uint8_t val_type, int32_t int_val, const char* str_val) {
    if (val_type == VAL_BOOL || val_type == VAL_INT) return int_val == 0 ? 0 : int_val == 1 ? 1 : -1;
    if (val_type != VAL_STR) return -1;
    return !strncasecmp(str_val, "on", 3) ? 1 : !strncasecmp(str_val, "off", 4) ? 0 : -1;
}

bool gang_key(const char* key) { return !std::strncmp(key, "state", 5) && (key[5] == '\0' || key[5] == '_'); }

bool present(uint64_t ieee) {   // in the pool and not removed
    zigbee_pool_lock();
    const ZapDevice* d = pool_find_by_ieee(ieee);
    const bool ok = d && !zap_dev_is_removed(d);
    zigbee_pool_unlock();
    return ok;
}

bool eligible(uint64_t ieee, const char* gang) {
    auto* g = static_cast<char(*)[ATTR_KEY_MAX]>(heap_caps_malloc(kDeviceTimerMaxGangs * ATTR_KEY_MAX, MALLOC_CAP_SPIRAM));
    if (!g) return false;
    const size_t n = device_timer_gangs(ieee, g, kDeviceTimerMaxGangs);
    bool ok = false;
    for (size_t i = 0; i < n && !ok; i++) ok = !std::strcmp(g[i], gang);
    heap_caps_free(g);
    return ok;
}

// device_cmd's pre-hook: runs on the caller's task, no lock held.
// Has the task save the timers now and waits for it, 2 s at most (R02). False: not saved, or not in time.
bool saved_now() {
    uint32_t want;
    {
        Lock l;
        want = ++s_save_asked;
    }
    if (!s_task) return false;
    xTaskNotifyGive(s_task);
    for (int i = 0;; i++) {
        {
            Lock l;
            if (static_cast<int32_t>(s_save_done - want) >= 0) return s_save_ok;
        }
        if (i == 200) return false;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

bool pre_hook(uint64_t ieee, uint8_t ep, const char* key, const DevCmdValue* v, DevCmdResult* out) {
    alarm_command_seen(ieee, key, *v);   // the hook has one slot: the alarm hears of every command from here
    if (t_own) return false;   // the glue's own ON or OFF: send it as it is
    dtimer::Gang g{ieee, {}};
    dtimer::Kind kind;
    if (!dtimer::parse_write_key(key, &kind, g.key)) {
        // Another client's write. With an explicit endpoint (a group's fan-out) it never cancels (R6). Without a slot
        // for the gang the core does nothing, and a slot means the gang was eligible when it was set (M3.2).
        if (ep != 0) return false;
        if (!gang_key(key) || std::strlen(key) >= ATTR_KEY_MAX) return false;
        const int on = on_off(*v);
        if (on < 0) return false;
        std::memcpy(g.key, key, std::strlen(key) + 1);
        Lock l;
        s_core.on_other_write(g, on, now());
        return false;
    }
    uint32_t minutes, w;
    const bool valid = dtimer::minutes_from(*v, &minutes);
    bool cancel = false;   // M5.2: a cancel of a pending timer skips the gang check, which can fail on a heap miss
    if (valid && minutes == 0) {
        Lock l;
        cancel = s_core.when(g, dtimer::Act::On, &w) || s_core.when(g, dtimer::Act::Off, &w);
    }
    if (!cancel && !eligible(ieee, g.key)) { *out = DEVCMD_NO_CONVERTER; return true; }
    if (!valid) { *out = DEVCMD_BAD_VALUE; return true; }
    ShadowAttr a;
    const bool cur_on = device_shadow_get_attr(ieee, g.key, &a) && on_off(a.val_type, a.int_val, a.str_val) == 1;
    dtimer::Err e;
    {
        Lock l;
        e = s_core.set(g, kind, minutes, now(), cur_on);
    }
    switch (e) {
        case dtimer::Err::Range: *out = DEVCMD_BAD_VALUE; return true;
        case dtimer::Err::Order: *out = DEVCMD_TIMER_ORDER; return true;
        case dtimer::Err::Full:  *out = DEVCMD_TIMER_FULL; return true;
        case dtimer::Err::Ok:    break;
    }
    *out = DEVCMD_OK;
    if (kind == dtimer::Kind::OnFor && minutes > 0) {   // on now; the core holds the off
        // R02 (review 2026-12-16): the off is in flash before the on goes out, or a restart in between leaves the
        // device on with no timer. The task writes NVS (this caller's stack can be in PSRAM): 2 s at most.
        if (!saved_now()) {
            Lock l;
            s_core.set(g, dtimer::Kind::OnFor, 0, now(), cur_on);   // the timer goes: nothing was sent
            *out = DEVCMD_NOT_SAVED;
            return true;
        }
        Own own;
        const DevCmdValue on = device_cmd_bool(true);
        *out = device_cmd_set_attr(ieee, 0, g.key, &on);
    }
    return true;
}

// A device-reported state (ZCL_ATTR), on the event pump. The hub's own echoes come as SHADOW_OPTIMISTIC, not here.
bool attr_filter(const Event& e) { return gang_key(reinterpret_cast<const ZclAttrEvent*>(e.data)->key); }
void on_attr(const Event& e) {
    const auto& z = *reinterpret_cast<const ZclAttrEvent*>(e.data);
    const int on = on_off(z.val_type, z.int_val, z.str_val);
    if (on < 0) return;
    dtimer::Gang g{z.ieee, {}};
    std::memcpy(g.key, z.key, ATTR_KEY_MAX - 1);
    Lock l;
    s_core.on_report(g, on, now());
}
// R19: a leave -- a user's soft remove, or a device leaving to rejoin at once -- drops its Ons only. Its Offs stay
// and fire: an OFF to a device that left for good ends with NOT_FOUND or the resend cap.
void on_leave(const Event& e) {
    uint64_t ieee;
    std::memcpy(&ieee, e.data, sizeof(ieee));
    Lock l;
    s_core.forget_ons(ieee);
}

bool nvs_put(const void* data, size_t len) {
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = nvs_set_blob(h, kKey, data, len);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

size_t nvs_get(void* data, size_t cap) {
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READONLY, &h) != ESP_OK) return 0;
    size_t len = cap;
    const esp_err_t e = nvs_get_blob(h, kKey, data, &len);
    nvs_close(h);
    return e == ESP_OK ? len : 0;
}

void fire(const dtimer::Out& o) {
    const bool on = o.act == dtimer::Act::On;
    const DevCmdValue v = device_cmd_bool(on);
    DevCmdResult r;
    {
        Own own;
        r = device_cmd_set_attr(o.gang.ieee, 0, o.gang.key, &v);
    }
    ESP_LOGI(TAG, "0x%016" PRIX64 " %s %s: %s", o.gang.ieee, o.gang.key, on ? "ON" : "OFF", device_cmd_result_str(r));
    if (o.last) ESP_LOGW(TAG, "0x%016" PRIX64 " %s: no confirming report after 5 min, giving up", o.gang.ieee, o.gang.key);
    // A device gone from the pool is the only failure that lasts. NO_CONVERTER also means the radio refused the
    // frame (zhac_adapter_send_message), so that one keeps its resends.
    if (r == DEVCMD_NOT_FOUND) {
        Lock l;
        s_core.on_send_failed_permanent(o.gang, o.act);
    }
}

// on_at* / off_at*: the clock time while pending ("unknown" before the clock is set); "" then removed when idle.
// force_idle: also "" for a key the shadow lacks -- the first sync after the boot restore (N1): the shadow starts
// empty, but MQTT (retained), Home Assistant and the cloud still show the last boot's value.
void publish(const dtimer::Gang& g, bool force_idle) {
    for (const dtimer::Act a : {dtimer::Act::On, dtimer::Act::Off}) {
        char key[ATTR_KEY_MAX];
        dtimer::read_key(a == dtimer::Act::On ? "on_at" : "off_at", g.key, key);
        uint32_t wall = 0;
        bool pending;
        {
            Lock l;
            pending = s_core.when(g, a, &wall);
        }
        ShadowAttr cur;
        if (pending) {
            char iso[21] = "unknown";
            if (wall) dtimer::fmt_iso_utc(wall, iso);
            device_shadow_update_optimistic_str(g.ieee, key, iso);
        } else if (force_idle || device_shadow_get_attr(g.ieee, key, &cur)) {
            // "" first: MQTT and Home Assistant are not told of a removal (attr.removed: the hub page and the cloud).
            device_shadow_update_optimistic_str(g.ieee, key, "");
            device_shadow_remove_attr(g.ieee, key);
        }
    }
}

// Back after a leave: nothing was written while it was removed (M1.3), so its on_at* / off_at* are stale. The task
// shows them again (a dropped On: "" then removed); it stays the one writer (N5.1).
void on_join(const Event& e) {
    uint64_t ieee;
    std::memcpy(&ieee, e.data, sizeof(ieee));
    auto* gangs = static_cast<char(*)[ATTR_KEY_MAX]>(heap_caps_malloc(kDeviceTimerMaxGangs * ATTR_KEY_MAX, MALLOC_CAP_SPIRAM));
    if (!gangs) return;
    const size_t n = device_timer_gangs(ieee, gangs, kDeviceTimerMaxGangs);
    {
        Lock l;
        for (size_t i = 0; i < n; i++) {
            dtimer::Gang g{ieee, {}};
            std::memcpy(g.key, gangs[i], ATTR_KEY_MAX);
            s_core.touch(g);
        }
    }
    heap_caps_free(gangs);
}

// What changed, then NVS. It fires nothing, so it also runs while the boot restore waits (I1): restore()'s order
// pass needs nothing to have fired before it.
void sync() {
    dtimer::Gang changed[8];
    size_t n;
    do {
        {
            Lock l;
            n = s_core.take_changed(changed, 8);
        }
        for (size_t i = 0; i < n; i++) {
            const dtimer::Gang& g = changed[i];
            if (!present(g.ieee)) continue;   // M1.3: never write into a removed device's shadow
            publish(g, s_force_idle);
        }
    } while (n == 8);
    s_force_idle = false;

    // M5.4: a failed write -- or an image too small, save() 0 -- is logged once and tried again every 60 passes:
    // with NVS full each try can write and erase blob chunks.
    // A hook waiting for this save (R02) has it now, whatever the minute's wait says.
    size_t len = 0;
    bool due;
    uint32_t asked;
    {
        Lock l;
        const bool dirty = s_core.take_dirty();
        asked = s_save_asked;
        due = asked != s_save_done || (s_save_failed ? ++s_save_wait >= 60 : dirty);
        if (due) len = s_core.save(s_blob, sizeof(s_blob));
    }
    if (!due) return;
    const bool ok = len && nvs_put(s_blob, len);
    if (!ok && !s_save_failed) ESP_LOGW(TAG, "NVS write failed: trying again every minute");
    s_save_failed = !ok;
    s_save_wait = 0;
    Lock l;
    s_save_done = asked;
    s_save_ok = ok;
}

// One second of the task: due fires, then sync().
void pass() {
    dtimer::Out out[8];
    size_t n;
    do {
        {
            Lock l;
            n = s_core.tick(now(), out, 8);
        }
        for (size_t i = 0; i < n; i++) fire(out[i]);
    } while (n == 8);
    sync();
}

// One second, or less when a hook asks for a save (R02).
void wait() { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)); }

// The stack first (the sends need it), then SNTP, 2 minutes in all; then the boot table with what is known. Timers set
// on this boot fire meanwhile (R10, review 2026-12-16): tick() leaves the stored ones to restore().
void restore_when_ready() {
    const uint32_t t0 = now().mono_s;
    while (!esp_zigbee_backend_network_up() && now().mono_s - t0 < 60) { wait(); pass(); }
    while (!esp_zigbee_backend_wall_clock_s() && now().mono_s - t0 < 120) { wait(); pass(); }
    const dtimer::Clock c = now();
    if (!c.wall_s) ESP_LOGW(TAG, "clock not set: stored offs go now, stored ons are dropped");
    Lock l;
    s_core.restore(c);
    s_force_idle = true;
}

void task(void*) {
    restore_when_ready();
    for (;;) {
        wait();
        pass();
    }
}

}  // namespace

void device_timer_init() {
    s_mu = xSemaphoreCreateMutex();
    const size_t n = nvs_get(s_blob, sizeof(s_blob));
    if (n && !s_core.load(s_blob, n)) ESP_LOGW(TAG, "stored timers unreadable: dropped");
    device_cmd_set_pre_hook(pre_hook);
    // The task starts with the hook: an "on for" has it save first (R02), and httpd, MQTT, the cloud link and Lua
    // start before device_timer_start (final review #3). It waits for the stack before it restores anything.
    // Internal RAM (xTaskCreate): it writes NVS, so its stack cannot sit in PSRAM.
    if (xTaskCreate(task, "dtimer", 8192, nullptr, 3, &s_task) != pdPASS) {
        // N2: nothing would fire; the timer keys now answer "no zhc converter". The alarm still hears of every command.
        device_cmd_set_pre_hook([](uint64_t ieee, uint8_t, const char* key, const DevCmdValue* v, DevCmdResult*) {
            alarm_command_seen(ieee, key, *v);
            return false;
        });
        ESP_LOGE(TAG, "task not started: timers off");
        sys_note_start_failure("device timers: task not started");
    }
}

void device_timer_start() {
    // ZCL_ATTR keeps the default depth: a lost state report costs a cancel or a confirm. Leaves are rare (M5.8).
    // Each one is tried, a refused one does not skip the rest; a refusal is noted for status and the health check (R13).
    const bool attr  = event_bus_subscribe(EventType::ZCL_ATTR, on_attr, attr_filter) != EVENT_SUB_INVALID;
    const bool leave = event_bus_subscribe(EventType::DEVICE_LEAVE, on_leave, nullptr, 4) != EVENT_SUB_INVALID;
    const bool join  = event_bus_subscribe(EventType::DEVICE_JOIN, on_join, nullptr, 4) != EVENT_SUB_INVALID;
    if (!attr || !leave || !join) {
        ESP_LOGE(TAG, "not subscribed:%s%s%s not watched", attr ? "" : " reports", leave ? "" : " leaves",
                 join ? "" : " rejoins");
        sys_note_start_failure("device timers: an event subscription was refused");
    }
}

// Through the task, like an "on for": it is the only writer of s_blob and of the NVS image (final review #4).
void device_timer_flush_now() {
    if (s_mu && !saved_now()) ESP_LOGW(TAG, "restart: timers not saved");
}

void device_timer_forget(uint64_t ieee) {
    Lock l;
    s_core.forget(ieee);
}

size_t device_timer_gangs(uint64_t ieee, char (*out)[ATTR_KEY_MAX], size_t max, bool* whole) {
    if (whole) *whole = true;
    char model[sizeof(ZapDevice::model_id)], manu[sizeof(ZapDevice::manufacturer_name)];
    zigbee_pool_lock();
    const ZapDevice* d = pool_find_by_ieee(ieee);
    const bool ok = d && !zap_dev_is_removed(d) && d->protocol != PROTO_LOCAL && !ha_battery_powered(d->power_source);
    if (ok) {
        std::snprintf(model, sizeof(model), "%s", d->model_id);
        std::snprintf(manu, sizeof(manu), "%s", d->manufacturer_name);
    }
    zigbee_pool_unlock();
    if (!ok) return 0;
    const size_t n = zhac_adapter_onoff_gangs(ieee, model, manu, out, max);
    if (n == ZHAC_ADAPTER_NO_MEMORY) {   // no gangs this time, and the caller may know why (C8 review R5)
        if (whole) *whole = false;
        return 0;
    }
    // M1.4: a gang whose longest key (off_at_<label>, one longer than the gang) would not fit the timer store's
    // keys (dtimer::kTimerKeyMax, as before the z2m-parity widening) is none.
    size_t k = 0;
    for (size_t i = 0; i < n; i++)
        if (std::strlen(out[i]) + 1 < dtimer::kTimerKeyMax) std::memmove(out[k++], out[i], ATTR_KEY_MAX);
    return k;
}
