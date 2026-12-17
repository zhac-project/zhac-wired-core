// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Update check for Zigbee devices from the makers' public lists (R10): what the hub knows of each device's firmware,
// and the worker task that looks it up on request and, when a transfer starts, downloads the image. The rules and the
// list readers are pure (ota_feed_core.h, host-tested); this file is the I/O.
//
// Contact with a vendor server happens only on a request: "check" (an index, or for LEDVANCE one query about the
// device's model) and "start" (the image). Requests carry the fixed User-Agent "ZHAC-hub" and nothing about the hub.
// IKEA's and LEDVANCE's lists are off until ota_feed_set_extra_sources(true) (not confirmed yet, see the plan).
#pragma once

#include <cstdint>

#include "device_ota_core.h"
#include "ota_feed_core.h"

// What the hub knows about one device's firmware (the table entry itself; a copy is returned).
using OtaInfo = otafeed::Info;

// Allocates the table and starts the worker. Once, after device_ota_register().
void ota_feed_init();

// The device's entry, copied; false when nothing is known (it has not asked for an image, and no check ran).
bool ota_info_get(uint64_t ieee, OtaInfo* out);

// From device_ota's on_frame, for every device's Query Next Image (stack task: short, takes only the table's lock).
void ota_info_on_query(uint64_t ieee, const devota::Query& q);

enum class Job : uint8_t { Check, Start };

// Queues a job for the worker, one at a time. nullptr: queued (the answer is in ota_info_get(): check state and
// reason, or the image's session). Else why not: no_source (no list for this device, or its list is off, or the device
// is unknown), busy (a job runs, or another update is running), clock_not_set (certificates cannot be judged),
// hub_busy (the hub is updating itself or restoring a backup), radio_down, no_update (Start with nothing newer found).
const char* ota_feed_request(Job job, uint64_t ieee);

// The setting for the lists not yet confirmed (IKEA, LEDVANCE): off by default, kept in NVS (sys_cfg/ota_extra).
bool ota_feed_extra_sources();
bool ota_feed_set_extra_sources(bool on);   // false: not saved, and not changed
