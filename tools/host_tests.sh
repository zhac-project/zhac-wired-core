#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Every host test this firmware rests on, as CI runs them (review 2026-12-16 R20: CI built the firmware and ran
# none): test/host/run.sh (the suites cut out of main/), the CTest trees main/test/host and
# components/esp_zigbee_backend/test/host, and every CTest tree of the sibling zhac-components checkout (each
# directory under a component's test/, or test/ itself, that is a host tree, not an IDF test app or component).
#   sh tools/host_tests.sh        exit code = how many of those failed; each failure prints its log's tail
# Needs what the trees need: g++, cmake, OpenSSL's headers, Python's cryptography, ESP-IDF v6.0 (test/host/backup),
# and managed_components/georgik__lua (an IDF configure of this project downloads it). Builds outside the trees.
set -u
R=$(cd "$(dirname "$0")/.." && pwd)
C=${ZHAC_COMPONENTS:-$R/../zhac-components}
B=$(mktemp -d "${TMPDIR:-/tmp}/zhac-host-tests.XXXXXX")
trap 'rm -rf "$B"' EXIT
fails=0
if sh "$R/test/host/run.sh"; then echo "test/host: ok"; else echo "test/host: FAILED"; fails=$((fails + 1)); fi
for t in "$R"/main/test/* "$R"/components/*/test/* "$C"/components/*/test "$C"/components/*/test/*; do
    [ -f "$t/CMakeLists.txt" ] || continue
    grep -qE 'project\.cmake|idf_component_register' "$t/CMakeLists.txt" && continue
    n=$(printf '%s' "$t" | tr '/' '_')
    if cmake -S "$t" -B "$B/$n" > "$B/$n.log" 2>&1 && cmake --build "$B/$n" -j4 >> "$B/$n.log" 2>&1 &&
        ctest --test-dir "$B/$n" --output-on-failure >> "$B/$n.log" 2>&1; then
        echo "$t: ok"
    else
        echo "$t: FAILED"
        tail -n 40 "$B/$n.log"
        fails=$((fails + 1))
    fi
done
exit $fails
