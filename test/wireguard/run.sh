#!/bin/bash
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The WireGuard client against a server, on a PC: the REAL wireguard_vpn.cpp, wg_conf.cpp and library on IDF's own lwIP, with
# peer.py as the server, the LAN and the internet around it. Run it after a change of the glue or of the library's version.
#   bash run.sh          about half a minute
#   bash run.sh long     a new key after 2 minutes, a server that goes silent and comes back: about 6 minutes
# Not one of test/host's suites: it needs the library in managed_components (a configure with sdkconfig.defaults.wireguard
# downloads it), ESP-IDF v6.0 (IDF_PATH, else ~/.espressif/v6.0/esp-idf) and Python's `cryptography`.
set -euo pipefail
export PATH=/usr/bin:$PATH ASAN_OPTIONS=detect_leaks=0   # the hub's tasks never end
H=$(cd "$(dirname "$0")" && pwd); R=$(cd "$H/../.." && pwd)
V=${GLUE:-$R/components/wireguard_vpn} L=${LIB:-$R/managed_components/fugo101__wireguard_lwip/src}
I=${IDF_PATH:-$HOME/.espressif/v6.0/esp-idf}/components/lwip/lwip
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-wireguard.XXXXXX"); trap 'rm -rf "$W"' EXIT
mkdir -p "$W"/inc/{freertos,mbedtls} "$W/o"
for h in sdkconfig freertos/FreeRTOS freertos/semphr freertos/task zhac_task esp_err esp_log esp_random esp_timer mbedtls/platform_util nvs \
         esp_netif esp_netif_net_stack; do echo '#include "chip.h"' > "$W/inc/$h.h"; done
F="-g -O1 -fsanitize=address,undefined -pthread -DWIREGUARD_CRYPTO_REFC=1 -I$W/inc -I$H -I$V/include -I$V/lwip_hooks -I$L
   -I$L/crypto/refc -I$I/src/include -I$I/contrib/ports/unix/port/include"
printf '%s\n' "$I"/src/core/*.c "$I"/src/core/ipv4/*.c "$I"/src/api/*.c "$I/src/netif/ethernet.c" "$I/contrib/ports/unix/port/sys_arch.c" \
    "$L"/{wireguard,wireguardif,wireguard-filter,crypto,wireguard-platform-esp32}.c "$L"/crypto/refc/*.c |
    F="$F" O="$W/o" xargs -P 3 -I{} sh -c 'gcc -std=gnu17 -w $F -DESP_IDF_LWIP_HOOK_FILENAME=\"zhac_lwip_hooks.h\" -c {} -o "$O/$(basename {} .c).o"'
g++ -std=gnu++23 -Wall -Wextra -Werror -Wno-missing-field-initializers $F -Dgetaddrinfo=lwip_getaddrinfo -Dfreeaddrinfo=lwip_freeaddrinfo \
    "$V/wireguard_vpn.cpp" "$V/wg_conf.cpp" "$H/harness.cpp" "$W"/o/*.o -o "$W/hub"
cd "$W" && /usr/bin/python3 "$H/peer.py" "$W/hub" "$@"
