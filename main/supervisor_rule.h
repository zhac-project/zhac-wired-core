// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The supervisor's verdicts (supervisor.cpp). Pure, host-checked in test/host/supervisor.
//
// A component silent for kStallUs is stalled, and the supervisor restarts the hub. Its restarts are counted in a row
// in no-init RAM (no flash wear; a power-on clears them); after kMaxRestarts it restarts nothing more and says why,
// so a stall that comes back after every start leaves a hub that runs, not one that restarts for ever (review
// 2026-12-16 R15). A boot that runs kSettledUs ends the run.
#pragma once
#include <cstdint>

namespace supervisor_rule {

constexpr uint32_t kMagic       = 0x5AFE5170;
constexpr uint32_t kMaxRestarts = 3;
constexpr int64_t  kStallUs     = 3 * 60 * 1000000LL;
constexpr int64_t  kSettledUs   = 10 * 60 * 1000000LL;

constexpr uint32_t count_at_boot(uint32_t magic, uint32_t stored) { return magic == kMagic ? stored : 0; }
constexpr bool     may_restart(uint32_t count) { return count < kMaxRestarts; }
constexpr bool     settled(int64_t uptime_us) { return uptime_us >= kSettledUs; }
// `seen_us`: when the component last showed it runs (esp_timer); 0 = not running, nothing to watch.
constexpr bool     stalled(int64_t seen_us, int64_t now_us) { return seen_us && now_us - seen_us > kStallUs; }

}  // namespace supervisor_rule
