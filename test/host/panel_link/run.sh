#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the wall panels on the hub (main/panel_core.cpp, main/panel_link.cpp, spec 2026-12-31), under ASan/UBSan:
#   main/test/host/test_panel_core.cpp   the protocol alone, with garbled frames
#   server_test.cpp                      the panels' server on ESP-IDF's own web server over 127.0.0.1: four panels at once,
#                                        tokens, commands, off and on, a storm of events. Once with ESP-IDF v6.0's server
#                                        (P4) and once with v6.1's (S31) when that tree is there: they differ in who is
#                                        called after the handshake
#   sh run.sh        exit code = how many of them failed; LOG=1 shows the hub's log; SAN=thread for ThreadSanitizer
# Needs what tfpsa.sh needs, the sibling zhac-components checkout, and the ports 8090 and 18090 free.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../../main" && pwd)
C=${ZHAC_COMPONENTS:-$(cd "$R/../../zhac-components" && pwd)}/components
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-panels.XXXXXX")
trap 'rm -rf "$W"' EXIT
. "$H/../tfpsa.sh"   # IDF, T, L
INC="-I$H/stubs -isystem $H/../nvs_fake/include -I$R -isystem $C/arduinojson/src"
for c in device_cmd device_shadow event_bus ha_bridge zap_common zhc_adapter zigbee_mgr; do INC="$INC -I$C/$c/include"; done
HA=$(find "$C/ha_bridge" -name ha_discovery.cpp -not -path '*/test/*')
OPT="-g -O1 -fno-omit-frame-pointer -fsanitize=${SAN:-address,undefined}"
[ -n "$SAN" ] || OPT="$OPT -fno-sanitize-recover=undefined"
# -Wno-maybe-uninitialized: as hub_link/run.sh.
CXX="g++ -std=gnu++23 $OPT -Wall -Wextra -Werror -Wno-maybe-uninitialized -Wno-missing-field-initializers $INC"
r=0
$CXX -c "$R/panel_core.cpp" -o "$W/core.o" & a=$!
$CXX -c "$HA" -o "$W/ha.o" & b=$!
$CXX -c "$R/test/host/test_panel_core.cpp" -o "$W/test.o" & c=$!
$CXX -c "$H/../nvs_fake/nvs_fake.cpp" -o "$W/nvs.o"
wait $a; wait $b; wait $c
$CXX "$W/test.o" "$W/core.o" "$W/ha.o" -o "$W/core"
"$W/core" > "$W/out" || r=1
grep -v "^PASS" "$W/out" || true
for V in "$IDF" "$(dirname "$(dirname "$IDF")")/v6.1-beta1/esp-idf"; do
    S=$V/components/esp_http_server
    [ -d "$S/src" ] || continue
    N=
    case "$V" in *v6.1*) N=-DIDF_6_1 ;; esac
    echo "== ESP-IDF's web server of $(basename "$(dirname "$V")")"
    HI="$N -isystem $S/include -isystem $V/components/http_parser -isystem $T/include -isystem $T/drivers/builtin/include"
    for f in "$S"/src/*.c "$S"/src/util/*.c "$V"/components/http_parser/http_parser.c; do
        # shellcheck disable=SC2086
        gcc -std=gnu17 -D_GNU_SOURCE $OPT -w -I"$H/stubs" $HI -I"$S/src/util" -I"$S/src/port/esp32" -c "$f" -o "$W/idf_$(basename "$f" .c).o"
    done
    # shellcheck disable=SC2086
    $CXX $HI -c "$R/panel_link.cpp" -o "$W/link.o" && $CXX $HI "$H/server_test.cpp" "$W/link.o" "$W/core.o" "$W/ha.o" "$W/nvs.o" "$W"/idf_*.o "$L/libtfpsa.a" -pthread -o "$W/server"
    timeout 120 "$W/server" || r=$((r + 1))
done
exit $r
