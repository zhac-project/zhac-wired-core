// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "local_dev.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include "device_shadow.h"
#include "esp_log.h"
#include "event_bus.h"
#include "zap_store.h"
#include "zigbee_pool.h"

namespace {

constexpr const char* TAG = "local_dev";

struct LocalDev {
    uint64_t              ieee;
    device_cmd_local_fn   cmd;
    zhac_local_exposes_fn exposes;
};
LocalDev s_devs[4];   // Hub I/O, Alarm, Hub Sound, Home
uint8_t  s_n = 0;

const LocalDev* find(uint64_t ieee) {
    for (uint8_t i = 0; i < s_n; i++) if (s_devs[i].ieee == ieee) return &s_devs[i];
    return nullptr;
}

DevCmdResult route_cmd(uint64_t ieee, const char* key, const DevCmdValue* v) {
    const LocalDev* d = find(ieee);
    return d ? d->cmd(ieee, key, v) : DEVCMD_NOT_FOUND;
}

size_t route_exposes(uint64_t ieee, char* buf, size_t cap) {
    const LocalDev* d = find(ieee);
    return d ? d->exposes(ieee, buf, cap) : 0;
}

}  // namespace

void local_dev_register(uint64_t ieee, device_cmd_local_fn cmd, zhac_local_exposes_fn exposes) {
    if (s_n >= sizeof(s_devs) / sizeof(s_devs[0]) || find(ieee)) return;
    s_devs[s_n++] = {ieee, cmd, exposes};
    device_cmd_set_local_handler(route_cmd);
    zhac_adapter_set_local_exposes_fn(route_exposes);
}

bool local_dev_is(uint64_t ieee) { return find(ieee) != nullptr; }

void local_dev_reconcile(uint64_t ieee, const char* name, const char* model, bool want, bool announce) {
    // Static: app_main's stack is tight, and nobody else is here at the same time (g_edit_mutex).
    static ZapDevice snap, before;
    snap = ZapDevice{};
    bool save = false, removed = false;
    zigbee_pool_lock();
    ZapDevice* d = pool_find_by_ieee(ieee);
    if (want) {
        bool added = false;
        if (!d && (d = pool_add()) != nullptr) {
            d->ieee_addr = ieee;
            std::snprintf(d->friendly_name, sizeof(d->friendly_name), "%s", name);
            added = true;
        }
        if (d) {
            // What the hub expects of it, also over an older or soft-removed record.
            before = *d;
            d->protocol        = PROTO_LOCAL;
            d->nwk_addr        = 0xFFFE;   // "no network address"
            d->device_type     = 1;        // mains powered, always there
            d->power_source    = 1;
            d->flags          &= static_cast<uint8_t>(~(ZAP_DEV_REMOVED | ZAP_DEV_FIX_BINDS | ZAP_DEV_FIX_CIE));
            d->interview_state = static_cast<uint8_t>(InterviewState::IDENTITY_READY);
            d->support_state   = static_cast<uint8_t>(SupportState::MATCHED);
            d->configure_state = static_cast<uint8_t>(ConfigureState::DONE);
            std::snprintf(d->model_id, sizeof(d->model_id), "%s", model);
            std::snprintf(d->manufacturer_name, sizeof(d->manufacturer_name), "ZHAC");
            const time_t now = time(nullptr);
            if (now > 1577836800) d->last_seen = static_cast<uint32_t>(now);
            save = added || std::memcmp(before.model_id, d->model_id, sizeof(d->model_id)) != 0 ||
                   before.protocol != d->protocol || before.flags != d->flags ||
                   before.support_state != d->support_state || before.interview_state != d->interview_state ||
                   before.configure_state != d->configure_state;
            snap = *d;
        }
    } else if (d && announce) {
        // Only a save that empties the setup removes it. At boot an empty setup may be
        // a stored one this build refused: the record (and its name) stays for the owner.
        pool_remove(static_cast<uint16_t>(d - pool_all()));
        removed = true;
    }
    zigbee_pool_unlock();
    if (want && !snap.ieee_addr) ESP_LOGE(TAG, "device pool full: the %s device is not shown", name);
    if (save && !zap_store_save_device(&snap)) ESP_LOGW(TAG, "%s device not saved", name);
    if (removed) {
        zap_store_delete_device(ieee);
        device_shadow_remove(ieee);
    }
    if (announce && (snap.ieee_addr || removed)) {
        Event ev{};
        ev.type = snap.ieee_addr ? EventType::DEVICE_JOIN : EventType::DEVICE_LEAVE;
        std::memcpy(ev.data, &ieee, sizeof(ieee));
        event_bus_publish(ev);
    }
}

void local_dev_seen(uint64_t ieee) {
    const time_t now = time(nullptr);
    if (now <= 1577836800) return;
    zigbee_pool_lock();
    if (ZapDevice* d = pool_find_by_ieee(ieee)) d->last_seen = static_cast<uint32_t>(now);
    zigbee_pool_unlock();
}
