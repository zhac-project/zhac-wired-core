#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the device update commands (main/ws_bridge.cpp, R10): device.ota.get answers the `ota` object and the
# engine's session, device.ota.check / start queue a job and pass its refusal on as the code, device.ota.policy.set turns
# the page's "HH:MM" strings into the options and says bad_policy / bad_window, and the cloud link (REMOTE_VIRTUAL_FD) is
# told local_only for the update policy keys of device.options.set and for settings.set's ota_extra_feeds, while the same
# calls from the hub's own page go through.
#   sh run.sh                  build and run; exit code = number of mismatches (ASan/UBSan abort = non-zero too)
#   MUTANT=<name> sh run.sh    same, after breaking ONE line in the work copy (never in the repo), to show the
#                              harness can fail: remote_policy remote_extra no_window_check
#                              check_start_swapped session_always
#   WS_SRC=<file> sh run.sh    the same checks against another ws_bridge.cpp (a RED run: `git show <rev>:main/ws_bridge.cpp`)
# The code under test is cut verbatim out of main/ws_bridge.cpp by sed (send_err, parse_ieee, reply_ok_or_err, reply_data,
# ota_fields, the device.ota.* commands, cmd_device_options_set, cmd_settings_set); JsonWriter, psram_json.h, ota_json.h,
# ota_policy_core.h, ota_feed_core.cpp and ArduinoJson are the real files. Only the neighbours are fakes (harness.cpp): the
# allocator, the reply sink, the update worker's request, the table, the engine's session, the options store and the
# settings. Needs the sibling zhac-components checkout next to this repo and g++ (PATH=/usr/bin first, set below).
set -e
H=$(cd "$(dirname "$0")" && pwd)
Z=$(cd "$H/../../../.." && pwd)
R=$Z/zhac-wired-core/main
C=$Z/zhac-components/components
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-device-ota-ws.XXXXXX")
trap 'rm -rf "$W"' EXIT
cp "$H/esp_heap_caps.h" "$H/slice_tu.cpp" "$H/harness.cpp" "$W/"

# the real functions, one at a time (a one-line signature, optionally after __attribute__((noinline)), closing brace in column 0)
WSB=${WS_SRC:-$R/ws_bridge.cpp}
: > "$W/ws_slice.inc"
for f in send_err parse_ieee reply_ok_or_err reply_data ota_fields cmd_device_ota_get ota_job cmd_device_ota_check cmd_device_ota_start cmd_device_ota_policy_set \
         cmd_device_options_set cmd_settings_set; do
    sed -n "/^\\(__attribute__((noinline)) \\)\\{0,1\\}static [a-z_0-9]* $f(.*{\$/,/^}/p" "$WSB" > "$W/$f.part"
    test "$(wc -l < "$W/$f.part")" -gt 2          # the slice found the whole function
    test "$(grep -c '^}' "$W/$f.part")" -eq 1     # and only that function
    cat "$W/$f.part" >> "$W/ws_slice.inc"
    echo >> "$W/ws_slice.inc"
    rm "$W/$f.part"
done

mutate() {   # mutate <file> <sed expression>: fails unless the file really changed
    cp "$W/$1" "$W/$1.orig"
    sed -i "$2" "$W/$1"
    if cmp -s "$W/$1" "$W/$1.orig"; then echo "mutant did not apply" >&2; exit 99; fi
    rm "$W/$1.orig"
}
case "${MUTANT:-}" in
    "") ;;
    remote_policy)         mutate ws_slice.inc 's/if (fd == REMOTE_VIRTUAL_FD \&\& otapol::policy_keys_present(doc\["args"\]))/if (false)/' ;;
    remote_extra)          mutate ws_slice.inc 's/if (fd == REMOTE_VIRTUAL_FD \&\& !doc\["args"\]\["ota_extra_feeds"\].isNull())/if (false)/' ;;
    no_window_check)       mutate ws_slice.inc 's/default: send_err(fd, id, "bad_window"); return;/default: break;/' ;;
    check_start_swapped)   mutate ws_slice.inc 's/Job::Start/Job::Check/' ;;
    session_always)        mutate ws_slice.inc 's/ota_fields(data.to<JsonObject>(), ieee, true);/ota_fields(data.to<JsonObject>(), ieee, false);/' ;;
    *) echo "unknown MUTANT" >&2; exit 98 ;;
esac

cd "$W"
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
# -Wno-maybe-uninitialized: GCC 15 false positive in ArduinoJson 7.4.3 (CollectionIterator default constructor)
INC="-I. -isystem $C/arduinojson/src -I$R -I$C/ws_server/include -I$C/device_shadow/test/host/stubs -I$C/remote_client/include"
FLAGS="-std=gnu++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-maybe-uninitialized $INC"
g++ $FLAGS -c slice_tu.cpp -o slice_tu.o
g++ $FLAGS -c harness.cpp -o harness.o
g++ $FLAGS -c "$R/ota_feed_core.cpp" -o ota_feed_core.o
g++ $FLAGS slice_tu.o harness.o ota_feed_core.o -o harness
set +e
./harness
rc=$?
exit $rc
