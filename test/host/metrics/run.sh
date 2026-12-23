#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of GET /metrics: the REAL main/api_metrics.cpp over the REAL metrics component (zhac-components), with
# stubs of the hub around them. Off in Settings = 404 and no numbers; on = the whole text, every line well-formed,
# no metric described twice.
#   sh run.sh        build and run; exit code = number of failed checks
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../.." && pwd)
M=$(cd "$R/../zhac-components/components/metrics" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-metrics.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
cp "$R/main/api_metrics.cpp" "$W/"   # out of main/, so that its includes find the stubs first
g++ -std=c++20 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I"$H/stubs" -I"$M/include" -I"$M/src" -I"$R/main" \
    "$H/harness.cpp" "$W/api_metrics.cpp" "$M/src/metrics.cpp" "$M/src/metrics_export_prometheus.cpp" -o "$W/harness"
set +e
"$W/harness"
