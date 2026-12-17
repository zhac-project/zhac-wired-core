#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Builds the fuzz targets of test/fuzz/ (each is one .cpp with LLVMFuzzerTestOneInput).
#   sh test/fuzz/build.sh MODE OUT [TARGET...]    builds OUT/<target>; no TARGET: every name in test/fuzz/targets;
#                                                 an unknown name: exit 2
#   replay     ${CXX:-g++} with test/fuzz/replay_driver.cpp: the host suite test/host/fuzz_replay runs it. ASan + UBSan,
#              -Werror (-Wno-maybe-uninitialized: GCC 15 false positive in ArduinoJson 7.4.3). -O1, as the other host
#              suites: at -O0 libstdc++'s span assertions abort before ASan reports an over-read.
#   libfuzzer  ${CXX:-clang++}, -fsanitize=fuzzer: the CI job. No -Werror: clang has not compiled all of this code
#              before, and the gcc replay of the same targets gates the warnings.
# Both: -std=gnu++23 -g -Wall -Wextra, one compiler call per target with all its sources.
#   ZHAC_COMPONENTS  the zhac-components `components` directory (default: ../zhac-components/components next to this repo)
#   FUZZ_MUT_DIR     copies of main/ files with a planted bug (test/host/fuzz_replay MUTANT=): -I comes first, and a
#                    main/ source whose basename is there is taken from there
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../.." && pwd)
# shellcheck disable=SC2034  # C: for the targets that build zhac-components code
C=${ZHAC_COMPONENTS:-$R/../zhac-components/components}
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++

usage() { echo "usage: sh test/fuzz/build.sh replay|libfuzzer OUT [TARGET...]" >&2; exit 2; }
[ $# -ge 2 ] || usage
mode=$1 out=$2
shift 2
case $mode in
    replay)    CXX=${CXX:-g++}; DRIVER=$H/replay_driver.cpp
               MODE_FLAGS="-O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Werror -Wno-maybe-uninitialized" ;;
    libfuzzer) CXX=${CXX:-clang++}; DRIVER=
               MODE_FLAGS="-O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all" ;;
    *) usage ;;
esac

# spec TARGET: SRC = its sources, INC = its include flags; false for an unknown name.
spec() {
    case $1 in
        ota_header)    SRC=$H/ota_header.cpp;    INC="-I$R/main" ;;
        backup_header) SRC=$H/backup_header.cpp; INC="-I$R/main" ;;
        *) return 1 ;;
    esac
}

[ $# -gt 0 ] || set -- $(while read -r t _; do echo "$t"; done < "$H/targets")
for t in "$@"; do
    spec "$t" || { echo "build.sh: unknown target $t" >&2; exit 2; }
done

mkdir -p "$out"
for t in "$@"; do
    spec "$t"
    files=
    for s in $SRC; do
        case $s in
            "$R"/main/*) if [ -n "$FUZZ_MUT_DIR" ] && [ -f "$FUZZ_MUT_DIR/$(basename "$s")" ]; then
                             s=$FUZZ_MUT_DIR/$(basename "$s")
                         fi ;;
        esac
        files="$files $s"
    done
    echo "build.sh: $mode $t"
    # shellcheck disable=SC2086  # the lists are word lists on purpose
    "$CXX" -std=gnu++23 -g -Wall -Wextra $MODE_FLAGS ${FUZZ_MUT_DIR:+-I$FUZZ_MUT_DIR} -I"$H" $INC $files $DRIVER -o "$out/$t"
done
