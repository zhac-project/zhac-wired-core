#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the setup access point rule (components/wifi_hosted/include/ap_policy.h): review 2026-11-09 WN-01, WN-02.
#   sh run.sh        build and run; exit code = number of mismatches
set -e
H=$(cd "$(dirname "$0")" && pwd)
I=$(cd "$H/../../../components/wifi_hosted/include" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-appolicy.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
g++ -std=c++17 -g -fsanitize=address,undefined -Wall -Wextra -I"$I" "$H/harness.cpp" -o "$W/harness"
set +e
"$W/harness"
