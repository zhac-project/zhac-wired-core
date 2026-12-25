#!/bin/sh
# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host check of the group JSON and group commands (review F10, F34): grp_to_json
# (main/groups_store.cpp), group_list_json, group_update and group_cmd (main/api_groups.cpp) cut
# out by sed; json_buf.h, groups_store.h and zhac-components' device_cmd JSON
# helpers copied verbatim; the store and the device layer are fakes in harness.cpp.
#   sh run.sh        build and run; exit code = number of mismatches
# Needs the sibling zhac-components checkout (ArduinoJson), g++ and PATH=/usr/bin first.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../../../main" && pwd)
AJ=$(cd "$H/../../../../zhac-components/components/arduinojson/src" && pwd)
DC=$(cd "$H/../../../../zhac-components/components/device_cmd" && pwd)
WS=$(cd "$H/../../../../zhac-components/components/ws_server/include" && pwd)   # utf8_seq.h, for json_buf.h
ZC=$(cd "$H/../../../../zhac-components/components/zap_common/include" && pwd)   # ZapDevice, for the pool fake
W=$(mktemp -d "${TMPDIR:-/tmp}/wired-host-groups.XXXXXX")
trap 'rm -rf "$W"' EXIT

cp "$R/groups_store.h" "$R/dgm_store.h" "$R/edit_lock.h" "$R/json_buf.h" "$R/transition_arg.h" "$H/harness.cpp" "$DC/include/device_cmd.h" "$DC/include/device_cmd_json.h" \
   "$DC/device_cmd_json.cpp" "$ZC/zap_common.h" "$ZC/zcl_attribute.h" "$W/"
echo '#pragma once' > "$W/nvs.h"
# device_cmd_json.cpp takes an object value's text from PSRAM (C10 fix round 1): plain malloc here.
printf '#pragma once\n#include <cstdlib>\n#define MALLOC_CAP_SPIRAM 0x400\n#define MALLOC_CAP_8BIT 0x4\ninline void* heap_caps_malloc(size_t n, unsigned) { return std::malloc(n); }\n' > "$W/esp_heap_caps.h"
{ echo '#include "groups_store.h"'; echo '#include "json_buf.h"'; echo '#include "device_cmd_json.h"'
  echo '#include "dgm_store.h"'
  echo '#include "edit_lock.h"'; echo '#include <cstdlib>'
  echo '#include <cstdio>'; echo '#include <cstring>'; echo '#include <memory>'; echo '#include <new>'; echo 'bool grp_find(uint16_t id, GrpRecord& out);'
  echo 'bool esp_zb_groupcast_onoff(uint16_t group_id, uint8_t cmd); bool esp_zb_is_sleepy(uint64_t ieee);'
  echo 'uint16_t device_shadow_get_transition_ds(uint64_t ieee); const char* device_cmd_result_str(DevCmdResult r);'
  echo '#include "transition_arg.h"'
  echo '#include "zap_common.h"'
  echo '#include "zcl_attribute.h"'   # ATTR_KEY_MAX (group_cmd's key)
  echo 'void alarm_command_seen(uint64_t ieee, const char* key, const DevCmdValue& v);'
  echo 'bool zigbee_pool_with_device(uint64_t ieee, void (*fn)(ZapDevice* dev, void* ctx), void* ctx);'
  sed -n '/^size_t grp_to_json/,/^}/p' "$R/groups_store.cpp"
  sed -n '/^size_t group_list_json/,/^}/p' "$R/api_groups.cpp"
  sed -n -e '/^static uint64_t grp_parse_ieee/,/^}/p' -e '/^static void parse_members/,/^}/p' -e '/^bool group_update/,/^}/p' "$R/api_groups.cpp"
  sed -n '/^static bool groupcast_collection/,/^}/p' "$R/api_groups.cpp"
  sed -n '/^size_t group_cmd/,/^}/p' "$R/api_groups.cpp"; } > "$W/slice_tu.cpp"
test "$(grep -c '^}' "$W/slice_tu.cpp")" -eq 7   # all seven functions were found

cd "$W"
export PATH=/usr/bin:$PATH   # the ESP32-ULP `as` on PATH poisons g++
FLAGS="-std=c++17 -g -fsanitize=address,undefined -Wall -Wextra -I. -I$AJ -I$WS"
g++ $FLAGS slice_tu.cpp device_cmd_json.cpp harness.cpp -o harness
set +e
./harness
