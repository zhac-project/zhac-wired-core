#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of ws_bridge.cpp's zigbee.settings.set: a new network key or another channel for the running network; and zigbee.channel_scan.
# The steps themselves: components/esp_zigbee_backend/test/host/test_net_change.cpp.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../.." && pwd)
C=${ZHAC_COMPONENTS:-$R/../zhac-components}/components
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
sed -n '/^static void cmd_zigbee_settings_set/,/^}/p; /^static void cmd_zigbee_channel_scan/,/^}/p' "$R/main/ws_bridge.cpp" > "$W/slice.inc"
${CXX:-g++} -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$W" -I"$C/arduinojson/src" \
    -I"$R/components/esp_zigbee_backend/include" "$H/harness.cpp" -o "$W/t"
"$W/t"
