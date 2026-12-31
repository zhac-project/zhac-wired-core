#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host checks of the wired hub's central WebSocket / REST handlers (remote rules and scripts, spec 2026-10-05):
#   switch/   the "Allow script changes from the cloud" switch: a failed save never leaves it on (sys_state.cpp,
#             system_apply_settings)
#   rules/    rule.list paging, rule.create / update (base) / check, the rule.* pushes (ws_bridge.cpp)
#   status_relay/ the status answer: the cloud link does not get the home's place, the sun's times and the allowed hosts
#   scripts/  script.list / read / part / write / check / reload, script.error, the REST handlers (ws_bridge.cpp,
#             api_scripts.cpp), on real Lua 5.5
#   radio_jobs/ device.bind and device.groups.add / remove / refresh on the radio-job worker (ws_bridge.cpp,
#             research 2026-11-18 B2), also under ThreadSanitizer
#   alarm_glue/ the Safety panel's glue (alarm.cpp): its task, outputs, records and boot, with no NVS, shadow, pool
#             or device-command call under its lock (spec 2026-11-24)
#   alarm_ws/ the alarm.* commands (ws_bridge.cpp): which ids name a profile, alarm.get out of memory
#   options_transition/ a light's `transition`: the shared parser (transition_arg.h) and the device option through the
#             real device_options.cpp over the fake NVS (spec 2026-12-02 section 5)
#   device_timer_glue/ the device timers' glue (device_timer.cpp): the pre-hook, the task's fires and publishes, NVS
#             and a restart, with no send, shadow or NVS call under its lock (spec 2026-12-03)
#   device_get/ WS device.get (ws_bridge.cpp): a 255-key device's whole document, out of memory an error, never cut
#             JSON (z2m parity C2)
#   device_row/ the row of device.list (hub page and remote link) and of the pushes device.added and device.renamed
#             (ws_bridge.cpp): the same one everywhere, in pages of 8 KB
#   device_ota_ws/ the device.ota.* commands (ws_bridge.cpp, R10): the `ota` answer and the engine's session, the queued
#             check / start and the worker's refusals, the policy's HH:MM into the options, and the cloud link told local_only
#             for the update policy and ota_extra_feeds
#   mqtt_state/ the <root>/devices/<IEEE>/state publisher (mqtt_glue.cpp): the whole state per report, retained; a
#             press at once, not retained; a secret never retained; a removed device's state cleared (research
#             2026-11-18 A12)
#   random_source/ the chip's noise source (hub_random.cpp) on before anything draws a key, on both chips; the one check that
#             it moves
#   zigbee_change/ zigbee.settings.set (ws_bridge.cpp): a new network key or channel started or refused
#   zb_import/ the network import core (zb_import_core.cpp, R2): the import JSON v1 parsed and validated, the preview
#             reply (never the network key), the device records, the frame counter target (pure C++, no stubs, no MUTANT hook)
#   release_sig/ the signed-release core (release_sig_core.h, release_keys.h, R3): a DER ECDSA signature into raw r||s, the
#             release key that verifies it (rotation), DER edge cases under ASan; PSA verify on the IDF tree's TF-PSA-Crypto
#             (no stubs, no MUTANT hook)
#   panel_link/ wall panels on the hub (panel_core.cpp, panel_link.cpp, spec 2026-12-31): four panels at once on the IDF trees' own web
#             servers, over 127.0.0.1
#   hub_link/ events between hubs (hub_link_core.cpp, spec 2026-12-30): several hubs against each other on a pretended network
#             that loses, repeats and forges messages, moves addresses and restarts hubs; the HMAC is the IDF tree's (no stubs)
#   home_modes/ the Home device (home_modes.cpp): writes, saves that change the modes, a restart
#   fuzz_replay/ the fuzz targets of test/fuzz/ (R6): the device OTA file header, the backup headers, the network import, the
#             WebSocket JSON helpers, the rule parsers and the device command JSON, each over its committed seeds and fixed
#             mutations of them under ASan/UBSan; the same targets run as libFuzzer jobs in CI (test/fuzz/README.md)
# Each runs the REAL code, cut out of main/ by sed or copied, against stubs of its neighbours, under ASan/UBSan,
# and each takes MUTANT=<name> to show it can fail (see its run.sh). Needs the sibling checkouts next to this repo
# (zhac-components) and this repo's managed_components/georgik__lua (an IDF configure downloads it), g++, libcrypto.
#   sh test/host/run.sh        exit code = the suites that failed
# Every directory here with a run.sh is a suite, the ones above and the rest (review 2026-12-16 R20: this ran 10 of
# 30); nvs_fake/ and tfpsa.sh are shared code. backup/, release_sig/, hub_link/ and panel_link/ also need ESP-IDF v6.0 (IDF_PATH, else
# ~/.espressif/v6.0/esp-idf), backup/ Python's cryptography package as well.
fails=0
out=$(mktemp)
trap 'rm -f "$out"' EXIT
for d in "$(dirname "$0")"/*/; do
    s=$(basename "$d")
    [ -f "$d/run.sh" ] || continue
    if sh "$d/run.sh" > "$out" 2>&1; then echo "$s: ok"; else echo "$s: FAILED, its failures and the end of its output:"; grep -a FAIL "$out" | head -n 20; tail -n 30 "$out"; fails=$((fails + 1)); fi
done
exit $fails
