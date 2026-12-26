#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the /api/rules/<id> routes (the handlers of main/api_rules.cpp, cut out by sed): review F34, what a
# change that was refused answers, and long requests.
#   sh run.sh        build and run; exit code = number of mismatches
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../../main" && pwd)
AJ=$(cd "$H/../../../../zhac-components/components/arduinojson/src" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-ruleid.XXXXXX")
trap 'rm -rf "$W"' EXIT
grep '^static constexpr size_t kRequestMax = ' "$R/api_rules.cpp" > "$W/slice.inc"
for f in 'uint16_t parse_id_from_uri' 'esp_err_t send_json' 'bool uri_ends_with' \
         'esp_err_t send_change_refused' 'esp_err_t send_save_refused' 'bool read_request' \
         'esp_err_t handle_post_rules' 'esp_err_t handle_rules_item'; do
    sed -n "/^static $f(.*{\$/,/^}/p" "$R/api_rules.cpp" > "$W/part"
    test "$(grep -c '^}' "$W/part")" -eq 1   # the whole function, and only that one
    cat "$W/part" >> "$W/slice.inc"
done
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
g++ -std=c++17 -g -fsanitize=address,undefined -Wall -Wextra -Wno-unused-function -Wno-maybe-uninitialized -I"$W" -isystem "$AJ" -I"$R" "$H/harness.cpp" -o "$W/harness"
set +e
"$W/harness"
