#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the network import (R2, roadmap section R2): main/zb_import_core.cpp parses and validates the
# normalised "ZHAC network import v1" JSON and the apply request, builds the preview reply, turns imported devices
# into ZapDevice records, runs the apply in its order and builds the open backup export; the stage codec in
# components/esp_zigbee_backend/include/zb_import_stage.h. Pure C++ over ArduinoJson: the REAL files are compiled;
# the apply's stage and mark go through the fake NVS of ../nvs_fake. Under ASan/UBSan.
#   sh run.sh        build and run; exit code = number of failed checks
# Needs the sibling zhac-components checkout next to this repo (ZHAC_COMPONENTS overrides) and g++.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../../main" && pwd)
B=$(cd "$H/../../../components/esp_zigbee_backend/include" && pwd)
C=${ZHAC_COMPONENTS:-$(cd "$H/../../../../zhac-components/components" && pwd)}
F=$H/../nvs_fake
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-zb-import.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
FLAGS="-std=gnu++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -Wno-maybe-uninitialized
       -I$R -I$B -isystem $C/arduinojson/src -I$C/zap_common/include
       -I$C/ws_server/include -I$F/include"
g++ $FLAGS -c "$R/zb_import_core.cpp" -o "$W/core.o"
g++ $FLAGS -c "$F/nvs_fake.cpp" -o "$W/nvs_fake.o"
g++ $FLAGS -c "$H/harness.cpp" -o "$W/harness.o"
g++ $FLAGS "$W/core.o" "$W/nvs_fake.o" "$W/harness.o" -o "$W/harness"
"$W/harness"
