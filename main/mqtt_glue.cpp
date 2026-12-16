// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// mqtt_glue.cpp — see mqtt_glue.h. The dual-chip S3 does the same work in
// net-core's main.cpp + api_system.cpp; here the device data is local, so the
// Home Assistant callbacks read the pool and shadow directly.
#include "mqtt_glue.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "eth.h"
#include "event_bus.h"
#include "device_shadow.h"
#include "device_cmd_json.h"   // device_cmd_set_json: an object set message (W6-T2)
#include "device_timer.h"
#include "devlist_page.h"      // kDeviceLabelCap
#include "ha_bridge.h"
#include "mqtt_gw.h"
#include "mqtt_gw_cfg.h"
#include "mqtt_payload.h"
#include "psram_json.h"
#include "json_text.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "transition_arg.h"
#include "ws_bridge.h"
#include "zap_common.h"
#include "zcl_attribute.h"   // zcl_attr_key_is_secret
#include "zhc_adapter.h"
#include "zigbee_pool.h"
#include "esp_attr.h"     // EXT_RAM_BSS_ATTR
#include "mqtt_stale.h"   // the devices whose state the broker may lack (review 2026-12-16 R18)

static const char* TAG = "mqtt_glue";

namespace {

EXT_RAM_BSS_ATTR MqttStale<ZAP_MAX_DEVICES> s_stale;   // 1.6 KB, the event pump's only

// ── Home Assistant data source ────────────────────────────────────────────

bool value_json(uint8_t type, int32_t int_val, const char* str_val, char* out, size_t cap) {
    switch (type) {
        case VAL_BOOL:  return snprintf(out, cap, "%d", int_val ? 1 : 0) > 0;
        case VAL_INT:   return snprintf(out, cap, "%ld", (long)int_val) > 0;
        case VAL_FLOAT: return ha::x100_to_json(out, cap, int_val) > 0;   // stored x100
        case VAL_STR: {
            JsonDocument d;
            d.set(str_val);
            const size_t n = serializeJson(d, out, cap);
            return n > 0 && n < cap;
        }
        default: return false;
    }
}

// The shadow's values as members of `obj`, without "_" bookkeeping keys and,
// with `state_only`, without what a retained state must not hold: secrets, the
// momentary action (ha::state_retained) and an event z2m clears at once
// (notificationComplete, ha::state_cleared_after; SLS W6-B fix round 1, I-2).
// A text whole, a long one too (C10; one whose text is gone is left out).
void add_attrs(JsonObject obj, uint64_t ieee, const ShadowAttr* sa, uint16_t n, bool state_only) {
    for (uint16_t j = 0; j < n; j++) {
        if (sa[j].key[0] == '_' ||
            (state_only && (!ha::state_retained(sa[j].key) || ha::state_cleared_after(sa[j].key)))) continue;
        if (sa[j].val_type == VAL_STR) {
            ShadowText t;
            if (device_shadow_text(ieee, sa[j].key, sa[j].str_val, &t)) set_shadow_text(obj[sa[j].key], t);
            continue;
        }
        char v[32];                                    // a number: "-21474836.48" at most
        if (value_json(sa[j].val_type, sa[j].int_val, nullptr, v, sizeof(v))) obj[sa[j].key] = serialized(v);
    }
}

// `d` as JSON in a PSRAM buffer sized to it (*out; the caller frees it with
// heap_caps_free): the length, or 0 and null when memory runs out -- never a
// document cut at a fixed buffer (review C2 I2: a device may hold 255 keys).
size_t json_out(JsonDocument& d, char** out) {
    *out = nullptr;
    if (d.overflowed()) return 0;
    const size_t cap = measureJson(d) + 1;
    *out = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM));
    return *out ? serializeJson(d, *out, cap) : 0;
}

// Build one device's snapshot outside the pool lock (publishing can block on
// the broker), then hand it to ha_bridge.
bool with_device(uint64_t ieee, HaDeviceCb cb, void* ctx) {
    ZapDevice dev{};
    if (!zigbee_pool_snapshot(ieee, &dev) || zap_dev_is_removed(&dev)) return false;

    char vendor[kDeviceLabelCap] = {}, model[kDeviceLabelCap] = {};
    zhac_adapter_resolve_labels(dev.model_id, dev.manufacturer_name,
                                vendor, sizeof(vendor), model, sizeof(model), ieee);
    // The whole list (round 2026-12-07 C4): a 2048-byte buffer sent "[]" for a longer one, and the device lost its
    // entities. None (out of memory): the device is not sent this time, never sent empty.
    char* exposes = zhac_adapter_exposes_json(ieee, dev.model_id, dev.manufacturer_name, nullptr);
    if (!exposes) return false;
    uint16_t nsa = 0;
    ShadowAttr* sa = device_shadow_copy_attrs(ieee, &nsa);   // PSRAM: every key, not a stack array
    JsonDocument a(psram_json());                            // up to 320 keys, ~50 KB: not internal RAM
    add_attrs(a.to<JsonObject>(), ieee, sa, nsa, false);     // keeps pointers to sa's keys: freed after
    char* attrs = nullptr;
    const size_t alen = json_out(a, &attrs);
    free(sa);
    if (!alen) {
        ESP_LOGW(TAG, "0x%016llX: no memory for its attributes, not sent to Home Assistant",
                 (unsigned long long)ieee);
        heap_caps_free(exposes);
        return false;
    }

    // The gangs that get the timer entities. Out of memory (this buffer, or the adapter's for a datapoint device's
    // gang list): none this time, the device itself still goes out, as a partial snapshot (round 2026-12-07 C8 fix
    // rounds 1-2): Home Assistant keeps the timer entities it has.
    auto* gangs = static_cast<char(*)[ATTR_KEY_MAX]>(
        heap_caps_malloc(kDeviceTimerMaxGangs * ATTR_KEY_MAX, MALLOC_CAP_SPIRAM));
    bool whole = gangs != nullptr;
    const size_t ng = gangs ? device_timer_gangs(ieee, gangs, kDeviceTimerMaxGangs, &whole) : 0;

    const HaDeviceSnapshot snap{ieee, dev.friendly_name, vendor[0] ? vendor : dev.manufacturer_name,
                                model[0] ? model : dev.model_id, exposes, attrs,
                                ha_battery_powered(dev.power_source), zhac_adapter_device_offline(ieee),
                                gangs, ng, /*partial=*/!whole};
    cb(snap, ctx);
    heap_caps_free(gangs);
    heap_caps_free(exposes);
    heap_caps_free(attrs);
    return true;
}

void for_each_device(HaDeviceCb cb, void* ctx) {
    // Copy the addresses first; with_device() snapshots each one again.
    uint64_t* ieees = static_cast<uint64_t*>(heap_caps_malloc(sizeof(uint64_t) * ZAP_MAX_DEVICES,
                                                              MALLOC_CAP_SPIRAM));
    if (!ieees) return;
    uint16_t n = 0;
    zigbee_pool_lock();
    ZapDevice* pool = pool_all();
    const uint16_t cnt = pool_count();
    for (uint16_t i = 0; pool && i < cnt && n < ZAP_MAX_DEVICES; i++) {
        if (!zap_dev_is_removed(&pool[i])) ieees[n++] = pool[i].ieee_addr;
    }
    zigbee_pool_unlock();
    for (uint16_t i = 0; i < n; i++) with_device(ieees[i], cb, ctx);
    heap_caps_free(ieees);
}

bool set_attr(uint64_t ieee, const char* key, const char* value_json_text) {
    JsonDocument v(psram_json());   // a value up to 1023 bytes: PSRAM (C10 fix round 1, M6)
    if (deserializeJson(v, value_json_text)) return false;
    if (!key[0]) {   // <root>/devices/<IEEE>/set with an object: ONE message of its keys, `transition` its fade (W6-T2)
        int32_t transition_ds;
        const DevCmdResult r = transition_arg(v["transition"], &transition_ds)
                                   ? device_cmd_set_json(ieee, v.as<JsonVariantConst>(), transition_ds)
                                   : DEVCMD_BAD_VALUE;
        if (!device_cmd_accepted(r)) ESP_LOGW(TAG, "MQTT set message: %s", device_cmd_result_str(r));
        return device_cmd_accepted(r);   // queued too: HA's state follows once the device confirms
    }
    const char* err = nullptr;
    const bool ok = ws_bridge_attr_set(ieee, key, v.as<JsonVariantConst>(), &err);
    if (!ok) ESP_LOGW(TAG, "HA command %s=%s: %s", key,
                      zcl_attr_key_is_secret(key) ? "<hidden>" : value_json_text,   // a lock PIN (ZR-06)
                      err ? err : "failed");
    return ok;
}

const HaBridgePlatform kPlatform = {
    "ZHAC wired (" CONFIG_IDF_TARGET ")",
    for_each_device,
    with_device,
    set_attr,
    zhac_adapter_device_offline,   // the bridge repairs a lost DEVICE_SEEN/OFFLINE from it (review 2026-11-19 P3 #2)
};

// z2m's per-device message: {"ieee":"0x..","attrs":{...}} with the device's
// whole retained-safe state, plus `key`=`val` (a press) when given, in a PSRAM
// buffer sized to it (*out, the caller frees it with heap_caps_free). Length,
// or 0 when memory runs out.
size_t state_json(uint64_t ieee, const ShadowAttr* sa, uint16_t n, const char* key, const char* val,
                  char** out) {
    JsonDocument d(psram_json());
    char id[19];
    snprintf(id, sizeof(id), "0x%016llX", (unsigned long long)ieee);
    d["ieee"] = id;
    JsonObject a = d["attrs"].to<JsonObject>();
    add_attrs(a, ieee, sa, n, true);
    if (key) a[key] = serialized(val);
    return json_out(d, out);
}

// <root>/devices/<IEEE>/state, read back from the shadow (research 2026-11-18
// A12): up to 255 keys, ~40 KB, in PSRAM sized to the state, so not on the bus
// pump's stack. Out of memory: logged, nothing sent (never a cut state).
// False when it did not go to the client (no memory, its queue full): R18. `skip_empty` (a republish): an empty
// shadow copy -- its record not loaded, no memory for the copy -- sends nothing and counts as done, so it never
// replaces a good retained state on the broker.
bool publish_state(uint64_t ieee, const char* key, const char* val, bool retain, bool skip_empty = false) {
    char suffix[48], topic[96];
    snprintf(suffix, sizeof(suffix), "devices/%016llX/state", (unsigned long long)ieee);
    if (mqtt_gw_format_topic(topic, sizeof(topic), suffix) <= 0) return false;
    uint16_t n = 0;
    auto* sa = device_shadow_copy_attrs(ieee, &n);   // null with n 0: a state of the press alone
    if (skip_empty && !n) { free(sa); return true; }
    char* out = nullptr;
    const size_t len = state_json(ieee, sa, n, key, val, &out);
    const bool sent = len && mqtt_gw_publish(topic, out, len, 0, retain);
    if (!len) ESP_LOGW(TAG, "0x%016llX: no memory for its state, not published", (unsigned long long)ieee);
    free(sa);
    heap_caps_free(out);
    return sent;
}

// After a report's own state, or on a device seen: a few devices whose whole state the broker may lack (R18). A
// reconnect marks every device in the pool first. One that does not go (no room, no memory) moves to the back, and
// the next event goes on.
void flush_stale() {
    if (!mqtt_gw_is_connected()) return;
    if (s_stale.reconnected(mqtt_gw_connections())) {
        zigbee_pool_lock();
        const ZapDevice* d = pool_all();
        for (uint16_t i = 0; i < pool_count(); i++)
            if (!zap_dev_is_removed(&d[i])) s_stale.mark(d[i].ieee_addr);
        zigbee_pool_unlock();
    }
    uint64_t ieee;
    for (int k = 0; k < kMqttStaleEach && s_stale.first(&ieee); k++) {
        if (!publish_state(ieee, nullptr, nullptr, !ha_bridge_enabled(), true)) {
            s_stale.rotate();
            return;
        }
        s_stale.drop_first();
    }
}

// The plain per-device state topic, discovery or not, as z2m publishes it:
// the whole state once per report (the event with more == 0), retained, so a
// subscriber starts from the current state; a press (or another value a
// retained state must not hold) at once, with the state but not retained, so
// the broker never replays it.
void on_attr(const Event& e) {
    const auto& z = *reinterpret_cast<const ZclAttrEvent*>(e.data);
    // A text as JSON, escapes doubling it: up to 95 bytes on the stack, a long one (C10, up to 1023; a control
    // character takes 6) in PSRAM, not on the event bus pump's stack. A long text that is gone: nothing for its key,
    // the state still goes.
    ShadowText s;
    const bool text_ok = z.val_type != VAL_STR || device_shadow_text(z.ieee, z.key, z.str_val, &s);
    char small[2 * ATTR_STR_MAX + 8];
    struct Big { char* p; ~Big() { heap_caps_free(p); } } big{nullptr};
    char*  v   = small;
    size_t cap = sizeof(small);
    if (z.val_type == VAL_STR && s.len >= ATTR_STR_MAX) {
        cap = 6 * s.len + 8;
        v = big.p = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM));
    }
    JsonDocument j(psram_json());   // a JSON-marked text goes out as JSON (C10 ruling)
    bool have;
    if (z.val_type == VAL_STR && text_ok && v && shadow_json(s, j)) {
        const size_t n = serializeJson(j, v, cap);
        have = n > 0 && n < cap;
    } else {
        have = text_ok && v && value_json(z.val_type, z.int_val, s.s, v, cap);
    }
    if (have) ha_bridge_publish_state(z.ieee, z.key, v);   // Home Assistant topics, only while discovery is on
    if (!mqtt_gw_is_connected()) {   // the broker is down: its retained state goes stale (R18)
        s_stale.mark(z.ieee);
        return;
    }
    if (have && z.key[0] != '_' && (!ha::state_retained(z.key) || ha::state_cleared_after(z.key)))
        publish_state(z.ieee, z.key, v, false);
    // Retained only with discovery off: with it on, this topic is also the own topic of a value called `state`,
    // which Home Assistant reads bare -- a retained JSON would replace the retained 1/0 there.
    if (!z.more) {   // taken: no longer stale, and room for others; dropped: stale until a later one is taken
        if (publish_state(z.ieee, nullptr, nullptr, !ha_bridge_enabled())) {
            s_stale.forget(z.ieee);
            flush_stale();   // once per report, after its own state (round C final review)
        } else {
            s_stale.mark(z.ieee);
        }
    }
}

// A removed device: its retained state goes too (an empty retained message),
// as z2m does -- else every new subscriber still sees it.
void on_device_leave(const Event& e) {
    uint64_t ieee = 0;
    memcpy(&ieee, e.data, sizeof(ieee));
    s_stale.forget(ieee);   // its retained state is cleared below: never republished (R18)
    ha_bridge_device_removed(ieee);
    char suffix[48], topic[96];
    snprintf(suffix, sizeof(suffix), "devices/%016llX/state", (unsigned long long)ieee);
    if (mqtt_gw_format_topic(topic, sizeof(topic), suffix) > 0) mqtt_gw_publish(topic, "", 0, 0, true);
}

// The adapter's availability verdict, to Home Assistant (research 2026-11-18 B7): DEVICE_OFFLINE when a device was
// silent too long (an hour with its ping unanswered, 48 h when it is not pinged), DEVICE_SEEN when it is heard again.
// The bridge keeps its own 48-hour clock for devices with a battery.
void on_availability(const Event& e) {
    uint64_t ieee = 0;
    memcpy(&ieee, e.data, sizeof(ieee));
    ha_bridge_device_online(ieee, e.type == EventType::DEVICE_SEEN);
    flush_stale();   // a quiet network still hears devices: their pings carry the republishing on (R18)
}

// What the hub itself publishes under the root, back from the broker: device
// state, logs, metrics, availability. Never news to the rule engine or Lua --
// and a script that logs on every message would feed itself (research
// 2026-11-18 A12). Rule and script publishes are the user's: they come back.
bool own_echo(const char* topic, size_t len, const char* root) {
    static constexpr const char* kOwn[] = {"/devices/", "/log/", "/bridge/", "/availability"};
    const size_t rl = strlen(root);
    if (len <= rl || strncmp(topic, root, rl) != 0) return false;
    for (const char* o : kOwn) {
        const size_t ol = strlen(o);
        if (len - rl >= ol && strncmp(topic + rl, o, ol) == 0) return o[ol - 1] == '/' || len - rl == ol;
    }
    return false;
}

// Everything under <root>/# that is neither a command (ha_bridge takes /set)
// nor the hub's own echo goes to the rule engine (Mqtt# triggers) and Lua
// (zhac.on_mqtt), as the dual-chip S3 forwards MQTT_MSG_IN to the P4. A
// payload past the event's 31 bytes travels as its start plus the id of its
// whole text (mqtt_payload.h), which Lua reads.
void on_mqtt_rx(const char* topic, int topic_len, const char* data, int data_len) {
    if (ha_bridge_on_mqtt_rx(topic, topic_len, data, data_len)) return;
    if (own_echo(topic, (size_t)topic_len, mqtt_gw_get_root_topic())) return;
    Event ev{};
    ev.type = EventType::MQTT_MSG;
    auto& m = *reinterpret_cast<MqttMsgEvent*>(ev.data);
    const size_t tn = (size_t)topic_len < sizeof(m.topic) - 1 ? (size_t)topic_len : sizeof(m.topic) - 1;
    memcpy(m.topic, topic, tn);
    m.topic[tn] = '\0';
    mqtt_msg_set_payload(m, data, data_len > 0 ? (size_t)data_len : 0);
    event_bus_publish(ev);
}

void on_got_ip(void*, esp_event_base_t, int32_t, void*) {
    mqtt_gw_on_sta_up();   // starts the client ~5 s later if enabled + configured
}

// "<root>/#": commands, Home Assistant and MQTT-triggered rules. mqtt_gw keeps
// one filter, drops the previous one and re-subscribes it on every reconnect.
void subscribe_root() {
    char sub[80];
    snprintf(sub, sizeof(sub), "%s/#", mqtt_gw_get_root_topic());
    mqtt_gw_subscribe(sub, 0);
}

}  // namespace

void mqtt_glue_start() {
    mqtt_gw_init();
    mqtt_gw_cfg_boot();   // shared with mono: NVS settings, root topic, client id, arm if enabled

    mqtt_gw_set_rx_callback(on_mqtt_rx);
    subscribe_root();

    ha_bridge_init(&kPlatform);
    event_bus_subscribe(EventType::ZCL_ATTR, on_attr);
    event_bus_subscribe(EventType::SHADOW_OPTIMISTIC, on_attr);   // commands to no-report devices
    event_bus_subscribe(EventType::DEVICE_JOIN, [](const Event& e) {
        uint64_t ieee = 0;
        memcpy(&ieee, e.data, sizeof(ieee));
        ha_bridge_device_changed(ieee);
    });
    event_bus_subscribe(EventType::DEVICE_LEAVE, on_device_leave);
    event_bus_subscribe(EventType::DEVICE_OFFLINE, on_availability, nullptr, 4);   // at most 4 per ping tick
    event_bus_subscribe(EventType::DEVICE_SEEN, on_availability, nullptr, 4);      // a burst can overflow it: the bridge's tick repairs that

    esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_got_ip, nullptr);
#ifdef CONFIG_ZHAC_WIFI_HOSTED
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_got_ip, nullptr);
#endif
    NetStatus st{};
    eth_get_status(&st);
    if (st.has_ip) mqtt_gw_on_sta_up();   // the link beat us to it
}

bool mqtt_glue_check_settings(JsonDocument& doc) { return mqtt_gw_cfg_check(doc); }

bool mqtt_glue_apply_settings(JsonDocument& doc) {
    char before[64];
    snprintf(before, sizeof(before), "%s", mqtt_gw_get_root_topic());
    const bool saved = mqtt_gw_cfg_apply(doc);
    // A new root must be listened to as well as published under: the old
    // "<root>/#" stayed until reboot, so commands and MQTT rules on the new
    // root never arrived (review F24).
    if (strcmp(before, mqtt_gw_get_root_topic()) != 0) subscribe_root();
    if (doc["ha_discovery"].is<bool>() || doc["ha_prefix"].is<const char*>()) {
        const bool en = doc["ha_discovery"] | ha_bridge_enabled();
        ha_bridge_configure(en, doc["ha_prefix"] | ha_bridge_prefix());
    }
    return saved;
}

void mqtt_glue_fill_status(JsonObject d) {
    mqtt_gw_cfg_fill_status(d);
    d["ha_discovery"] = ha_bridge_enabled();
    d["ha_prefix"]    = ha_bridge_prefix();
}
