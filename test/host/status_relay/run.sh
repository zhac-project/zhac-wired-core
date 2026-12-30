#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of ws_bridge.cpp's `status` answer: what the hub's own page sees and the cloud link does not.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../.." && pwd)
C=${ZHAC_COMPONENTS:-$R/../zhac-components}/components
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
sed -n '/^static void cmd_status/,/^}/p' "$R/main/ws_bridge.cpp" > "$W/slice.inc"
${CXX:-g++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$W" -I"$C/arduinojson/src" "$H/harness.cpp" -o "$W/t"
"$W/t"
