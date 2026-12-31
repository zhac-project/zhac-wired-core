// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// One HomeTiles wall panel on the hub (spec 2026-12-31): its protocol `hometiles.v1` and what the panel shows of the hub's
// devices. Pure: the sockets, the settings and the devices themselves are panel_link.cpp's.
//
// A binary WebSocket message is one operation of a small topic protocol: byte 0 the operation, byte 1 bit 0 "retained",
// bytes 2-3 the topic's length (big endian), the topic, the payload. The panel subscribes to a state topic per tile,
// announces itself on <config>/bridge and gets the list of entities on <config>/bridge/apply; its commands come on
// <base>/cmnd/<kind>. A device's entities are those of the hub's Home Assistant discovery (ha_discovery.h), named
// <component>.<ieee>_<key>: for good, whatever the device is called.
//
// Parts of the payload formats follow the author's own ioBroker.hometiles adapter (MIT, Copyright (c) 2026 Evgenij Cjura).
#pragma once

#include "ArduinoJson.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace panel {

enum Op : uint8_t { kPub = 1, kSub = 2, kUnsub = 3, kWill = 4 };

inline constexpr size_t kHeader        = 4;
inline constexpr size_t kTopicMax      = 1024;
inline constexpr size_t kFrameMax      = kHeader + kTopicMax + 65535;
inline constexpr size_t kHistoryPoints = 144;   // ten minutes each: a day

struct Frame { uint8_t op; bool retain; std::string_view topic, payload; };
bool decode(const uint8_t* msg, size_t n, Frame* out);
void header(uint8_t out[kHeader], uint8_t op, bool retain, size_t topic_len);

struct Device {
    uint64_t    ieee;
    const char *name, *vendor, *model;
    const char* exposes;     // the JSON array the web page gets
    bool        read_only;   // shown, never commanded
};

struct Hooks {
    void* ctx;
    void (*send)(void* ctx, const char* topic, const char* text, size_t len, bool retain);
    void (*devices)(void* ctx, void (*each)(const Device&, void*), void* user);   // those chosen for this panel, in their order
    bool (*attrs)(void* ctx, uint64_t ieee, JsonObject out);                      // the device's values; false: it is offline or gone
    bool (*set)(void* ctx, uint64_t ieee, JsonObjectConst message);               // one set message; false: refused
    bool (*history)(void* ctx, uint64_t ieee, const char* key, float out[kHistoryPoints]);   // oldest first, NaN: not known; false: none
    int64_t (*now)(void* ctx);                                                    // Unix seconds, 0: the clock is not set
};

enum class Kind : uint8_t { SENSOR, BINARY_SENSOR, LIGHT, SWITCH, CLIMATE, COVER, NUMBER, SELECT, NONE };

struct Entity {
    uint64_t        ieee;
    JsonObjectConst cfg;          // "id", "name" and the discovery's fields; a *_topic holds the value's key
    uint32_t        state, control;   // hashes of what was sent last
    Kind            kind;
};

class Session {   // ~25 KB, and documents of the same allocator
public:
    // `session`: 32 random characters per start of the hub. A command from before a restart is told apart by it.
    Session(const Hooks& h, ArduinoJson::Allocator* alloc, const char* session);

    void rx(const uint8_t* msg, size_t n);   // a message of the panel
    void changed(uint64_t ieee);             // a device's values or its availability: what differs is sent
    void reload();                           // other devices, or a new name or list of values of one

    size_t      entities() const { return n_; }
    size_t      left_out() const { return left_out_; }   // devices the panel has no room for
    const char* name() const { return name_; }
    const char* model() const { return model_; }

private:
    void ensure();
    void build();
    void add_device(const Device& d);
    void add_entity(const Device& d, const char* component, const char* topic, const char* payload);
    Entity* find(std::string_view domain, std::string_view object);
    Entity* find_id(const char* id);

    void subscribe(std::string_view topic, bool on);
    bool subscribed(uint32_t topic_hash) const;
    void announce(std::string_view config, std::string_view text);
    void apply(std::string_view config);
    void push_all(bool force);
    void push(size_t from, size_t to, bool force, bool only_control = false);
    void send_doc(std::string_view base, const char* suffix, JsonVariantConst doc);
    size_t state_text(const Entity& e, JsonObjectConst attrs, bool online);
    void control_doc(const Entity& e, JsonObjectConst attrs, bool online, JsonDocument& out);

    void command(std::string_view kind, std::string_view text);
    void value_command(std::string_view base, std::string_view text);
    const char* set_value(const Entity& e, JsonObjectConst c);
    void history(std::string_view config, std::string_view text);
    void energy(std::string_view config, std::string_view text);

    static constexpr size_t kEntities = 320, kSubs = 1024, kSeen = 64;

    Hooks                   h_;
    ArduinoJson::Allocator* alloc_;
    char     session_[33];
    JsonDocument cat_;             // an array of the entities' records
    Entity   e_[kEntities];
    size_t   n_ = 0, left_out_ = 0;
    size_t   apply_size_ = 0;      // of the list as JSON, at most
    size_t   editables_ = 0;
    uint32_t sig_ = 0, applied_ = 0;   // the list as it is, and as the panel has it
    bool     built_ = false, announced_ = false, full_ = false;
    uint32_t subs_[kSubs];
    size_t   n_subs_ = 0;
    bool     all_subs_ = false;    // more than kSubs: every state goes out
    uint32_t seen_[kSeen] = {};    // the last value commands
    size_t   n_seen_ = 0;
    char     prefix_[129] = "";    // of the state topics
    char     config_[129] = "";    // the panel's own topics
    char     name_[48] = "", model_[48] = "";
    char     text_[6144];          // one state, /control or answer
};

}  // namespace panel
