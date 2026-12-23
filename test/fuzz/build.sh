#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Builds the fuzz targets of test/fuzz/ (each is one .cpp with LLVMFuzzerTestOneInput).
#   sh test/fuzz/build.sh MODE OUT [TARGET...]    builds OUT/<target>; no TARGET: every name in test/fuzz/targets;
#                                                 an unknown name: exit 2
#   replay     ${CXX:-g++} with test/fuzz/replay_driver.cpp: the host suite test/host/fuzz_replay runs it. ASan + UBSan,
#              -Werror (-Wno-maybe-uninitialized: GCC 15 false positive in ArduinoJson 7.4.3). -O1, as ten of the host
#              suites use: at -O0 libstdc++'s span assertions abort before ASan reports an over-read.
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
        zb_import)     SRC="$H/zb_import.cpp $R/main/zb_import_core.cpp"
                       INC="-I$R/main -I$R/components/esp_zigbee_backend/include -isystem $C/arduinojson/src -I$C/zap_common/include -I$C/ws_server/include" ;;
        ws_json)       SRC="$H/ws_json.cpp $R/main/alarm_core.cpp $R/main/user_io_config.cpp"
                       INC="-I$R/main -isystem $C/arduinojson/src -I$C/ws_server/include -I$C/zap_common/include" ;;
        # the parser's only symbols outside libc are expr_compile and cron_parse: the host stubs have no .cpp to link;
        # quiet/ puts a silent esp_log.h before the stubs' (which prints every warning)
        rules)         SRC="$H/rules.cpp $C/simple_rules/dsl_parser.cpp $C/simple_rules/expr_eval.cpp
                            $C/cron_parser/cron_parser.cpp"
                       INC="-I$H/quiet -I$C/simple_rules/test/host/stubs -I$C/simple_rules/include -I$C/event_bus/include -I$C/rule_store/include
                            -I$C/zap_common/include -I$C/zigbee_mgr/include -I$C/device_shadow/include -I$C/zhc_adapter/include
                            -I$C/device_cmd/include -I$C/mqtt_gw/include -I$C/cron_parser/include" ;;
        device_cmd)    SRC="$H/device_cmd.cpp $C/device_cmd/device_cmd.cpp $C/device_cmd/device_cmd_ops.cpp $C/device_cmd/device_cmd_json.cpp
                            $C/device_cmd/test/host/stubs/host_stubs.cpp"
                       INC="-I$C/device_cmd/test/host/stubs -I$C/simple_rules/test/host/stubs -I$C/device_cmd/include
                            -I$C/zap_common/include -I$C/zigbee_mgr/include -I$C/device_shadow/include -I$C/zhc_adapter/include
                            -I$C/zap_store/include -I$C/device_backend/include -I$C/event_bus/include -isystem $C/arduinojson/src" ;;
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
