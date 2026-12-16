#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the full backup (research 2026-11-18 C1): main/backup_format.h (file and stage headers, the frame
# counter target, the firmware version check) and main/backup_crypto.cpp (PBKDF2, key check, streamed AES-256-GCM,
# SHA-256) on the PSA crypto library of the IDF tree, compiled for the host once into $TMPDIR/zhac-tfpsa-host.
#   sh run.sh        build and run; exit code = number of mismatches
# Needs ESP-IDF v6.0 (IDF_PATH, else ~/.espressif/v6.0/esp-idf), g++/gcc and PATH=/usr/bin first.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../../main" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-backup.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
IDF=${IDF_PATH:-$HOME/.espressif/v6.0/esp-idf}
T=$IDF/components/mbedtls/mbedtls/tf-psa-crypto
L=${TMPDIR:-/tmp}/zhac-tfpsa-host
if [ ! -f "$L/libtfpsa.a" ]; then
    # IDF wraps two private headers (port/include) and adds sdkconfig.h to one file: stand-ins for the host.
    mkdir -p "$L/o" "$L/shim/mbedtls"
    : > "$L/shim/sdkconfig.h"
    for x in bignum ecp; do
        printf '#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS\n#include "mbedtls/private/%s.h"\n' $x > "$L/shim/mbedtls/$x.h"
    done
    ls "$T"/core/*.c "$T"/drivers/builtin/src/*.c | xargs -P8 -I{} sh -c \
        'gcc -O2 -c "$1" -I"$2/shim" -I"$3/include" -I"$3/drivers/builtin/include" -I"$3/core" \
             -I"$3/drivers/builtin/src" -o "$2/o/$(basename "$1" .c).o"' _ {} "$L" "$T"
    ar rcs "$L/libtfpsa.a" "$L"/o/*.o
fi
g++ -std=c++17 -g -fsanitize=address,undefined -Wall -Wextra -I"$R" -I"$T/include" -I"$T/drivers/builtin/include" \
    "$H/harness.cpp" "$R/backup_crypto.cpp" "$L/libtfpsa.a" -o "$W/harness"
set +e
"$W/harness"
rc=$?
# The same file on both sides: one the firmware's code made, read by tools/zhac_backup.py, and the reverse.
export ZHAC_BACKUP_PASSWORD="correct horse battery"
TOOL=$(cd "$H/../../../tools" && pwd)/zhac_backup.py
X=$W/x
mkdir -p "$X" "$W/py"
fail() { echo "  FAIL: $1"; rc=$((rc + 1)); }
"$W/harness" export "$X" > /dev/null || fail "harness export"
python3 "$TOOL" decrypt "$X/fw.zhacbak" "$W/py" > "$W/py.log" 2>&1 || { cat "$W/py.log"; fail "python decrypt"; }
for p in nvs zb_storage zhac_data scripts; do
    if cmp -s "$X/$p.bin" "$W/py/$p.bin"; then echo "  ok:   python reads the firmware's $p"; else fail "python reads the firmware's $p"; fi
done
python3 "$TOOL" info "$X/fw.zhacbak" | grep -q "firmware v2026111903, made 2026-.*NWK frame counter 123456" \
    && echo "  ok:   python info" || fail "python info"
ZHAC_BACKUP_PASSWORD="wrong password" python3 "$TOOL" decrypt "$X/fw.zhacbak" "$W/bad" 2>&1 | grep -q "wrong password" \
    && echo "  ok:   python refuses a wrong password" || fail "python wrong password"
python3 "$TOOL" encrypt "$W/py.zhacbak" nvs="$X/nvs.bin" zb_storage="$X/zb_storage.bin" zhac_data="$X/zhac_data.bin" \
    scripts="$X/scripts.bin" --fw v2026111903 --nwk-fc 42 || fail "python encrypt"
if "$W/harness" import "$W/py.zhacbak" "$X"; then echo "  ok:   the firmware restores python's file"; else fail "firmware import"; fi

# The USB write command (review 2026-12-16 R01) comes from the target hub's own partition table, by name and size,
# as the firmware's restore does (backup_format.h fits/skipped): on the 7 MB-slot table 0xC20000 is inside ota_1.
# Real tables from IDF's generator: t5 = hubs from 2026-09-20 to 10-25 (wired d35d565: 16 KB zb_storage, no
# zhac_data in the table, the firmware registers it at 0xE40000 at run time), t6 = the 6 MB-slot table (2 MB scripts
# at 0xC20000), t7 = partitions.csv; bad = t6 with an app partition named scripts.
U=$W/usb
mkdir -p "$U"
cat > "$U/t5.csv" <<'EOF'
nvs,        data, nvs,      0xD000,   64K
otadata,    data, ota,      ,         8K
ota_0,      app,  ota_0,    0x20000,  6M
ota_1,      app,  ota_1,    ,         6M
scripts,    data, spiffs,   ,         2M
zb_storage, data, nvs,      ,         16K
coredump,   data, coredump, ,         64K
EOF
cat > "$U/t6.csv" <<'EOF'
nvs,        data, nvs,      0xD000,   64K
otadata,    data, ota,      ,         8K
ota_0,      app,  ota_0,    0x20000,  6M
ota_1,      app,  ota_1,    ,         6M
scripts,    data, spiffs,   ,         2M
zb_storage, data, nvs,      0xE20000, 128K
zhac_data,  data, nvs,      0xE40000, 1M
coredump,   data, coredump, 0xF40000, 64K
EOF
sed 's/^scripts,    data, spiffs,/scripts,    app,  factory,/' "$U/t6.csv" > "$U/bad.csv"
cp "$H/../../../partitions.csv" "$U/t7.csv"
for t in t5 t6 t7 bad; do
    python3 "$IDF/components/partition_table/gen_esp32part.py" -q --flash-size 16MB --offset 0xC000 "$U/$t.csv" "$U/$t.bin" ||
        fail "gen_esp32part $t"
done
python3 -c 'import sys; b = bytearray(open(sys.argv[1], "rb").read()); b[40] ^= 1; open(sys.argv[2], "wb").write(b)' \
    "$U/t7.bin" "$U/torn.bin"
part() { dd if=/dev/urandom of="$U/$1" bs=1024 count="$2" status=none; }
part nvs.bin 64; part zb16.bin 16; part zb128.bin 128; part data.bin 1024; part s2m.bin 2048; part s704.bin 704
mk() { python3 "$TOOL" encrypt "$U/$1" nvs="$U/nvs.bin" zb_storage="$U/$2" zhac_data="$U/data.bin" scripts="$U/$3" ||
    fail "encrypt $1"; }
mk old.zhacbak zb16.bin s2m.bin; mk six.zhacbak zb128.bin s2m.bin; mk seven.zhacbak zb128.bin s704.bin
part ota8.bin 8
python3 "$TOOL" encrypt "$U/odd.zhacbak" nvs="$U/nvs.bin" otadata="$U/ota8.bin" || fail "encrypt odd"
python3 "$TOOL" encrypt "$U/twice.zhacbak" nvs="$U/nvs.bin" nvs="$U/nvs.bin" || fail "encrypt twice"
usb() {   # usb FILE [TABLE]: decrypt into $U/out, log in $U/log, exit code in $urc
    rm -rf "$U/out"
    python3 "$TOOL" decrypt "$U/$1" "$U/out" ${2:+--table "$U/$2"} > "$U/log" 2>&1
    urc=$?
}
has() { grep -qF -- "$1" "$U/log"; }
check() { if eval "$2"; then echo "  ok:   $1"; else sed 's/^/        /' "$U/log"; fail "$1"; fi; }
O=$U/out
usb six.zhacbak t6.bin
check "6 MB backup onto the 6 MB table: all four at that table's offsets" '[ $urc = 0 ] &&
    has "0xD000 $O/nvs.bin" && has "0xE20000 $O/zb_storage.bin" && has "0xE40000 $O/zhac_data.bin" &&
    has "0xC20000 $O/scripts.bin"'
usb six.zhacbak t7.bin
check "6 MB backup onto the 7 MB table: never 0xC20000, scripts left out and said so" '[ $urc = 0 ] &&
    has "0xD000 $O/nvs.bin" && has "0xE20000 $O/zb_storage.bin" && has "0xE40000 $O/zhac_data.bin" &&
    ! has "0xC20000" && ! has "scripts.bin" && has "scripts left out"'
usb seven.zhacbak t7.bin
check "7 MB backup onto the 7 MB table: scripts at 0xF50000" '[ $urc = 0 ] && has "0xF50000 $O/scripts.bin"'
usb old.zhacbak t7.bin
check "16 KB zb_storage onto a 128 KB one: written over the whole partition, the rest erased" '[ $urc = 0 ] &&
    has "0xE20000 $O/zb_storage.bin" && [ "$(wc -c < "$O/zb_storage.bin")" = 131072 ] &&
    cmp -s -n 16384 "$O/zb_storage.bin" "$U/zb16.bin" &&
    [ "$(tail -c 114688 "$O/zb_storage.bin" | tr -d "\377" | wc -c)" = 0 ]'
usb six.zhacbak t5.bin
check "128 KB zb_storage onto a 16 KB one: refused, no write command" '[ $urc != 0 ] && ! has "write-flash" &&
    has "zb_storage"'
usb old.zhacbak t5.bin
check "a hub from before 2026-10-25: zhac_data where the firmware registers it (0xE40000), the rest by its table" \
    '[ $urc = 0 ] && has "0xE40000 $O/zhac_data.bin" && has "0xE20000 $O/zb_storage.bin" && has "0xC20000 $O/scripts.bin"'
usb odd.zhacbak t7.bin
check "a partition the hub's restore never writes (otadata): refused" '[ $urc != 0 ] && ! has "write-flash"'
usb twice.zhacbak t7.bin
check "a partition twice in the file: refused" '[ $urc != 0 ] && ! has "write-flash"'
usb six.zhacbak bad.bin
check "a table whose scripts is an app partition: refused" '[ $urc != 0 ] && ! has "write-flash"'
usb six.zhacbak torn.bin
check "a table that fails its MD5: refused" '[ $urc != 0 ] && ! has "write-flash"'
usb six.zhacbak
check "no table: the files, and how to read the table, but no write command" '[ $urc = 0 ] && ! has "write-flash" &&
    has "read-flash 0xC000 0xC00" && cmp -s "$O/zb_storage.bin" "$U/zb128.bin"'
exit $rc
