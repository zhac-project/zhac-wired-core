#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Assert that chip-critical settings RESOLVED to what we asked for.
#
# WHY THIS EXISTS -- there are two ways a line in sdkconfig.defaults can do
# nothing, and only one of them is noisy:
#
#   1. Unknown symbol      -> kconfgen prints "unknown kconfig symbol". Caught
#                             by grepping the reconfigure output.
#   2. Known-but-unselectable -> kconfgen SILENTLY drops it to the choice
#                             default. No warning of any kind.
#
# Case 2 bit this repo with CONFIG_ESP32P4_REV_MIN_0, which needs
# CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y to be selectable at all. Without the
# gate it silently became _301 -- a binary for the wrong P4 silicon family,
# which fails at FLASH time, long after a green build.
#
# So: check what came out, not what went in.
#
# Expected values are taken from zhac-main-core, the config validated on ZHAC
# P4 hardware. Run after configuring:  ./tools/check_resolved_config.sh
# The P4 silicon v3.x build (sdkconfig.defaults.p4rev3x) passes its family:
#   ./tools/check_resolved_config.sh build.p4rev3x/sdkconfig rev3x
set -e

SDKCONFIG="${1:-sdkconfig}"
P4_FAMILY="${2:-rev1x}"
if [ ! -f "$SDKCONFIG" ]; then
    echo "FAIL: $SDKCONFIG not found -- run idf.py reconfigure first" >&2
    exit 1
fi

fail=0
expect() {
    key="$1"; want="$2"; why="$3"
    got=$(grep -E "^${key}=" "$SDKCONFIG" | head -1 | cut -d= -f2-)
    if [ "$got" != "$want" ]; then
        echo "FAIL: $key resolved to '${got:-<unset>}', expected '$want'" >&2
        echo "  -> $why" >&2
        fail=1
    fi
}

expect CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL 4096 \
    "malloc above 4 KB goes to PSRAM (research 2026-11-18 A8). An old local sdkconfig keeps 16384: delete it so sdkconfig.defaults applies."
expect CONFIG_LWIP_IRAM_OPTIMIZATION "" \
    "lwIP runs from flash to give ~14 KB of internal RAM back (A8). An old local sdkconfig keeps it in IRAM."
expect CONFIG_MBEDTLS_TLS_CLIENT_ONLY y \
    "The hub is only a TLS client (A14). An old local sdkconfig keeps the server code."
expect CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_CMN y \
    "The common CA bundle saves ~45 KB of flash (A14). An old local sdkconfig keeps the full one."
expect CONFIG_MQTT_BUFFERS_ON_EXTERNAL_MEMORY y \
    "MQTT buffers live in PSRAM on every target (A8). Without MQTT_USE_CUSTOM_CONFIG the option is dropped silently."
expect CONFIG_LUA_ENGINE_INTERNAL_SMALL_THRESHOLD 0 \
    "Every Lua allocation in PSRAM on every target (A7). An old local sdkconfig keeps 512 on the P4."
expect CONFIG_ZB_ENABLED y \
    "The Zigbee stack: without it the firmware has no radio code."
TARGET=$(grep -E '^CONFIG_IDF_TARGET=' "$SDKCONFIG" | cut -d= -f2- | tr -d '"')

# Both targets. Release images and OTA updates assume the table here; an app
# built with another offset cannot find its partitions.
expect CONFIG_PARTITION_TABLE_OFFSET 0xC000 \
    "Moved from 0x8000 to give the bootloader room (see sdkconfig.defaults). An old local sdkconfig keeps 0x8000: delete it or run idf.py reconfigure."
expect CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC y \
    "TLS buffers live in PSRAM (sdkconfig.defaults). An old local sdkconfig keeps them in internal RAM, where the P4 has ~60 KB left after boot: delete it so sdkconfig.defaults applies."
expect CONFIG_MBEDTLS_HAVE_TIME_DATE y \
    "TLS certificate dates are checked once the clock is set (review 2026-10-24 HS-11, zhac-components zap_tls). Depends on MBEDTLS_HAVE_TIME: a build that drops it silently drops this too."
expect CONFIG_APP_COMPILE_TIME_DATE y \
    "zap_tls refuses any certificate that ended before the firmware's build day (LOW round review M2); without the build date in the app description that floor is off."
expect CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY "" \
    "Cross-signed bundle verification hands mbedTLS bundle roots dated year 0; with HAVE_TIME_DATE on, IDF v6.0 then refuses every TLS link once the clock is set (LOW round review M3). Leave it off."
expect CONFIG_LUA_ENGINE_TASK_STACK_BYTES 32768 \
    "The Lua C-stack limits (zhac-components lua_engine/lua_limits.cmake, LUAI_MAXCCALLS=16) are sized for a 32 KB TaskLua. An old local sdkconfig keeps 8192: delete it (or run idf.py set-target) so sdkconfig.defaults applies."

# ---------------------------------------------------------------- esp32s31 --
if [ "$TARGET" = "esp32s31" ]; then
    expect CONFIG_SPIRAM y          "PSRAM is mandatory for this firmware."
    expect CONFIG_SPIRAM_SPEED 250  "250 MHz keeps MPLL at 500, so EMAC can derive 125 MHz for RGMII. At 200 MHz the MPLL lands at 400 and Ethernet init fails with 'config emac interface failed'."

    # Load-bearing. Flash and PSRAM share a cache on this part: without XIP the
    # cache is disabled for every flash op, and any PSRAM access during that
    # window (we deliberately put zhc_adapter's .bss there, and device_shadow
    # puts its own buffers there via EXT_RAM_BSS_ATTR) raises
    # "Cache error / Cache access error" inside nvs_flash_init. The failure is
    # layout-sensitive, so it can hide through several builds and then wedge
    # the board in a reset loop after an unrelated change.
    expect CONFIG_SPIRAM_XIP_FROM_PSRAM y \
        "Required whenever any .bss lives in PSRAM on this SoC -- see main/psram_bss.lf."
    expect CONFIG_NVS_ALLOCATE_CACHE_IN_SPIRAM y \
        "NVS's page objects and hash lists in PSRAM, not internal RAM (round 2026-12-07 C8 fix round 1). An old local sdkconfig keeps them internal: delete it so sdkconfig.defaults.esp32s31 applies."
    expect CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY y \
        "Opens app.lf's extram_bss branch; without it main/psram_bss.lf silently does nothing and Ethernet dies for want of DMA descriptors."
    expect CONFIG_ZB_RADIO_NATIVE y "S31 has its own 802.15.4; the RCP path is the P4 configuration."
    # Derived from the same sdkconfig, so raising the child limit cannot leave the table behind.
    kids=$(grep -E '^CONFIG_ZHAC_ZB_MAX_CHILDREN=' "$SDKCONFIG" | head -1 | cut -d= -f2-)
    expect CONFIG_IEEE802154_PENDING_TABLE_SIZE "${kids:-32}" \
        "The radio's frame-pending table must equal the child limit the hub can have (CONFIG_ZHAC_ZB_MAX_CHILDREN, ${kids:-32}); the IDF default of 20 does not. An old local sdkconfig keeps 20: delete it so sdkconfig.defaults.esp32s31 applies."
    expect CONFIG_ESP_MAC_UNIVERSAL_MAC_ADDRESSES 2 \
        "Decides the Ethernet MAC address. Another value than the releases have gives the board a new IP address. An old local sdkconfig keeps 4: delete it so sdkconfig.defaults.esp32s31 applies."
    expect CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH y \
        "Coredumps off. Usually means the espcoredump component fell out of the build graph."

    if [ "$fail" -eq 0 ]; then
        echo "OK: resolved chip config valid for esp32s31."
    fi
    exit "$fail"
fi

# ----------------------------------------------------------------- esp32p4 --
# Silicon family. The pair must agree: the gate opens the v0/v1 choices, and
# REV_MIN_0 selects the lowest. Either alone is wrong.
if [ "$P4_FAMILY" = rev3x ]; then
    expect CONFIG_ESP32P4_SELECTS_REV_LESS_V3 "" \
        "The v3.x image needs the v0.x-v1.x gate OFF; sdkconfig.defaults.p4rev3x must load after sdkconfig.defaults.esp32p4."
    expect CONFIG_ESP32P4_REV_MIN_FULL 301 "The v3.x family's lowest supported revision."
    expect CONFIG_ESP32P4_REV_MAX_FULL 399 "Follows the family gate; 199 means the v1.x family got selected."
    expect CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ 400 "v3.x runs 400 MHz (sdkconfig.defaults.p4rev3x)."
else
    expect CONFIG_ESP32P4_SELECTS_REV_LESS_V3 y \
        "P4 has two incompatible revision families; this picks v0.x-v1.x, matching main-core and the v1.3 bench rig. A binary for one family will not boot on the other."
    expect CONFIG_ESP32P4_REV_MIN_FULL 0 \
        "Silently becomes 301 if the LESS_V3 gate is off. That is the failure this script exists to catch."
    expect CONFIG_ESP32P4_REV_MAX_FULL 199 \
        "Follows the family gate; 399 means the v3.x family got selected."
    expect CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ 360        "IDF default is 400; main-core runs 360."
fi

# PSRAM. 32 MB on this part needs HEX mode; a wrong mode under-reports or
# fails detection, and the firmware requires PSRAM to run at all.
expect CONFIG_SPIRAM y            "PSRAM is mandatory for this firmware."
expect CONFIG_SPIRAM_MODE_HEX y   "32 MB P4 PSRAM is 16-line HEX mode."
expect CONFIG_SPIRAM_SPEED 200    "Matches main-core."
expect CONFIG_SPIRAM_XIP_FROM_PSRAM y \
    "Code and constant data run from PSRAM: without it both cores stop for every flash write and the task stacks go back to internal RAM (~150 KB). An old local sdkconfig keeps it off: delete it so sdkconfig.defaults applies."

# Clock and flash: main-core's validated values, not the IDF defaults
# (400 MHz / DIO / 80 MHz) this project would otherwise land on.
expect CONFIG_ESPTOOLPY_FLASHFREQ '"40m"'         "IDF default is 80m; main-core uses 40m."
expect CONFIG_ESPTOOLPY_FLASHSIZE '"16MB"'        "Board has 16 MB."

# Coredump. Not paranoia: set(COMPONENTS main) means an unrequired component
# is never built, and an unbuilt component contributes no Kconfig -- so this
# symbol silently became "unknown" and was ignored until espcoredump was added
# to main's REQUIRES. Exactly the silent-drop class this script exists for.
expect CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH y \
    "Coredumps off. Usually means the espcoredump component fell out of the build graph."

if [ "$fail" -eq 0 ]; then
    echo "OK: resolved chip config matches zhac-main-core."
fi
exit "$fail"
