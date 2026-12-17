#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host replay of the fuzz targets (test/fuzz/, R6): each target is built with g++, ASan/UBSan and the replay driver
# (test/fuzz/replay_driver.cpp), then run over its committed seeds (test/fuzz/seeds/<target>/) and 200 fixed
# mutations of each. A seed named ok-* must reach the code under test, or the run fails. The same targets run as
# libFuzzer jobs in CI (test/fuzz/build.sh libfuzzer).
#   sh run.sh                  build and run every target of test/fuzz/targets; exit code = the targets that failed
#   MUTANT=<name> sh run.sh    the same, after planting ONE bug in a copy of a main/ file (never in the repo) and
#                              running only the target it belongs to: the run must FAIL. Exit 99: the bug did not
#                              apply, 98: unknown name.
#                              total_wrap      backup_format.h: parse no longer caps the sum of the partitions
#                              stage_overread  backup_format.h: the stage's host name is read 28 bytes late,
#                                              its 32-byte copy runs past the 216-byte block
#                              ota_total       device_ota_core.h: the image size is checked against the file, not
#                                              against the file after the magic
#                              preview_key     zb_import_core.cpp: the preview writes the network key's hex after the channel
#                              preview_key_half  zb_import_core.cpp: the preview's extended PAN id is the key's first half
#                              preview_key_array zb_import_core.cpp: the preview's network object gains the key as a JSON array of
#                                              bytes ("k":[0,1,...])
#                              export_cut      zb_import_core.cpp: the export loses its closing "]}"
#                              too_large       zb_import_core.cpp: a document over the size limit is parsed all the same
# A crashing input is saved as crash-replay-<target>-<seed>-<k> in the repo (in the work directory for a mutant): to
# reproduce, build the target and run it on that file; to keep it, copy it to test/fuzz/seeds/<target>/regress-<name>.
# Needs the sibling zhac-components checkout next to this repo for the targets that use it (ZHAC_COMPONENTS
# overrides), and g++.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../.." && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-fuzz-replay.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
cd "$R"

mutate() {   # mutate <main/ file> <sed expression> <target>: fails unless the copy really differs
    mkdir -p "$W/mut"
    sed "$2" "main/$1" > "$W/mut/$1"
    if cmp -s "main/$1" "$W/mut/$1"; then echo "mutant did not apply" >&2; exit 99; fi
    only=$3
    export FUZZ_MUT_DIR=$W/mut
}
only=
out=$R
case "${MUTANT:-}" in
    "") ;;
    total_wrap)     mutate backup_format.h '/total(r) > kMaxTotal) return false;/d' backup_header ;;
    stage_overread) mutate backup_format.h 's/get_str(b + 180, r.host, 32, false)/get_str(b + 208, r.host, 32, false)/' backup_header ;;
    ota_total)      mutate device_ota_core.h 's/total > n - i/total > n/' ota_header ;;
    preview_key)    mutate zb_import_core.cpp '/n\.channel, n\.key_seq);$/a\    for (uint8_t b : n.key) w.fmt("%02x", b);' zb_import ;;
    preview_key_half) mutate zb_import_core.cpp 's/(unsigned long long)n\.ext_pan, n\.channel, n\.key_seq/(unsigned long long)({uint64_t h = 0; for (int i = 0; i < 8; i++) h = h << 8 | n.key[i]; h;}), n.channel, n.key_seq/' zb_import ;;
    preview_key_array) mutate zb_import_core.cpp 's/\\"key_seq\\":%u},"/\\"key_seq\\":%u,\\"k\\":[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]},"/; s/n\.channel, n\.key_seq);$/n.channel, n.key_seq, n.key[0], n.key[1], n.key[2], n.key[3], n.key[4], n.key[5], n.key[6], n.key[7], n.key[8], n.key[9], n.key[10], n.key[11], n.key[12], n.key[13], n.key[14], n.key[15]);/' zb_import ;;
    export_cut)     mutate zb_import_core.cpp '/w\.raw("\]}");/d' zb_import ;;
    too_large)      mutate zb_import_core.cpp 's/json \&\& len > (apply ? kMaxApply : kMaxJson)/json \&\& false/' zb_import ;;
    *) echo "unknown MUTANT" >&2; exit 98 ;;
esac
[ -z "$only" ] || out=$W

sh test/fuzz/build.sh replay "$W/bin" $only
fails=0
while read -r t len; do
    [ -x "$W/bin/$t" ] || continue
    if ! FUZZ_OUT=$out timeout 120 "$W/bin/$t" "test/fuzz/seeds/$t" 200 "$len" < /dev/null 2>&1; then
        echo "$t: FAILED"
        fails=$((fails + 1))
    fi
done < test/fuzz/targets
exit $fails
