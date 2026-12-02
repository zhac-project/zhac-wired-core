#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the light `transition` entry points (spec 2026-12-02 §5): the real main/device_options.cpp over the
# fake NVS in ../nvs_fake and a fake device_shadow / pool, and the parser in main/transition_arg.h that the WebSocket,
# REST and group commands share. Pins: the bounds (0..6553.4 s, rounded to tenths), the option's round trip through
# NVS, `null` unsetting it, and a blob written before the option existed restoring as it was.
#   sh run.sh        build and run; exit code = number of mismatches
# Needs the sibling zhac-components checkout (headers, ArduinoJson), g++ and PATH=/usr/bin first.
set -e
H=$(cd "$(dirname "$0")" && pwd)
F=$(cd "$H/../nvs_fake" && pwd)
R=$(cd "$H/../../../main" && pwd)
C=$(cd "$H/../../../../zhac-components/components" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-transition.XXXXXX")
trap 'rm -rf "$W"' EXIT

cd "$W"
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
g++ -std=c++17 -g -fsanitize=address,undefined -Wall -Wextra -Werror \
    -I"$H/include" -I"$F/include" -I"$R" -I"$C/arduinojson/src" -I"$C/zap_common/include" \
    -I"$C/device_shadow/include" -I"$C/zigbee_mgr/include" -I"$C/zap_store/include" \
    "$R/device_options.cpp" "$F/nvs_fake.cpp" "$H/harness.cpp" -o harness
set +e
./harness
