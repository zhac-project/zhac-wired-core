// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// "Log to cloud" on the hub (spec 2026-10-06 cloud logs §4). See log_cloud.cpp.
#pragma once

#include <cstdint>

#include "log_cloud_core.h"

// Boot: takes the previous run's restart tail out of no-init RAM, starts a fresh one, reads the stored core
// dump's summary (if there is a dump) and allocates the backlog. Call from app_main after sys_state_init() and
// before log_ring_init(): the hook writes the tail from its first line.
void log_cloud_boot();

// The log hook's call for every line. It only copies, under a spinlock: it never sends, logs, allocates or
// blocks, so no line can re-enter it.
void log_cloud_capture(char level, const char* tag, const char* msg, int64_t up_us);

// Starts the uploader task; call once, after remote_client_init().
void log_cloud_start();

// settings.set changed the level: "off" empties the backlog at once.
void log_cloud_on_setting();

// Just before a planned esp_restart(): tells the next run why.
void log_cloud_planned_restart(logcloud::Planned p);

// Lines handed to the cloud link, and lines the backlog dropped, since the hub started.
void log_cloud_stats(uint32_t* sent, uint32_t* dropped);

// Why this boot started ("power_on", "panic", "task_wdt", "sw", ... see logcloud::reset_name), and the core dump
// summary (a JSON object) when this boot follows a crash, else nullptr. For /api/status.
const char* log_cloud_reset_reason();
const char* log_cloud_last_crash();

// The stored core dump (R9), for as long as it is in flash: true and *out filled when there is one; false and
// *out zeroed (present=false) when there is none or it was cleared. For WS system.crash.get and the download.
bool log_cloud_crash_info(logcloud::CrashInfo* out);

// WS system.crash.clear: erases the dump and forgets its summary, also for a cloud report that has not gone out.
// true = no dump is stored now (also when there was none); false = the flash erase failed and the dump stays.
bool log_cloud_crash_clear();

// On the main task, every few seconds: once log.tail has carried the crash to the link, marks it reported in NVS
// (the uploader may run on a PSRAM stack, which must not touch flash).
void log_cloud_tick();
