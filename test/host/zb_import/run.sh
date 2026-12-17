#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the network import core (R2, roadmap section R2): main/zb_import_core.cpp parses and validates the
# normalised "ZHAC network import v1" JSON, builds the preview reply and turns imported devices into ZapDevice
# records. Pure C++ over ArduinoJson: the REAL file is compiled, no stubs. Under ASan/UBSan.
#   sh run.sh        build and run; exit code = number of failed checks
# Needs the sibling zhac-components checkout next to this repo and g++.
set -e
H=$(cd "$(dirname "$0")" && pwd)
Z=$(cd "$H/../../../.." && pwd)
R=$Z/zhac-wired-core/main
C=$Z/zhac-components/components
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-zb-import.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
FLAGS="-std=gnu++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -Wno-maybe-uninitialized
       -I$R -isystem $C/arduinojson/src -I$C/zap_common/include -I$C/ws_server/include"
g++ $FLAGS -c "$R/zb_import_core.cpp" -o "$W/core.o"
g++ $FLAGS -c "$H/harness.cpp" -o "$W/harness.o"
g++ $FLAGS "$W/core.o" "$W/harness.o" -o "$W/harness"
"$W/harness"
