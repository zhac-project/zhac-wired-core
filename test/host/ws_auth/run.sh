#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the hub's API version (R5): the WS `auth` reply names it at BOTH auth sites (first sign-in, and "signed
# in already / sign-in off") as {"id":N,"ok":true,"data":{"api_version":"1.0"}}, the refusals (`auth failed`, `auth
# required`) stay as they were, and api_status_fill (signed-in /api/status and WS status) names it too.
#   sh run.sh                  build and run; exit code = number of mismatches (ASan/UBSan abort = non-zero too)
#   MUTANT=<name> sh run.sh    same, after breaking ONE line in the work copy (never in the repo), to show the
#                              harness can fail: first_site second_site
#   WS_SRC=<file> sh run.sh    the same checks against another ws_bridge.cpp (a RED run: `git show <rev>:main/ws_bridge.cpp`)
#   STATUS_SRC=<file> sh run.sh  the same, for the api_status.cpp line
# The code under test is cut verbatim out of main/ws_bridge.cpp by sed (send_err, reply_ok_or_err, reply_auth_ok,
# parse_ieee, dispatch_envelope); the command functions dispatch_envelope calls are counting stubs (cmd_stubs.inc,
# made from the slice). JsonWriter and ArduinoJson are the real headers. Only the neighbours are fakes (harness.cpp):
# the reply sink, the signed-in sockets, the token. Needs the sibling checkout (zhac-components) next to this repo,
# g++, and PATH=/usr/bin first (set below).
set -e
H=$(cd "$(dirname "$0")" && pwd)
Z=$(cd "$H/../../../.." && pwd)
R=$Z/zhac-wired-core/main
C=$Z/zhac-components/components
AJ=$C/arduinojson/src
WS=$C/ws_server/include
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-ws-auth.XXXXXX")
trap 'rm -rf "$W"' EXIT
cp "$H/slice_tu.cpp" "$H/harness.cpp" "$W/"

# the real code, one function at a time (single-line signatures, closing brace in column 0)
WSB=${WS_SRC:-$R/ws_bridge.cpp}
: > "$W/ws_slice.inc"
: > "$W/cmd_stubs.inc"
for f in send_err reply_ok_or_err reply_auth_ok parse_ieee dispatch_envelope; do
    sed -n "/^static [a-z_0-9]* $f(.*{\$/,/^}/p" "$WSB" > "$W/$f.part"
    test "$(wc -l < "$W/$f.part")" -gt 4          # the slice found the whole function
    test "$(grep -c '^}' "$W/$f.part")" -eq 1     # and only that function
    cat "$W/$f.part" >> "$W/ws_slice.inc"
    echo >> "$W/ws_slice.inc"
    if [ "$f" = dispatch_envelope ]; then         # every command it can call: a stub that counts the call
        for c in $(grep -o 'cmd_[a-z_0-9]*' "$W/$f.part" | sort -u); do
            echo "template <typename... A> static void $c(A&&...) { g_cmds++; }" >> "$W/cmd_stubs.inc"
        done
    fi
    rm "$W/$f.part"
done

mutate() {   # mutate <file> <sed expression>: fails unless the file really changed
    cp "$W/$1" "$W/$1.orig"
    sed -i "$2" "$W/$1"
    if cmp -s "$W/$1" "$W/$1.orig"; then echo "mutant did not apply" >&2; exit 99; fi
    rm "$W/$1.orig"
}
case "${MUTANT:-}" in
    "") ;;
    first_site)  mutate ws_slice.inc 's/^\( *\)reply_auth_ok(fd, id);/\1reply_ok_or_err(fd, id, true, nullptr);/' ;;
    second_site) mutate ws_slice.inc '/strcmp(cmd, "auth") *== 0) {/s/reply_auth_ok(fd, id)/reply_ok_or_err(fd, id, true, nullptr)/' ;;
    *) echo "unknown MUTANT" >&2; exit 98 ;;
esac

cd "$W"
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
# -Wno-maybe-uninitialized: GCC 15 false positive in ArduinoJson 7.4.3 (CollectionIterator default constructor)
# -Wno-unused-function: reply_ok_or_err is only used by the mutants
FLAGS="-std=gnu++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-maybe-uninitialized -Wno-unused-function -I. -isystem $AJ -I$R -I$WS"
g++ $FLAGS -c slice_tu.cpp -o slice_tu.o
g++ $FLAGS -c harness.cpp -o harness.o
g++ $FLAGS slice_tu.o harness.o -o harness
set +e
./harness
rc=$?
[ "$rc" -eq 0 ] || exit "$rc"
set -e

# status_fill_names_the_version: api_status_fill (signed-in /api/status and WS status) holds exactly one such line
SF=${STATUS_SRC:-$R/api_status.cpp}
n=$(sed -n '/^void api_status_fill(JsonObject doc) {$/,/^}/p' "$SF" | grep -c '^ *doc\["api_version"\] = ZHAC_API_VERSION;' || true)
if [ "$n" -eq 1 ]; then
    echo "status_fill_names_the_version: ok"
else
    echo "FAIL: status_fill_names_the_version ($n lines in api_status_fill, want 1)"
    exit 1
fi
