#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the device's row (main/ws_bridge.cpp): device.list for the hub page, device.list in pages of 8 KB for the
# remote link, and the pushes device.added and device.renamed all carry the same one -- with the device's name, and with
# `offline`. The REAL functions are cut out of main/ws_bridge.cpp by sed; the pool, the adapter and the senders are fakes
# (harness.cpp). Under ASan/UBSan.
#   sh run.sh        build and run; exit code 0 = every check passed. WS_SRC=<file>: another ws_bridge.cpp
# Needs the sibling zhac-components checkout next to this repo and g++.
set -e
H=$(cd "$(dirname "$0")" && pwd)
Z=$(cd "$H/../../../.." && pwd)
R=$(cd "$H/../../.." && pwd)
C=$Z/zhac-components/components
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-device-row.XXXXXX")
trap 'rm -rf "$W"' EXIT
WSB=${WS_SRC:-$R/main/ws_bridge.cpp}
grep -q '^    event_bus_subscribe(EventType::DEVICE_JOIN, on_device_join);' "$WSB" || { echo "on_device_join is not subscribed" >&2; exit 97; }
grep -q '^        ws_push_device("device.renamed", ieee);' "$R/main/main.cpp" || { echo "a rename is not pushed" >&2; exit 97; }
: > "$W/ws_slice.inc"
for f in send_err parse_ieee device_row device_list_page cmd_device_list push_listeners ws_push_device on_device_join; do
    sed -n "/^\(static \)\{0,1\}[a-z_0-9]* $f(.*{\$/,/^}/p" "$WSB" > "$W/part"
    test "$(wc -l < "$W/part")" -gt 2          # the slice found the whole function
    test "$(grep -c '^}' "$W/part")" -eq 1     # and only that function
    cat "$W/part" >> "$W/ws_slice.inc"
done

export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
INC="-I$W -I$H/../device_get -isystem $C/arduinojson/src -I$R/main -I$C/device_shadow/test/host/stubs"
INC="$INC -I$C/ws_server/include -I$R/components/esp_zigbee_backend/include"
for c in zap_common zhc_adapter zigbee_mgr event_bus; do INC="$INC -I$C/$c/include"; done
# shellcheck disable=SC2086
g++ -DCONFIG_ZHAC_ESP_ZIGBEE=1 -std=gnu++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Wall -Wextra -Wno-maybe-uninitialized $INC "$H/harness.cpp" -o "$W/harness"
"$W/harness"
