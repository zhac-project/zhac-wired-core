#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the device timers' glue (main/device_timer.cpp, spec 2026-12-03 device timers, SDD ruling R4): the
# pre-hook's answers, the task's fires, publishes and saves, a restart from NVS, a leave. The REAL device_timer.cpp is
# copied from main/ and included whole by harness.cpp, with the real device_timer_core.cpp; only the neighbours are
# fakes (stubs/, harness.cpp), and each of them aborts when it is called under the timer mutex.
#   sh run.sh                  build and run; exit code 0 = every check passed (sh run.sh -v: the glue's log too)
#   MUTANT=<name> sh run.sh    same, after breaking ONE line in the work copy of device_timer.cpp (never in the repo),
#                              to show the harness can fail: own_not_marked | ep_cancels | gone_republished |
#                              leave_forgets_all | on_before_save | wait_only_saves
# Needs the sibling zhac-components checkout next to this repo (ZHAC_COMPONENTS overrides) and g++.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../.." && pwd)
C=${ZHAC_COMPONENTS:-$(cd "$R/../zhac-components/components" && pwd)}
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-device-timer-glue.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++

cp "$R/main/device_timer.cpp" "$W/device_timer.cpp"
mutate() {   # mutate <sed expression>: fails unless the copy really changed
    cp "$W/device_timer.cpp" "$W/device_timer.cpp.orig"
    sed -i "$1" "$W/device_timer.cpp"
    if cmp -s "$W/device_timer.cpp" "$W/device_timer.cpp.orig"; then echo "mutant did not apply" >&2; exit 99; fi
    rm "$W/device_timer.cpp.orig"
}
case "${MUTANT:-}" in
    "") ;;
    own_not_marked)   mutate '/^void fire(/,/^}/s/Own own;/(void)0;/' ;;           # a fire counts as another client's write
    ep_cancels)       mutate 's/if (ep != 0) return false;/(void)ep;/' ;;                 # a group's fan-out cancels
    gone_republished) mutate 's/if (!present(g.ieee)) continue;/(void)present;/' ;;   # "" written into a removed device
    leave_forgets_all) mutate 's/s_core.forget_ons(ieee);/s_core.forget(ieee);/' ;;      # a rejoin loses its OFF (I5.1)
    on_before_save)   mutate 's/if (!saved_now()) {/if (false \&\& !saved_now()) {/' ;;                       # the ON goes out unsaved (R02)
    wait_only_saves)  mutate '/^void restore_when_ready(/,/^}/s/wait(); pass();/wait(); sync();/' ;;   # new timers wait for the restore (R10)
    *) echo "unknown MUTANT" >&2; exit 98 ;;
esac

INC="-I$W -I$H/stubs -I$R/main -I$C/arduinojson/src"
for c in device_cmd device_shadow event_bus ha_bridge zap_common zhc_adapter zigbee_mgr; do
    INC="$INC -I$C/$c/include"
done
# shellcheck disable=SC2086
g++ -std=gnu++20 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror \
    -pthread $INC "$H/harness.cpp" "$R/main/device_timer_core.cpp" -o "$W/harness"
"$W/harness" "$@"
