// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Network import (R2): move a Zigbee2MQTT / ZHA network onto this hub without re-pairing. The browser turns the other
// system's files into one normalised "ZHAC network import v1" JSON; this is the hub's pure side of it: parse and
// validate that JSON (alone, or in the apply request), build the preview reply, turn the devices into ZapDevice
// records, run the apply in its order (records, stage, mark), and write the hub's own network as an open coordinator
// backup (the way out). No IDF, no FreeRTOS: host check test/host/zb_import/. The web server's side is zb_import.cpp.
// Plan: extra/docs/superpowers/plans/2026-12-17-r2-network-import.md.
//
// The network key is a secret. It is read into Network::key and nowhere else: never logged, never in the preview,
// never in an error text (err_text takes no input). It is written out in two places: the stage blob apply() hands to
// ApplyIo::put_stage (wiped after), and open_backup_json (the export).
#pragma once

#include <cstddef>
#include <cstdint>

#include <ArduinoJson.h>   // ArduinoJson::Allocator: the parsers' memory (PSRAM on the hub)

#include "zap_common.h"

namespace zbimport {

// The file, bytes: about 200 devices of 8 endpoints with 12 + 12 clusters fit. zb_import.cpp reads a request body into
// a PSRAM block of its Content-Length and wipes it after parsing (it holds the key's hex), so the size costs no
// internal RAM.
constexpr size_t kMaxJson = 256 * 1024;
constexpr size_t kMaxApply = kMaxJson + 64;  // the apply request: the file in {"confirm":"IMPORT","import":...}
constexpr size_t kMaxEp = 8;                 // endpoints a ZapDevice holds

struct Network {
    uint64_t coordinator_ieee;
    uint16_t pan_id;
    uint64_t ext_pan;
    uint8_t  channel;
    uint8_t  update_id;   // counts the channel changes; 0 = none, or not in the file
    uint8_t  key[16];
    uint8_t  key_seq;     // an import has 0 (a file with another one is refused, Err::KeySeq); an export the running one
    uint32_t nwk_fc;      // the old coordinator's outgoing NWK frame counter; 0 = unknown (0 in the file, or none)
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

enum class Err : uint8_t { None, Json, Format, Version, Hex, Channel, Pan, ExtPan, Key, DupDevice, CoordAsDevice, Nwk, TooMany, TooLarge, Confirm, KeySeq,
                           NoMemory };

// The file is usable, but not all of it: clusters past ZAP_CLUSTERS_PER_EP or a name past its field cut, a device
// without endpoints (interviewed when it next talks to the hub).
constexpr uint16_t kWarnClustersCut = 2, kWarnNamesCut = 4, kWarnNoEndpoints = 8;

// Parses and validates `json` (len bytes, no NUL needed). The devices go to `storage`, room for `cap` (the pool's
// capacity); more than `cap` devices, or a device with more than 8 endpoints, is Err::TooMany. On any error `*out` is
// an empty plan (no key, no devices): nothing half-imported. An IEEE of 0 or all FF (coordinator or device) is Err::Hex.
// A network key sequence other than 0 (a key rotated before) is Err::KeySeq: the stack forms the network with
// sequence 0, and switching to the file's (ezb_secur_switch_network_key) is not bench-tested yet.
// `pool` is where the document's memory comes from (null: the heap); when it runs out, Err::NoMemory.
Err parse(const char* json, size_t len, Plan* out, Device* storage, size_t cap, ArduinoJson::Allocator* pool = nullptr);

// The apply request {"confirm":"IMPORT","import":<import JSON v1>}, at most kMaxApply bytes: the import as parse()
// reads it; Err::Confirm when "confirm" is not exactly "IMPORT" (the bare file included).
Err parse_apply(const char* body, size_t len, Plan* out, Device* storage, size_t cap, ArduinoJson::Allocator* pool = nullptr);

// English, short, never contains input bytes. Err::KeySeq is the code "key_seq_unsupported", which the browser words;
// Err::NoMemory the hub's "no_memory" (the web server answers it 503, as its other out-of-memory replies).
const char* err_text(Err e);

// The 400 reply {"error":"<err_text>"}, NUL-terminated, and its length; 0 and an empty string when it does not fit.
size_t error_json(Err e, char* out, size_t cap);

// The preview reply, NUL-terminated, and its length; 0 when it does not fit `cap` (never cut JSON):
//   {"source","network":{"coordinator_ieee","pan_id","extended_pan_id","channel","key_seq"},
//    "devices":N,"routers":R,"end_devices":E,"with_endpoints":K,"warnings":["clusters_cut","names_cut","no_endpoints"],
//    "replaces":{"devices":C,"pan_id":"xxxx"}}
// `current_devices` / `current_pan` are what the import replaces. Never the key.
size_t preview_json(const Plan& p, size_t current_devices, uint16_t current_pan, char* out, size_t cap);

// A zeroed record: ieee, nwk, names, endpoints and clusters set; interview complete (IDENTITY_READY) iff the device
// has endpoints AND a model or manufacturer (the hub's READY means "model + manufacturer known", and a READY device is
// not interviewed again on rejoin), else not interviewed, the hub does it when the device talks; configure pending, so
// the hub re-binds and re-reports to the same coordinator IEEE as each device wakes. support_state stays UNKNOWN,
// last_seen 0.
void to_record(const Device& d, ZapDevice* out);

// The NWK frame counter the imported network must start from: backup::fc_target(n.nwk_fc, n.created, now, fc_now). A
// counter of 0 is unknown, not "no raise" (fc_target's reading of 0): 90 days at 20 frames a second from 0, whatever the
// file's date, and never below the hub's own counter + 100000.
uint32_t frame_counter_target(const Network& n, uint32_t now, uint32_t fc_now);

// Unix seconds, 0 while the clock was never set (below 2023-11, backup.cpp's kClockSet): last_seen and the export's
// date take it.
uint32_t clock_s(int64_t t);

// The safety gate: a full backup sent whole at `at_s` (monotonic seconds, -1 = none this boot) still counts at
// `now_s` for kBackupFreshS. Apply needs one, or a hub without Zigbee devices.
constexpr int64_t kBackupFreshS = 1800;
bool backup_fresh(int64_t at_s, int64_t now_s);

// The firmware is kept (ota_update_state() "verified"), so a restart boots this image. On trial ("pending") or
// "rolling_back", a restart may run the previous image, which ignores the import's mark and stage and runs the old
// network on the imported records: preview and apply answer 409 on_trial, as the full restore does.
bool ota_settled(const char* ota_state);

// Why preview and apply answer 409 now, or nullptr: "on_trial" (not ota_settled), "restarting" (an import is staged and
// the restart is on its way), "zigbee_not_running" (the stack holds no network, as the export refuses), in that order.
const char* refusal(const char* ota_state, bool restarting, bool zigbee_up);

// The hub's side of apply, called in this order by apply(): a false stops it there.
struct ApplyIo {
    virtual void forget_all() = 0;                                   // every Zigbee device, record, state, options
    virtual bool add(const ZapDevice& rec) = 0;                      // one record into the pool and the device store
    virtual void breathe() = 0;                                      // after every 16th add: a tick off the CPU
    virtual bool flush() = 0;                                        // the records on flash
    virtual bool put_stage(const uint8_t* blob, size_t n) = 0;       // zb_import_stage.h's blob
    virtual bool put_mark() = 0;                                     // last: the next boot forms the staged network
    virtual void drop_stage() = 0;                                   // best effort, after a failed stage or mark write
};

enum class Stop : uint8_t { Done, Records, Stage, Mark };   // where apply() stopped; Done = all written

// Forget the hub's devices, add the plan's (to_record, last_seen = `now`: 0 while the clock is not set; a breathe()
// after every 16th: the web server's task must not starve the idle task's watchdog over 200 flash writes), flush, stage
// the network (min_fc = frame_counter_target at apply time), write the mark. A cut anywhere leaves either no mark
// (the next boot changes nothing; the import can run again) or the mark with a whole stage (Review Focus 1). A stage
// or mark write that fails drops the stage (best effort): the key does not stay at rest behind a failed apply, and a
// stage a cut left behind is dropped by the next boot (zbstage::boot_step).
Stop apply(const Plan& p, uint32_t min_fc, uint32_t now, ApplyIo& io);

// One device of the running network for the export: what the hub's records hold, nothing else.
struct ExportRow { uint64_t ieee; uint16_t nwk; };

// A pool record that goes into the export, into `*out` (untouched otherwise): a Zigbee device on the network, not
// removed, not the coordinator, with an IEEE and an NWK address the import takes back (not 0 / all FF; 0001..fff7).
bool export_row(const ZapDevice& d, uint64_t coordinator_ieee, ExportRow* out);

// The export's frame counter: the live one + 100000 (fc_target's margin). A restoring coordinator may start at it;
// a higher counter is accepted, a lower one makes the devices drop its frames. Never wraps.
uint32_t export_frame_counter(uint32_t live);

// The widest open_backup_json output is kExportBase + n_rows * kExportPerDevice bytes with the NUL (a firmware text of
// up to 32 plain characters; each added escape costs the text more): size the buffer with it.
constexpr size_t kExportBase = 450, kExportPerDevice = 80;

// The running network as a zigpy "open coordinator backup" v1 (what zigpy and ZHA restore, and what the SPA turns
// into an import), NUL-terminated, and its length; 0 when it does not fit `cap` (never cut JSON) or `rows` is null
// with n_rows > 0. A failed call leaves an empty string, not a piece of the key.
//   {"metadata":{"format":"zigpy/open-coordinator-backup","version":1,"source":"zhac@<fw>","internal":{"date":"..."}},
//    "coordinator_ieee","pan_id","extended_pan_id","nwk_update_id","security_level":5,"channel","channel_mask":[channel],
//    "network_key":{"key","sequence_number":0,"frame_counter"},"devices":[{"nwk_address","ieee_address","is_child":false}]}
// Hex is lower case, in the digits parse() reads: IEEE and extended PAN 16, PAN id and NWK 4, key 32 in byte order.
// `fw` is the firmware version text (escaped; null = empty). `now` is epoch seconds, 0 = the clock is not set: then
// "internal" is an empty object (no date). n.nwk_fc is the frame counter to write (the caller passes the live one);
// n.created is not used. The rows go out as given, in order; no link keys. THE ONLY OUTPUT THAT HOLDS
// THE NETWORK KEY: never log it, never keep the buffer longer than the reply.
size_t open_backup_json(const Network& n, const ExportRow* rows, size_t n_rows, const char* fw, uint32_t now, char* out, size_t cap);

}  // namespace zbimport
