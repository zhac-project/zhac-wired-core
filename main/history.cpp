// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "history.h"
#include "history_core.h"

#include "event_bus.h"
#include "zap_common.h"
#include "zcl_attribute.h"

#include "esp_attr.h"        // EXT_RAM_BSS_ATTR
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace {

constexpr char TAG[] = "history";

EXT_RAM_BSS_ATTR history::Store s_store;   // 8 KB; the points come one value at a time
SemaphoreHandle_t               s_mtx;

uint32_t uptime_s() { return static_cast<uint32_t>(esp_timer_get_time() / 1000000); }

bool number(const Event& e) {
    const auto& z = *reinterpret_cast<const ZclAttrEvent*>(e.data);
    return (z.val_type == VAL_INT || z.val_type == VAL_FLOAT) && z.key[0] && z.key[0] != '_' && !zcl_attr_key_is_secret(z.key);
}

void on_attr(const Event& e) {
    const auto& z = *reinterpret_cast<const ZclAttrEvent*>(e.data);
    const float v = z.val_type == VAL_FLOAT ? static_cast<float>(z.int_val) / 100.0f : static_cast<float>(z.int_val);   // stored x100
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    const bool ok = s_store.add(z.ieee, z.key, v, uptime_s(), [] {
        return static_cast<history::Series*>(heap_caps_calloc(1, sizeof(history::Series), MALLOC_CAP_SPIRAM));
    });
    xSemaphoreGive(s_mtx);
    static bool told = false;   // the pump's task only
    if (!ok && !told) {
        told = true;
        ESP_LOGW(TAG, "no room for the 24 h of %s: %u values are kept", z.key, static_cast<unsigned>(s_store.n));
    }
}

}  // namespace

void history_start() {
    s_mtx = xSemaphoreCreateMutex();
    if (!s_mtx || event_bus_subscribe(EventType::ZCL_ATTR, on_attr, number, 32) == EVENT_SUB_INVALID ||
        event_bus_subscribe(EventType::SHADOW_OPTIMISTIC, on_attr, number) == EVENT_SUB_INVALID)   // commands to no-report devices
        ESP_LOGE(TAG, "no event subscription: the 24 h charts stay empty");
}

void history_fill(uint64_t ieee, const char* key, JsonObject out) {
    const uint32_t now = uptime_s();
    out["step"]  = history::kStepS;
    out["phase"] = now % history::kStepS;   // how old the newest ten minutes are
    JsonArray keys = out["keys"].to<JsonArray>();
    if (!s_mtx) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    for (uint16_t i = 0; i < s_store.n; i++)
        if (s_store.slot[i].ieee == ieee) keys.add(s_store.slot[i].s->key);
    if (const history::Series* s = key ? s_store.find(ieee, key, now) : nullptr) {
        out["key"] = s->key;
        if (s->has_before) out["before"] = s->before;
        JsonArray points = out["points"].to<JsonArray>();
        for (uint16_t ago = history::kPoints; ago-- > 0;) {
            const history::Point* p = s->at(ago);
            if (!p) continue;
            JsonArray a = points.add<JsonArray>();
            a.add(ago); a.add(p->lo); a.add(p->hi); a.add(p->last);
        }
    }
    xSemaphoreGive(s_mtx);
}

bool history_day(uint64_t ieee, const char* key, float out[144]) {
    static_assert(history::kPoints == 144);
    if (!s_mtx) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    const history::Series* s = s_store.find(ieee, key, uptime_s());
    if (s) history::day(*s, out);
    xSemaphoreGive(s_mtx);
    return s != nullptr;
}
