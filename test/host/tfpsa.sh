# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Sourced by the suites that need the firmware's crypto library on the host (backup, release_sig, hub_link, panel_link): TF-PSA-Crypto
# from the ESP-IDF v6.0 tree (IDF_PATH, else ~/.espressif/v6.0/esp-idf), compiled once into $TMPDIR/zhac-tfpsa-host.
# Sets T (its sources: $T/include, $T/drivers/builtin/include) and L (link "$L/libtfpsa.a").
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
