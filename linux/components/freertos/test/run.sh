#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
# The hub's task layer on Linux threads, against IDF's own FreeRTOS headers. Needs IDF_PATH (default: the v6.0 install).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
I=${IDF_PATH:-$HOME/.espressif/v6.0/esp-idf}/components
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
inc=(-I"$here/stub" -I"$here/../include" -I"$I/freertos/config/include" -I"$I/freertos/config/include/freertos" -I"$I/freertos/config/linux/include"
     -I"$I/freertos/FreeRTOS-Kernel/include" -I"$I/freertos/FreeRTOS-Kernel/portable/linux/include"
     -I"$I/freertos/FreeRTOS-Kernel/portable/linux/include/freertos" -I"$I/freertos/esp_additions/include"
     -I"$I/esp_common/include" -I"$I/esp_system/include" -I"$I/heap/include" -I"$I/esp_rom/include" -I"$I/esp_rom/linux/include"
     -I"$I/esp_hw_support/include")
for san in ${SAN:-thread address,undefined}; do
    g++ -std=gnu++20 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -fsanitize="$san" -DprojCOVERAGE_TEST=0 \
        "${inc[@]}" "$here/../rtos_pthread.cpp" "$here/test_rtos.cpp" -o "$out/t" -pthread
    echo "-fsanitize=$san"; "$out/t"
done
