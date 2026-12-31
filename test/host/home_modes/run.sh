#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the Home device (main/home_modes.cpp): a write, a save that changes the modes, a restart, a stored setup
# that cannot be read. Over the fake NVS and a small shadow. Under ASan/UBSan.
#   sh run.sh        build and run; exit code = number of mismatches
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../../main" && pwd)
C=${ZHAC_COMPONENTS:-$R/../../zhac-components}/components
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-homemodes.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
INC="-I$R -I$H/../nvs_fake/include -I$H/../options_transition/include -isystem $C/arduinojson/src"
for c in zap_common zhc_adapter device_cmd device_shadow simple_rules rule_store event_bus; do INC="$INC -I$C/$c/include"; done
# shellcheck disable=SC2086
g++ -std=gnu++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-maybe-uninitialized \
    $INC "$H/harness.cpp" "$H/../nvs_fake/nvs_fake.cpp" "$R/home_modes.cpp" "$R/home_modes_config.cpp" "$R/user_io_config.cpp" -o "$W/harness"
set +e
"$W/harness"
