#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the WireGuard client file parser (components/wireguard_vpn/wg_conf.cpp): the REAL file, under ASan/UBSan.
#   sh run.sh        build and run; exit code = number of failed checks
set -e
H=$(cd "$(dirname "$0")" && pwd)
V=$(cd "$H/../../../components/wireguard_vpn" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-wg-conf.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
g++ -std=gnu++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -I"$V/include" \
    "$V/wg_conf.cpp" "$H/harness.cpp" -o "$W/harness"
"$W/harness"
