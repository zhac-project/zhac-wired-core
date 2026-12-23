#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of Re-interview (esp_zb_interview.cpp zb_interview_trigger: the device page's button, REST, the cloud): the
# values the device no longer has are forgotten, and it is configured again. The REAL functions and the queue record
# are cut out of the live file by sed; the pool, the queue, the shadow and the adapter are fakes. (Its values were
# once cleared in zhac-components zigbee_mgr/zigbee_interview.cpp, which no firmware compiles.)
#   sh run.sh        build and run; exit code = number of failed checks
#   MUTANT=<name> sh run.sh    the same after breaking one line of the work copy: no_forget known_too
#                    live_too forget_first no_configure
set -e
H=$(cd "$(dirname "$0")" && pwd)
B=$(cd "$H/../../../components/esp_zigbee_backend" && pwd)
C=$(cd "$H/../../../../zhac-components/components" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-reinterview.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
sed -n '/^struct JoinReq {/,/^};/p' "$B/esp_zb_interview.cpp" > "$W/join_req.inc"
sed -n -e '/^static void forget_[a-z]*_values(/,/^}/p' -e '/^bool zb_interview_trigger(/,/^}/p' "$B/esp_zb_interview.cpp" > "$W/slice.inc"
test "$(wc -l < "$W/join_req.inc")" -gt 5   # the slices found the whole struct and the whole functions
test "$(wc -l < "$W/slice.inc")" -gt 10
cp "$W/slice.inc" "$W/orig.inc"
case "${MUTANT:-}" in
    "") ;;
    no_forget)    sed -i '/^    forget_outdated_values(/d' "$W/slice.inc" ;;
    known_too)    sed -i 's/ || zhac_adapter_key_known(.*)) continue;/) continue;/' "$W/slice.inc" ;;
    live_too)     sed -i 's/a\[i\]\.ts != 0 || //' "$W/slice.inc" ;;
    forget_first) sed -i -e '/^    forget_outdated_values(/d' -e 's/^    if (xQueueSendToFront(/    forget_outdated_values(snap);\n&/' "$W/slice.inc" ;;
    no_configure) sed -i 's/configure_again(d)/(void)d/' "$W/slice.inc" ;;
    *) echo "unknown MUTANT" >&2; exit 98 ;;
esac
if [ -n "${MUTANT:-}" ] && cmp -s "$W/slice.inc" "$W/orig.inc"; then echo "mutant did not apply" >&2; exit 99; fi
g++ -std=c++20 -g -fsanitize=address,undefined -Wall -Wextra -I"$W" -I"$B" -I"$C/device_shadow/test/host/stubs" \
    -I"$C/device_shadow/include" -I"$C/zhc_adapter/include" -I"$C/zap_common/include" "$H/harness.cpp" -o "$W/harness"
set +e
"$W/harness"
