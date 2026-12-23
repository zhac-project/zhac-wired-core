#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of WS device.get (main/ws_bridge.cpp, z2m parity C2 fix round 1): a device with 255 keys of 47
# characters and 95-byte texts gets its whole document; out of memory gets an error, never JSON cut at a fixed
# buffer. The REAL cmd_device_get is cut out of main/ws_bridge.cpp by sed (with send_err and parse_ieee); its
# neighbours are fakes (harness.cpp). Under ASan/UBSan. R8: also the `link` object (link_fields: statistics the hub holds
# for a Zigbee device, keys left out until a frame / a poll supplies them, none for a hub-local device). R10: also `ota`
# (ota_fields over ota_json.h: what the update table and the engine hold for a Zigbee device, none for a hub-local one).
#   sh run.sh                  build and run; exit code 0 = every check passed
#   MUTANT=fixed_buffer sh run.sh   the reply serialised into a fixed 16 KB buffer, as before: must fail
#   MUTANT=label32 sh run.sh        the model / vendor label buffers 32 bytes, as before Task 66: must fail
# Needs the sibling zhac-components checkout next to this repo and g++.
set -e
H=$(cd "$(dirname "$0")" && pwd)
Z=$(cd "$H/../../../.." && pwd)
R=$Z/zhac-wired-core/main
C=$Z/zhac-components/components
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-device-get.XXXXXX")
trap 'rm -rf "$W"' EXIT
cp "$H/esp_heap_caps.h" "$H/slice_tu.cpp" "$H/harness.cpp" "$W/"

WSB=${WS_SRC:-$R/ws_bridge.cpp}
# the browsers and the cloud hear of a dropped value only through this handler
grep -q '^    event_bus_subscribe(EventType::ATTR_REMOVED, on_attr_removed,' "$WSB" || { echo "on_attr_removed is not subscribed" >&2; exit 97; }
: > "$W/ws_slice.inc"
for f in send_err parse_ieee support_fields link_fields ota_fields cmd_device_get on_zcl_attr on_attr_removed; do
    sed -n "/^static [a-z_0-9]* $f(.*{\$/,/^}/p" "$WSB" > "$W/$f.part"
    test "$(wc -l < "$W/$f.part")" -gt 4          # the slice found the whole function
    test "$(grep -c '^}' "$W/$f.part")" -eq 1     # and only that function
    cat "$W/$f.part" >> "$W/ws_slice.inc"
    echo >> "$W/ws_slice.inc"
    rm "$W/$f.part"
done

case "${MUTANT:-}" in
    "") ;;
    fixed_buffer)
        cp "$W/ws_slice.inc" "$W/orig.inc"
        sed -i 's/^    const size_t cap = measureJson(out) + 1;$/    const size_t cap = 16 * 1024;/' "$W/ws_slice.inc"
        if cmp -s "$W/ws_slice.inc" "$W/orig.inc"; then echo "mutant did not apply" >&2; exit 99; fi ;;
    label32)
        cp "$W/ws_slice.inc" "$W/orig.inc"
        sed -i 's/kDeviceLabelCap\]/32]/g' "$W/ws_slice.inc"
        if cmp -s "$W/ws_slice.inc" "$W/orig.inc"; then echo "mutant did not apply" >&2; exit 99; fi ;;
    *) echo "unknown MUTANT" >&2; exit 98 ;;
esac

cd "$W"
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
INC="-I. -isystem $C/arduinojson/src -I$R -I$C/ws_server/include -I$C/device_shadow/test/host/stubs"
INC="$INC -I$Z/zhac-wired-core/components/esp_zigbee_backend/include"   # esp_zb_linkstat.h, zb_link_stats.h (R8)
for c in device_shadow zap_common zhc_adapter zigbee_mgr event_bus; do INC="$INC -I$C/$c/include"; done
FLAGS="-DCONFIG_ZHAC_ESP_ZIGBEE=1 -std=gnu++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-maybe-uninitialized $INC"
g++ $FLAGS -c slice_tu.cpp -o slice_tu.o
g++ $FLAGS -c harness.cpp -o harness.o
g++ $FLAGS -c "$R/ota_feed_core.cpp" -o ota_feed_core.o   # R10: feed_for, the table's helpers
g++ $FLAGS slice_tu.o harness.o ota_feed_core.o -o harness
set +e
./harness
