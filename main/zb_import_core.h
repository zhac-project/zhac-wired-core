// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Network import (R2): move a Zigbee2MQTT / ZHA network onto this hub without re-pairing. The browser turns the other
// system's files into one normalised "ZHAC network import v1" JSON; this is the hub's pure side of it: parse and
// validate that JSON, build the preview reply, turn the devices into ZapDevice records, and write the hub's own
// network as an open coordinator backup (the way out). No IDF, no FreeRTOS: host check test/host/zb_import/. Plan:
// extra/docs/superpowers/plans/2026-12-17-r2-network-import.md.
//
// The network key is a secret. It is read into Network::key and nowhere else: never logged, never in the preview,
// never in an error text (err_text takes no input). The one place it is written out is open_backup_json (the export).
#pragma once

#include <cstddef>
#include <cstdint>

#include "zap_common.h"

namespace zbimport {

constexpr size_t kMaxJson = 64 * 1024;   // the file, bytes
constexpr size_t kMaxEp = 8;             // endpoints a ZapDevice holds

struct Network {
    uint64_t coordinator_ieee;
    uint16_t pan_id;
    uint64_t ext_pan;
    uint8_t  channel;
    uint8_t  key[16];
    uint8_t  key_seq;
    uint32_t nwk_fc;      // the old coordinator's outgoing NWK frame counter
    uint32_t created;     // unix seconds the file was made; 0 = unknown
};

struct Endpoint {
    uint8_t  ep;
    uint16_t profile, device_id;
    uint8_t  n_in, n_out;
    uint16_t in[ZAP_CLUSTERS_PER_EP], out[ZAP_CLUSTERS_PER_EP];
};

struct Device {
    uint64_t ieee;
    uint16_t nwk;
    char     name[30];
    bool     router;
    char     manufacturer[34];
    uint16_t manufacturer_code;
    char     model[34];
    uint8_t  power;   // 0 unknown, 1 mains, 2 battery
    uint8_t  n_ep;
    Endpoint eps[8];
};

struct Plan {
    char     source[16];   // "zigbee2mqtt" | "zha" | "zhac"
    Network  net;
    Device*  devices;      // the caller's storage
    size_t   n_devices;
    uint16_t warnings;     // kWarn* bits
};

enum class Err : uint8_t { None, Json, Format, Version, Hex, Channel, Pan, ExtPan, Key, DupDevice, CoordAsDevice, Nwk, TooMany, TooLarge };

// The file is usable, but not all of it: key_seq != 0 (the stack takes the key only), clusters past
// ZAP_CLUSTERS_PER_EP or a name past its field cut, a device without endpoints (interviewed again after the import).
constexpr uint16_t kWarnKeySeq = 1, kWarnClustersCut = 2, kWarnNamesCut = 4, kWarnNoEndpoints = 8;

// Parses and validates `json` (len bytes, no NUL needed). The devices go to `storage`, room for `cap` (the pool's
// capacity); more than `cap` devices, or a device with more than 8 endpoints, is Err::TooMany. On any error `*out` is
// an empty plan (no key, no devices): nothing half-imported. An IEEE of 0 or all FF (coordinator or device) is Err::Hex.
Err parse(const char* json, size_t len, Plan* out, Device* storage, size_t cap);

// English, short, never contains input bytes.
const char* err_text(Err e);

// The preview reply, NUL-terminated, and its length; 0 when it does not fit `cap` (never cut JSON):
//   {"source","network":{"coordinator_ieee","pan_id","extended_pan_id","channel","key_seq"},
//    "devices":N,"routers":R,"end_devices":E,"with_endpoints":K,"warnings":["key_seq","clusters_cut","names_cut",
//    "no_endpoints"],"replaces":{"devices":C,"pan_id":"xxxx"}}
// `current_devices` / `current_pan` are what the import replaces. Never the key.
size_t preview_json(const Plan& p, size_t current_devices, uint16_t current_pan, char* out, size_t cap);

// A zeroed record: ieee, nwk, names, endpoints and clusters set; interview complete (IDENTITY_READY) iff the device
// has endpoints AND a model or manufacturer (the hub's READY means "model + manufacturer known", and a READY device is
// not interviewed again on rejoin), else not interviewed, the hub does it when the device talks; configure pending, so
// the hub re-binds and re-reports to the same coordinator IEEE as each device wakes. support_state stays UNKNOWN,
// last_seen 0.
void to_record(const Device& d, ZapDevice* out);

// The NWK frame counter the imported network must start from: backup::fc_target(n.nwk_fc, n.created, now, fc_now).
uint32_t frame_counter_target(const Network& n, uint32_t now, uint32_t fc_now);

// One device of the running network for the export: what the hub's records hold, nothing else.
struct ExportRow { uint64_t ieee; uint16_t nwk; };

// The widest open_backup_json output is kExportBase + n_rows * kExportPerDevice bytes with the NUL (a firmware text of
// up to 32 plain characters; each added escape costs the text more): size the buffer with it.
constexpr size_t kExportBase = 450, kExportPerDevice = 80;

// The running network as a zigpy "open coordinator backup" v1 (what zigpy and ZHA restore, and what the SPA turns
// into an import), NUL-terminated, and its length; 0 when it does not fit `cap` (never cut JSON) or `rows` is null
// with n_rows > 0. A failed call leaves an empty string, not a piece of the key.
//   {"metadata":{"format":"zigpy/open-coordinator-backup","version":1,"source":"zhac@<fw>","internal":{"date":"..."}},
//    "coordinator_ieee","pan_id","extended_pan_id","nwk_update_id":0,"security_level":5,"channel","channel_mask":[channel],
//    "network_key":{"key","sequence_number":0,"frame_counter"},"devices":[{"nwk_address","ieee_address","is_child":false}]}
// Hex is lower case, in the digits parse() reads: IEEE and extended PAN 16, PAN id and NWK 4, key 32 in byte order.
// `fw` is the firmware version text (escaped; null = empty). `now` is epoch seconds, 0 = the clock is not set: then
// "internal" is an empty object (no date). n.nwk_fc is the frame counter to write (the caller passes the live one);
// n.key_seq and n.created are not used. The rows go out as given, in order; no link keys. THE ONLY OUTPUT THAT HOLDS
// THE NETWORK KEY: never log it, never keep the buffer longer than the reply.
size_t open_backup_json(const Network& n, const ExportRow* rows, size_t n_rows, const char* fw, uint32_t now, char* out, size_t cap);

}  // namespace zbimport
