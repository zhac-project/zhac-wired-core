// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "home_modes.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>

#include "device_cmd.h"
#include "device_shadow.h"
#include "esp_log.h"
#include "local_dev.h"
#include "nvs.h"
#include "simple_rules.h"

namespace {

constexpr const char* TAG     = "home_modes";
constexpr size_t      kNvsMax = 3000;   // 16 rows and 1 KB of options

std::mutex                 s_mu;    // s_cfg; never held over a shadow or flash call
std::unique_ptr<HomeModes> s_cfg;   // null: none set up

bool nvs_save(const char* json, size_t len) {
    nvs_handle_t h;
    if (nvs_open(TAG, NVS_READWRITE, &h) != ESP_OK) return false;
    const bool ok = nvs_set_blob(h, "cfg", json, len) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

// Confirmed at once: a rule that writes back what triggered it stops there, and a circle of rules at the hop limit.
void keep(ZclAttribute& a) {
    a.hop = device_cmd_hop();
    if (!device_shadow_keep(kHomeIeee, &a)) ESP_LOGW(TAG, "%s: not kept, too many devices", a.key);
}

DevCmdResult local_cmd(uint64_t, const char* key, const DevCmdValue* v) {
    char num[32];
    const char* text = num;
    switch (v->kind) {
    case DEVCMD_BOOL:  text = v->b ? "1" : "0"; break;
    case DEVCMD_INT:   std::snprintf(num, sizeof(num), "%lld", static_cast<long long>(v->i)); break;
    case DEVCMD_FLOAT: std::snprintf(num, sizeof(num), "%.17g", v->f); break;   // all of it: 2.5 is refused, not rounded
    case DEVCMD_STR:   text = v->s ? v->s : ""; break;
    }
    ZclAttribute a{};
    bool soon;
    {
        std::lock_guard<std::mutex> l(s_mu);
        const HomeMode* m = s_cfg ? home_modes_find(*s_cfg, key) : nullptr;
        if (!m) return DEVCMD_NO_CONVERTER;
        if (!home_mode_value(*s_cfg, *m, text, &a)) return DEVCMD_BAD_VALUE;
        soon = m->type != HomeMode::NUMBER;   // a number may follow a sensor: with the other states, not a flash write each
    }
    keep(a);
    if (soon) device_shadow_persist_soon(kHomeIeee);   // a power cut right after "away" must not bring "home" back
    return DEVCMD_OK;
}

size_t local_exposes(uint64_t, char* buf, size_t cap) {
    JsonDocument doc;
    JsonArray list = doc.to<JsonArray>();
    {
        std::lock_guard<std::mutex> l(s_mu);
        for (uint8_t i = 0; s_cfg && i < s_cfg->count; i++) {
            const HomeMode& m = s_cfg->mode[i];
            JsonObject o = list.add<JsonObject>();
            o["name"] = static_cast<const char*>(m.name);   // copied: a char[N] is kept by pointer, and a save frees it
            o["type"] = m.type == HomeMode::LIST ? "enum" : m.type == HomeMode::SWITCH ? "binary" : "numeric";
            o["access"] = 7;
            if (m.type == HomeMode::NUMBER) { o["value_min"] = m.min; o["value_max"] = m.max; o["value_step"] = 1; }
            if (m.type == HomeMode::LIST) {
                JsonArray values = o["values"].to<JsonArray>();
                for (uint8_t k = 0; k < m.n_options; k++) values.add(home_mode_option(*s_cfg, m, k));
            }
        }
    }
    return measureJson(doc) < cap ? serializeJson(doc, buf, cap) : 0;
}

void reconcile(bool announce) {
    bool want;
    {
        std::lock_guard<std::mutex> l(s_mu);
        want = s_cfg != nullptr;
    }
    local_dev_reconcile(kHomeIeee, "Home", "ZHAC-MODES", want, announce);
}

// Every entry has a value it takes, and nothing else is left on the device.
void settle_values() {
    uint16_t n = 0;
    if (auto* attrs = device_shadow_copy_attrs(kHomeIeee, &n)) {
        for (uint16_t k = 0; k < n; k++) {
            bool gone;
            {
                std::lock_guard<std::mutex> l(s_mu);
                gone = attrs[k].key[0] != '_' && !(s_cfg && home_modes_find(*s_cfg, attrs[k].key));   // _...: the shadow's own
            }
            if (gone) device_shadow_remove_attr(kHomeIeee, attrs[k].key);
        }
        std::free(attrs);
    }
    for (uint8_t i = 0; i < kHomeModesMax; i++) {
        char name[kHomeWordMax];
        {
            std::lock_guard<std::mutex> l(s_mu);
            if (!s_cfg || i >= s_cfg->count) break;
            std::memcpy(name, s_cfg->mode[i].name, sizeof(name));
        }
        ShadowAttr now{};
        const bool known = device_shadow_get_attr(kHomeIeee, name, &now);
        ZclAttribute a{};
        {
            std::lock_guard<std::mutex> l(s_mu);
            const HomeMode* m = s_cfg ? home_modes_find(*s_cfg, name) : nullptr;
            if (!m || (known && home_mode_keeps(*s_cfg, *m, now.val_type, now.int_val, now.str_val))) continue;
            home_mode_first(*s_cfg, *m, &a);
        }
        keep(a);
    }
    device_shadow_persist_soon(kHomeIeee);
}

}  // namespace

void home_modes_early_init() {
    local_dev_register(kHomeIeee, local_cmd, local_exposes);
    nvs_handle_t h;
    if (nvs_open(TAG, NVS_READONLY, &h) != ESP_OK) return;   // never set up
    size_t len = kNvsMax;
    const std::unique_ptr<char[]> json(new (std::nothrow) char[kNvsMax]);
    if (!json || nvs_get_blob(h, "cfg", json.get(), &len) != ESP_OK) len = 0;
    nvs_close(h);
    std::unique_ptr<HomeModes> cfg(new (std::nothrow) HomeModes);
    char err[128] = "";
    if (!len || !cfg) return;
    if (!home_modes_from_json(json.get(), len, cfg.get(), err, sizeof(err))) ESP_LOGE(TAG, "stored modes unreadable (%s)", err);
    else if (cfg->count) s_cfg = std::move(cfg);
}

void home_modes_attach_device() { reconcile(false); }

void home_modes_start() {
    bool any;
    {
        std::lock_guard<std::mutex> l(s_mu);
        any = s_cfg != nullptr;
    }
    if (any) settle_values();
}

bool home_modes_apply(const HomeModes& next, char* err, size_t cap) {
    std::unique_ptr<HomeModes> cfg(next.count ? new (std::nothrow) HomeModes(next) : nullptr);
    if (next.count && !cfg) { std::snprintf(err, cap, "out of memory"); return false; }
    {
        JsonDocument doc;
        home_modes_to_json(next, doc["modes"].to<JsonArray>());
        const size_t len = measureJson(doc);
        const std::unique_ptr<char[]> json(new (std::nothrow) char[len + 1]);
        if (!json || doc.overflowed() || len > kNvsMax || serializeJson(doc, json.get(), len + 1) != len || !nvs_save(json.get(), len)) {
            std::snprintf(err, cap, "could not save the modes");
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> l(s_mu);
        s_cfg.swap(cfg);
    }
    reconcile(true);   // the pages, the cloud and Home Assistant read the device again
    if (next.count) settle_values();
    simple_rules_reload();   // a rule that names the device finds it now
    return true;
}

void home_modes_state(JsonArray rows) {
    {
        std::lock_guard<std::mutex> l(s_mu);
        if (s_cfg) home_modes_to_json(*s_cfg, rows);
    }
    for (JsonObject o : rows) {
        ShadowAttr a{};
        if (!device_shadow_get_attr(kHomeIeee, o["name"], &a)) continue;
        if (a.val_type == VAL_STR) o["value"] = a.str_val;   // copied: a is on the stack
        else if (a.val_type == VAL_BOOL) o["value"] = a.int_val != 0;
        else o["value"] = a.int_val;
    }
}
