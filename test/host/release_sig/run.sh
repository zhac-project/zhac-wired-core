#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the release signature core (R3, signed releases): main/release_sig_core.h turns a DER ECDSA signature
# into raw r||s and names the release key that verifies it; main/release_keys.h is the key table the firmware ships.
# The verify hook here is PSA on the IDF tree's TF-PSA-Crypto, compiled for the host once into $TMPDIR/zhac-tfpsa-host
# (the library test/host/backup/ builds). Under ASan/UBSan.
#   sh run.sh        build and run; exit code = number of mismatches
# Needs ESP-IDF v6.0 (IDF_PATH, else ~/.espressif/v6.0/esp-idf), g++/gcc and PATH=/usr/bin first.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../../main" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-relsig.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
IDF=${IDF_PATH:-$HOME/.espressif/v6.0/esp-idf}
T=$IDF/components/mbedtls/mbedtls/tf-psa-crypto
L=${TMPDIR:-/tmp}/zhac-tfpsa-host
if [ ! -f "$L/libtfpsa.a" ]; then
    # Same library and recipe as ../backup/run.sh: IDF wraps two private headers and adds sdkconfig.h to one file.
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
# The order of the OTA flow (R3), which lives in IDF glue the host cannot run: the signature is fetched before the image
# download starts, hashed and verified after it and before esp_https_ota_finish() switches the boot slot. Pinned on the
# four calls in main/ota_update.cpp; if a rename trips this, keep the order and update the patterns.
n() { grep -n "$1" "$R/ota_update.cpp" | head -1 | cut -d: -f1; }
F=$(n 'ota_sig_fetch(url'); B=$(n 'esp_https_ota_begin(&cfg'); V=$(n 'ota_sig_verify(next'); E=$(n 'ret = esp_https_ota_finish(h)')
if [ -z "$F" ] || [ -z "$B" ] || [ -z "$V" ] || [ -z "$E" ] || [ "$F" -ge "$B" ] || [ "$B" -ge "$V" ] || [ "$V" -ge "$E" ]; then
    echo "  FAIL: ota_update.cpp order: ota_sig_fetch($F) < esp_https_ota_begin($B) < ota_sig_verify($V) < esp_https_ota_finish($E)"
    exit 1
fi
echo "  ok:   ota_update.cpp calls ota_sig_fetch (line $F) before esp_https_ota_begin ($B), ota_sig_verify ($V) before esp_https_ota_finish ($E)"
g++ -std=gnu++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror \
    -I"$R" -isystem "$T/include" -isystem "$T/drivers/builtin/include" \
    "$H/harness.cpp" "$L/libtfpsa.a" -o "$W/harness"
"$W/harness"
