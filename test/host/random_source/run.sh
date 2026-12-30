#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of hub_random.cpp: the chip's noise source is on before PSA crypto takes its seed and stays on, also after
# the ADC took over on the P4. The real file, against a register that stands still while the source is off, as the S31's
# does. Built as the S31, a P4 v1.x and a P4 v3.x.
#   sh run.sh             exit code = number of failed checks
#   MUTANT=late|adc sh run.sh   must fail: switched on after PSA's seed / off for good once the ADC is used
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../../main" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-random.XXXXXX")
trap 'rm -rf "$W"' EXIT
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
cp "$R/hub_random.cpp" "$R/hub_random.h" "$H/harness.cpp" "$W/"
cd "$W"
mkdir -p esp_private hal soc
for h in bootloader_random.h esp_log.h esp_private/startup_internal.h esp_rom_sys.h hal/config.h soc/soc.h \
         soc/wdev_reg.h hal/trng_ll.h; do echo '#include "stubs.h"' > "$h"; done
cp "$H/stubs.h" .
case "${MUTANT:-}" in
    late) sed -i 's/BIT(0), 102)/BIT(0), 105)/' hub_random.cpp ;;
    adc)  sed -i '/trng_ll_enable();/d' hub_random.cpp ;;
esac
fails=0
for chip in "CONFIG_IDF_TARGET_ESP32S31=1" "CONFIG_IDF_TARGET_ESP32P4=1 -DMIN_REV=0" "CONFIG_IDF_TARGET_ESP32P4=1 -DMIN_REV=301"; do
    echo "-- $chip"
    g++ -std=c++20 -g -fsanitize=address,undefined -Wall -Wextra -I. -D$chip hub_random.cpp harness.cpp -o harness
    ./harness || fails=$((fails + $?))
done
# Nobody else may switch it: the bootloader's call pair used to sit around the first token, and left it off.
if grep -ln "bootloader_random_\|trng_ll_" "$R"/*.cpp "$R"/*.h | grep -v "/hub_random\.\(cpp\|h\)$"; then
    echo "FAIL the noise source is switched outside hub_random.cpp"; fails=$((fails + 1))
fi
exit $fails
