// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The supervisor (supervisor.cpp) restarted the hub after every 3-minute stall, without end: a stall that comes
// back after each start restarted the hub every few minutes for ever (review 2026-12-16 R15). Its restarts are
// counted in a row now, and it stops after kMaxRestarts; a boot that runs 10 minutes ends the run.
#include "supervisor_rule.h"

#include <cstdio>

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

int main() {
    using namespace supervisor_rule;
    expect("a power-on (no-init RAM without the magic) starts at 0", count_at_boot(0x12345678, 7, false) == 0);
    expect("after the supervisor's own restart the count is kept", count_at_boot(kMagic, 2, false) == 2);
    expect("a power-on or brownout reset clears it though the RAM kept the magic (final review #6)",
           count_at_boot(kMagic, 2, true) == 0);
    expect("a count past the cap is no count (corrupt RAM): 0", count_at_boot(kMagic, kMaxRestarts + 1, false) == 0);
    expect("restarts 1-3 are allowed", may_restart(0) && may_restart(1) && may_restart(2));
    expect("a fourth stall in a row restarts nothing", !may_restart(3) && !may_restart(200));
    expect("the count ends after 10 minutes of run time with every watched part answering",
           run_over(kSettledUs, 0) && run_over(kSettledUs, kHealthyUs) && !run_over(kSettledUs - 1, 0));
    expect("not while a part has been silent over a minute: a stall that began late still counts (final review #5)",
           !run_over(kSettledUs, kHealthyUs + 1) && !run_over(10 * kSettledUs, kStallUs));
    expect("a component never seen (0) is not stalled", !stalled(0, 10 * kStallUs));
    expect("silent 3 minutes: not yet; longer: stalled",
           !stalled(1000, 1000 + kStallUs) && stalled(1000, 1000 + kStallUs + 1));
    expect("a round that comes late is no pause; the whole hub standing still is", !paused(1000, 1000 + 15 * 1000000LL) && paused(1000, 1000 + 190 * 1000000LL));
    std::printf("%s\n", g_fail ? "FAILED" : "ALL PASSED");
    return g_fail;
}
