// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zigbee_backend -- registers esp-zigbee-lib as ZHAC's DeviceBackend.
//
// One implementation, both SKUs. The stack always runs on the host; only where
// the 802.15.4 PHY lives differs, and the lib's Kconfig selects that per target
// (NATIVE on the S31's own radio, UART_RCP to a C6 running ot_rcp on the P4).
// Nothing above zhc_adapter can tell the difference.
#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>

namespace zbstage { struct Stage; }   // zb_import_stage.h

// Register the backend with the device_backend registry. Call once at boot,
// AFTER zhac_adapter_init() and the NVS-backed stores, BEFORE anything expects
// devices to exist. Returns false if registration fails; the firmware is
// designed to keep running radio-less in that case.
//
// The Zigbee stack itself is not started here -- DeviceBackend::init does that.
bool esp_zigbee_backend_register(void);

// Why the radio is down, or nullptr while it is fine. Stable strings, sent to
// the web UI as status `radio_error`:
//   "radio_crashed"     the last boots died while starting the radio, so this
//                       boot runs without it (see the boot guard in the .cpp)
//   "radio_init_failed" the stack reported an error while starting
//   "zb_storage_error"  the network's storage partition cannot be opened
// After the first two the hub restarts later by itself to try again.
const char* esp_zigbee_backend_last_error(void);

// True once the stack runs and holds a network (formed, or restored at boot).
bool esp_zigbee_backend_network_up(void);

// The coordinator address pin (the address the network first ran with), 0 if
// none. Read from NVS; while NVS cannot mount (full, or written by a newer
// IDF) straight from the partition bytes, so the boot that found it so still
// runs the network under its address and "Erase storage" keeps it (P1 review
// 2026-11-19 #2).
uint64_t esp_zigbee_backend_coordinator_pin(void);

// Heartbeat of the Zigbee stack's own task (review 2026-10-24 PB-05): the
// esp_timer_get_time() of the last stamp taken on that task, refreshed every
// second while the stack's mainloop runs; a blocked mainloop stops it. 0 until
// the mainloop first runs, on a boot without the radio, after the mainloop
// exits, and on builds without this backend: nothing to watch. Lock-free, safe
// from any task.
int64_t esp_zigbee_backend_heartbeat_us(void);

// The network's outgoing NWK frame counter, for a full backup (research
// 2026-11-18 C1); 0 while the stack is not running.
uint32_t esp_zigbee_backend_nwk_frame_counter(void);

// A network restored from a full backup must send above every NWK frame
// counter the devices saw from the old hub, or they drop its frames: the
// counter is raised to `min` once the network is up, on every boot this is
// called (a counter already past it stays). Call before the backend starts.
void esp_zigbee_backend_set_min_nwk_frame_counter(uint32_t min);

// Forget every Zigbee device: pool, adapter caches, device store, shadow
// (states and options); the hub's own local devices (Hub I/O, alarm, sound)
// stay. Returns how many. The network reset and the network import (R2)
// start with it. Any task that may block (flash deletes, a tick off the CPU
// after every 16 devices); no radio traffic.
uint16_t esp_zigbee_backend_forget_all_devices(void);

// The running network's PAN id, 0 while the stack is not running or holds no
// network. Nothing else is read (the import preview's "replaces").
uint16_t esp_zigbee_backend_pan_id(void);

// The running network, for the open backup export (R2): coordinator address,
// PAN id, extended PAN id, channel and THE NETWORK KEY in `out` (min_fc 0),
// the outgoing NWK frame counter in `nwk_fc`, the number of the key (0 until
// it is changed) in `key_seq`. False while the stack is not
// running or holds no network. Wipe `out` (zbstage::wipe) once used.
bool esp_zigbee_backend_network_params(zbstage::Stage* out, uint32_t* nwk_fc, uint8_t* key_seq);

// Wall-clock seconds for ZapDevice::last_seen, which the web UI reads as Unix
// time. 0 until SNTP has set
// the clock, i.e. before 2020-01-01; callers keep the previous value then, and
// the UI shows "—" for a device never seen with a set clock.
inline uint32_t esp_zigbee_backend_wall_clock_s(void) {
    const time_t t = time(nullptr);
    return t >= 1577836800 ? static_cast<uint32_t>(t) : 0;
}

// Add this coordinator's endpoint 1 to a ZCL group (self-addressed Add Group to
// the stack's Groups server). Groupcasts to that group then reach the APS hook
// -- the only way a groupcast-only zone remote (FUT089Z) is heard. Idempotent.
bool esp_zb_coordinator_join_group(uint16_t group_id);

// One genOnOff command (0 Off, 1 On, 2 Toggle) to every member of ZCL group
// group_id: a single groupcast, within the hub's broadcast budget (research
// 2026-11-18 B5). false = not sent; the caller sends to each member instead.
bool esp_zb_groupcast_onoff(uint16_t group_id, uint8_t cmd);

// Install codes (R7): hand the trust centre the install code of the device with this IEEE, before it joins. `code` is
// the key with its CRC as printed (zb_install_code.h parses and checks it): len 8, 10, 14 or 18. false = the stack is not
// running, the length is wrong or the stack refused it (its error is logged; the code never is); busy = the stack's
// lock was not free in time, so trying again may work.
// Whether the stack keeps the code across a restart is not confirmed: add it shortly before the pairing.
enum class InstallCodeAdd : uint8_t { OK, BUSY, FAILED };
InstallCodeAdd esp_zb_add_install_code(uint64_t ieee, const uint8_t* code, size_t len);

// A new network key (16 random bytes, copied) or another channel (11..26) for the running network; its devices stay
// (esp_zb_net_change.h). nullptr = started, about 40 s; else "not_ready", "busy", "oom", "bad_channel".
const char* esp_zb_change_key(const uint8_t key[16]);
const char* esp_zb_change_channel(uint8_t channel);
// The last of the two since the start: what "key" / "channel" (nullptr = none), state "running" / "done" / "failed", and
// for the last one error "not_saved", "not_sent" (nothing changed), "restart_needed", "hub_did_not_move", "devices_not_told".
struct ZbNetChange { const char* what; const char* state; const char* error; };
ZbNetChange esp_zb_net_change(void);
// How loud channels 11..26 are; about 25 s, in nearly a third of which the hub does not hear its network. Not while one of the
// two above runs: the same answers. The last scan since the start: state as above (nullptr = none), error "no_answer", and once it is
// done 16 values in dBm (127 = none) and the channel to use (the one in use, if no other is clearly quieter).
const char* esp_zb_scan_noise(void);
struct ZbNoise { const char* state; const char* error; const int8_t* noise; uint8_t best; };
ZbNoise esp_zb_noise(void);
// False for a key made by a version whose random numbers could be guessed, and until the network runs.
bool esp_zigbee_backend_key_is_new(void);
// Before the backend starts, if the random numbers are weak now: a network formed then does not count as new.
void esp_zigbee_backend_random_is_weak(void);
// 0 = no network.
uint8_t esp_zigbee_backend_channel(void);

// A device that sleeps between polls (a direct child's rx_on_when_idle, else a
// battery power source). It misses broadcasts, groupcasts included.
bool esp_zb_is_sleepy(uint64_t ieee);


// Zigbee device firmware update (research 2026-11-18 C2; esp_zb_ota.cpp): the stack's OTA Upgrade server on
// endpoint 1 serves one image the hub holds. What it reports, on the stack task, with the device's IEEE (0 when the
// stack does not know it): START = the device's query matched the image (manuf, type, a = its version; return true
// to serve it, false answers "no image"); BLOCK = it asks for the block at offset a; END = its Upgrade End with
// status a; ABORT = the stack gave the transfer up. For BLOCK and END, false aborts the device's download.
enum { ZB_OTA_START, ZB_OTA_BLOCK, ZB_OTA_END, ZB_OTA_ABORT };
typedef bool (*esp_zb_ota_event_fn)(int kind, uint64_t ieee, uint16_t manuf, uint16_t image_type, uint32_t a);
// Every OTA Upgrade frame a device sends (its Query Next Image among them), as ZCL bytes, on the stack task.
typedef void (*esp_zb_ota_frame_fn)(uint64_t ieee, const uint8_t* zcl, size_t n);
void esp_zb_ota_handlers(esp_zb_ota_event_fn on_event, esp_zb_ota_frame_fn on_frame);
// `image` starts at the OTA magic and must stay valid until esp_zb_ota_unload() returns true. false: radio down, an
// image already loaded, or the stack refused it.
bool esp_zb_ota_load(const uint8_t* image, uint32_t size);
// true = no image is loaded any more (the caller may free it); false = the stack's lock timed out, try later.
bool esp_zb_ota_unload(void);
// Image Notify to one device (unicast, query jitter 100): it sends its Query Next Image now, if awake.
bool esp_zb_ota_notify(uint16_t nwk);
