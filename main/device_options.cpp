// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "device_options.h"
#include "device_options_key.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

#include "ArduinoJson.h"
#include "device_shadow.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "ota_feed.h"
#include "transition_arg.h"
#include "zap_store.h"
#include "zigbee_pool.h"

static const char* TAG = "device_options";
static const char* kNamespace = "zhac_opt";

static nvs_handle_t s_nvs   = 0;
static bool         s_open  = false;

static nvs_handle_t opts_nvs() {
    if (!s_open) {
        if (nvs_open(kNamespace, NVS_READWRITE, &s_nvs) == ESP_OK) {
            s_open = true;
        } else {
            ESP_LOGW(TAG, "nvs_open(%s) failed — options not persisted", kNamespace);
        }
    }
    return s_open ? s_nvs : 0;
}

// The whole 64-bit address (device_options_key.h, review F19).
static void key_for(uint64_t ieee, char out[16]) { opt_key(ieee, out); }

// In the pool; `active` also wants it not soft-removed. Options exist only for
// such devices (review 2026-10-24 HS-02): every caller -- the web UI, REST,
// the cloud -- passes an address it was given, and an unknown one used to get
// a shadow entry and an NVS record that every boot restored, until the table
// and the 64 KB NVS were full.
static bool in_pool(uint64_t ieee, bool active) {
    if (!ieee) return false;
    zigbee_pool_lock();
    const ZapDevice* d = pool_find_by_ieee(ieee);
    const bool ok = d && !(active && zap_dev_is_removed(d));
    zigbee_pool_unlock();
    return ok;
}

// One stored record: the six options at their top (145 bytes) and the three OTA policy keys (52 more).
static constexpr size_t kBlobCap = 256;

// Option ranges. Out of range is refused, not wrapped: a negative throttle
// used to become 4294967295 ms -- updates suppressed for weeks (review F26).
static constexpr int kMaxSeconds = 65535;
static constexpr int kMaxMs      = 3600 * 1000;   // an hour

static bool in_range(const JsonDocument& doc, const char* key, int max) {
    if (doc[key].isNull()) return true;                     // not part of this call
    if (!doc[key].is<int>()) return false;
    const int v = doc[key].as<int>();
    return v >= 0 && v <= max;
}

// `transition` (light fade, seconds, one decimal): null is "none", absent is not part of the call.
static bool transition_valid(const JsonDocument& doc) {
    uint16_t ds;
    return doc["transition"].isNull() || transition_ds_from_json(doc["transition"], &ds);
}

// The OTA policy keys travel together (ota_policy_core.h): any of them in the call means the call carries a whole,
// valid policy.
static bool ota_policy_valid(const JsonDocument& doc) {
    otapol::Policy p;
    return !otapol::policy_keys_present(doc) || otapol::policy_from_json(doc, &p);
}

// Every option present must be valid before any is applied: a request with
// one bad field must not half-change the device.
static bool opts_valid(const JsonDocument& doc) {
    return transition_valid(doc) &&
           ota_policy_valid(doc) &&
           in_range(doc, "occupancy_timeout", kMaxSeconds) &&
           in_range(doc, "no_occupancy_since", kMaxSeconds) &&
           in_range(doc, "flood_protection", kMaxMs) &&
           in_range(doc, "debounce_ms", kMaxMs) &&
           in_range(doc, "throttle_ms", kMaxMs);
}

// Apply the present option fields to device_shadow. `flood_protection` is
// expressed as a debounce window (per device_shadow's own contract); an
// explicit `debounce_ms` takes precedence if both are present.
static bool apply_opts(uint64_t ieee, const JsonDocument& doc) {
    bool ok = true;
    if (doc["occupancy_timeout"].is<int>()) {
        // Seconds, 0 = never clear occupancy. Out of range is refused rather
        // than wrapped into some other interval.
        const int s = doc["occupancy_timeout"].as<int>();
        ok = s >= 0 && s <= 65535 &&
             device_shadow_set_occupancy_timeout(ieee, static_cast<uint16_t>(s)) && ok;
    }
    if (doc["flood_protection"].is<int>()) {
        ok = device_shadow_set_debounce_ms(
                 ieee, (uint32_t)doc["flood_protection"].as<int>()) && ok;
    }
    if (doc["debounce_ms"].is<int>()) {
        ok = device_shadow_set_debounce_ms(
                 ieee, (uint32_t)doc["debounce_ms"].as<int>()) && ok;
    }
    if (doc["throttle_ms"].is<int>()) {
        ok = device_shadow_set_throttle_ms(
                 ieee, (uint32_t)doc["throttle_ms"].as<int>()) && ok;
    }
    if (doc["no_occupancy_since"].is<int>()) {
        // Seconds of quiet after "no motion", 0 = off. Lives only here: the
        // shadow keeps it in RAM, so this store is what survives a reboot.
        const int s = doc["no_occupancy_since"].as<int>();
        ok = s >= 0 && s <= 65535 &&
             device_shadow_set_no_occupancy_since(ieee, static_cast<uint16_t>(s)) && ok;
    }
    if (doc["transition"].is<JsonVariantConst>()) {   // present, null included: null takes it back to none
        uint16_t ds = ZHAC_TRANSITION_UNSET;
        ok = (doc["transition"].isNull() || transition_ds_from_json(doc["transition"], &ds)) &&
             device_shadow_set_transition_ds(ieee, ds) && ok;
    }
    if (otapol::policy_keys_present(doc)) {   // the scheduler's table (ota_feed): automatic updates inside a window
        otapol::Policy p;
        ok = otapol::policy_from_json(doc, &p) && ota_policy_apply(ieee, p) && ok;
    }
    return ok;
}

bool device_options_set(uint64_t ieee, const char* json, size_t len) {
    if (!in_pool(ieee, /*active=*/true)) {
        ESP_LOGW(TAG, "options for %016llx refused: not a paired device", (unsigned long long)ieee);
        return false;
    }
    JsonDocument doc;
    if (deserializeJson(doc, json, len) || !doc.is<JsonObject>()) {
        ESP_LOGW(TAG, "bad options json");
        return false;
    }
    if (!opts_valid(doc)) {
        ESP_LOGW(TAG, "options out of range -- nothing changed");
        return false;
    }
    const bool applied = apply_opts(ieee, doc);

    // A save that did not reach flash is a failure: the option would be gone
    // after the next reboot.
    bool persisted = false;
    nvs_handle_t h = opts_nvs();
    if (h) {
        char key[16];
        key_for(ieee, key);
        char blob[kBlobCap];   // the longest record, six options at their top and the OTA policy, is 197 bytes
        // Merge into what is stored: the web UI sends one option per call,
        // and the stored object is what device_options_restore_all() applies
        // at boot -- replacing it would forget every other option.
        JsonDocument stored;
        size_t sz = sizeof(blob);
        if (nvs_get_str(h, key, blob, &sz) != ESP_OK ||
            deserializeJson(stored, blob, sz) || !stored.is<JsonObject>()) {
            stored.to<JsonObject>();
        }
        for (JsonPairConst kv : doc.as<JsonObjectConst>()) stored[kv.key()] = kv.value();
        stored.remove("ieee");   // the NVS key names the device
        if (strcmp(doc["ota_policy"] | "", "manual") == 0) {   // manual has no window: the record keeps none
            stored.remove("ota_start");
            stored.remove("ota_end");
        }
        if (doc["transition"].is<JsonVariantConst>()) {   // stored as the tenth it is used as; null = none = no key
            uint16_t ds;
            if (transition_ds_from_json(doc["transition"], &ds)) stored["transition"] = ds / 10.0;
            else stored.remove("transition");
        }
        const size_t n = serializeJson(stored, blob, sizeof(blob));
        if (n > 0 && n < sizeof(blob)) {
            persisted = nvs_set_str(h, key, blob) == ESP_OK && nvs_commit(h) == ESP_OK;
        }
        if (!persisted) ESP_LOGW(TAG, "persist failed for %s", key);
    }
    return applied && persisted;
}

void device_options_forget(uint64_t ieee) {
    ota_policy_apply(ieee, otapol::Policy{});   // back to manual: the scheduler's table lets the device go
    nvs_handle_t h = opts_nvs();
    if (!h) return;
    char key[16];
    key_for(ieee, key);
    if (nvs_erase_key(h, key) == ESP_OK) nvs_commit(h);
}

size_t device_options_get_json(uint64_t ieee, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    nvs_handle_t h = opts_nvs();
    if (!h) return 0;
    char key[16];
    key_for(ieee, key);
    size_t sz = cap;
    if (nvs_get_str(h, key, out, &sz) != ESP_OK) {
        out[0] = '\0';
        return 0;
    }
    return sz > 0 ? sz - 1 : 0;   // nvs_get_str size includes the NUL
}

// Move records saved under the old hex keys (review F19) to the new ones,
// once. The owner is found among the devices in the pool; a key two devices
// shared cannot be told apart and is dropped, as is one of a device that is
// gone (restoring it made up a phantom device).
//
// Runs on app_main, whose stack is 4 KB: every buffer here is on the heap for
// this one boot-time pass (statics held 2.7 KB of internal RAM for good,
// research 2026-11-18 A8), and the function is kept out of line so its frame
// exists only while it runs. With the key list on the stack the first boot
// that had something to move overflowed the main task.
__attribute__((noinline)) static void migrate_old_keys(nvs_handle_t h) {
    constexpr int kMaxOld = 32;
    struct Scratch { char old_keys[kMaxOld][16]; char blob[kBlobCap]; uint64_t known[256]; };
    const std::unique_ptr<Scratch> s(new (std::nothrow) Scratch);
    if (!s) { ESP_LOGW(TAG, "no memory to move old options keys -- next boot tries again"); return; }
    auto& old_keys = s->old_keys;
    auto& blob = s->blob;
    auto& known = s->known;
    int n_old = 0;
    nvs_iterator_t it = nullptr;
    esp_err_t e = nvs_entry_find(NVS_DEFAULT_PART_NAME, kNamespace, NVS_TYPE_STR, &it);
    while (e == ESP_OK && it && n_old < kMaxOld) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        uint64_t unused;
        if (!opt_key_parse(info.key, &unused)) {
            std::snprintf(old_keys[n_old++], sizeof(old_keys[0]), "%.15s", info.key);
        }
        e = nvs_entry_next(&it);
    }
    if (it) nvs_release_iterator(it);
    if (!n_old) return;

    int n_known = 0;
    zigbee_pool_lock();
    const ZapDevice* all = pool_all();
    for (uint16_t i = 0; i < pool_count() && n_known < 256; i++) known[n_known++] = all[i].ieee_addr;
    zigbee_pool_unlock();

    for (int i = 0; i < n_old; i++) {
        uint64_t owner = 0;
        const int found = opt_old_key_owner(old_keys[i], known, n_known, &owner);
        if (found < 0) continue;   // not an old options key: leave it alone
        size_t sz = sizeof(blob);
        if (found == 1 && nvs_get_str(h, old_keys[i], blob, &sz) == ESP_OK) {
            char key[16];
            key_for(owner, key);
            size_t exists = 0;
            const bool kept = nvs_get_str(h, key, nullptr, &exists) == ESP_OK ||   // newer record wins
                              nvs_set_str(h, key, blob) == ESP_OK;
            if (!kept) {
                ESP_LOGW(TAG, "options of %016llx could not be moved -- old key kept", (unsigned long long)owner);
                continue;
            }
            ESP_LOGI(TAG, "options of %016llx moved to key %s", (unsigned long long)owner, key);
        } else {
            ESP_LOGW(TAG, "old options key %s: %s -- dropped", old_keys[i],
                     found == 0 ? "no such device" : found > 1 ? "shared by two devices" : "unreadable");
        }
        nvs_erase_key(h, old_keys[i]);
    }
    nvs_commit(h);
}

void device_options_restore_all() {
    nvs_handle_t h = opts_nvs();
    if (!h) return;
    migrate_old_keys(h);
    // On the heap: this runs on app_main, whose stack has no room for a record's buffer (reference_app_main_stack).
    const std::unique_ptr<char[]> blob(new (std::nothrow) char[kBlobCap]);
    if (!blob) { ESP_LOGW(TAG, "no memory to restore the options -- next boot tries again"); return; }

    // A record of a device not in the pool is never applied: that made up a
    // shadow entry (HS-02). It is dropped only when the pool was restored from
    // a working store (hard-removed, or written for an address that never
    // joined); an empty pool -- a storage error, a radio backend that never
    // started -- says nothing, so then it is kept. A soft-removed device keeps
    // its options for when it rejoins.
    constexpr int kMaxStale = 32;
    static char stale[kMaxStale][16];   // static: one boot-time pass on app_main
    int n_stale = 0;
    zigbee_pool_lock();
    const bool prune = zap_store_is_ready() && pool_count() > 0;
    zigbee_pool_unlock();

    nvs_iterator_t it = nullptr;
    esp_err_t e = nvs_entry_find(NVS_DEFAULT_PART_NAME, kNamespace,
                                 NVS_TYPE_STR, &it);
    uint16_t restored = 0;
    while (e == ESP_OK && it) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        uint64_t ieee = 0;
        if (!opt_key_parse(info.key, &ieee) || !ieee) {
            // not an options key
        } else if (!in_pool(ieee, /*active=*/false)) {
            if (prune && n_stale < kMaxStale)
                std::snprintf(stale[n_stale++], sizeof(stale[0]), "%.15s", info.key);
        } else {
            size_t sz = kBlobCap;
            if (nvs_get_str(h, info.key, blob.get(), &sz) == ESP_OK) {
                JsonDocument doc;
                if (!deserializeJson(doc, blob.get(), sz) && opts_valid(doc)) {
                    apply_opts(ieee, doc);
                    restored++;
                }
            }
        }
        e = nvs_entry_next(&it);
    }
    if (it) nvs_release_iterator(it);
    for (int i = 0; i < n_stale; i++) nvs_erase_key(h, stale[i]);
    if (n_stale) nvs_commit(h);
    ESP_LOGI(TAG, "restored options for %u device(s), dropped %d of unknown devices",
             (unsigned)restored, n_stale);
}
