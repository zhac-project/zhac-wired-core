// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The supervisor's verdicts (supervisor.cpp). Pure, host-checked in test/host/supervisor.
//
// A component silent for kStallUs is stalled, and the supervisor restarts the hub. Its restarts are counted in a row
// in no-init RAM (no flash wear; a power-on or brownout reset clears them, RAM kept or not); after kMaxRestarts it
// restarts nothing more and says why, so a stall that comes back after every start leaves a hub that runs, not one
// that restarts for ever (review 2026-12-16 R15). A boot that runs kSettledUs with every watched part answering
// within kHealthyUs ends the run: uptime alone would clear the count under a stall that began late, and such a hub
// would restart every ten minutes for ever (round B final review #5).
#pragma once
#include <cstdint>

namespace supervisor_rule {

constexpr uint32_t kMagic       = 0x5AFE5170;
constexpr uint32_t kMaxRestarts = 3;
constexpr int64_t  kStallUs     = 3 * 60 * 1000000LL;
constexpr int64_t  kSettledUs   = 10 * 60 * 1000000LL;
constexpr int64_t  kHealthyUs   = 60 * 1000000LL;   // the web probe answers every 30 s, the radio and the pump each second

// `power_on`: the reset reason is a power-on or a brownout. A count past the cap is corrupt RAM, not a count.
constexpr uint32_t count_at_boot(uint32_t magic, uint32_t stored, bool power_on) {
    return magic == kMagic && !power_on && stored <= kMaxRestarts ? stored : 0;
}
constexpr bool     may_restart(uint32_t count) { return count < kMaxRestarts; }
// `longest_silence_us`: the longest any watched part has gone without answering (0: all answer).
constexpr bool     run_over(int64_t uptime_us, int64_t longest_silence_us) {
    return uptime_us >= kSettledUs && longest_silence_us <= kHealthyUs;
}
// Between two rounds of the supervisor, which are 5 s apart. So long a gap means that the hub as a whole stood still (on
// Linux: a paused container), and nobody could answer. A board never sees one: its watchdog ends it after 10 s.
constexpr bool     paused(int64_t last_round_us, int64_t now_us) { return now_us - last_round_us > 30 * 1000000LL; }
// `seen_us`: when the component last showed it runs (esp_timer); 0 = not running, nothing to watch.
constexpr bool     stalled(int64_t seen_us, int64_t now_us) { return seen_us && now_us - seen_us > kStallUs; }

}  // namespace supervisor_rule
