#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the events between hubs (spec 2026-12-30): main/hub_link_core.cpp, several hubs run against each other on
# a pretended network that loses requests and answers, moves addresses, restarts hubs and plays old messages again. The
# HMAC is the firmware's (PSA). Under ASan/UBSan.
# Also main/hub_link_post.cpp, the one POST, over real sockets on 127.0.0.1.
#   sh run.sh        build and run; exit code = number of mismatches
# Needs what tfpsa.sh needs and the sibling zhac-components checkout (ArduinoJson).
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../../main" && pwd)
C=${ZHAC_COMPONENTS:-$R/../../zhac-components}
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-hublink.XXXXXX")
trap 'rm -rf "$W"' EXIT
. "$H/../tfpsa.sh"   # T, L
# -Wno-maybe-uninitialized: g++ with ASan sees one in ArduinoJson's empty iterator.
CXX="g++ -std=gnu++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror
    -Wno-maybe-uninitialized -I$R"
$CXX "$H/post_test.cpp" "$R/hub_link_post.cpp" -pthread -o "$W/post"
$CXX -isystem "$C/components/arduinojson/src" -isystem "$T/include" -isystem "$T/drivers/builtin/include" \
    "$H/harness.cpp" "$R/hub_link_core.cpp" "$L/libtfpsa.a" -o "$W/harness"
r=0
"$W/post" || r=$?
"$W/harness" || r=$((r + $?))
exit $r
