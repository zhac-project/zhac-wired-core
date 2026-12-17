// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Fuzz target: the device command JSON (zhac-components device_cmd, with its host stubs: a TS0505B light in the pool).
//   input: [f][body]; the body is a JSON document
//     device_cmd_set_json on it, with the transition (f >> 1) & 3 of {-1, 0, 100, 65534}
//     f & 1: also device_cmd_value_from_json on it
// "Reached" is an answer other than DEVCMD_BAD_ARGS and DEVCMD_BAD_VALUE. No property beyond "no crash, no leak".
// The body is the input's tail, so ASan sees any read past it.
#include <cstddef>
#include <cstdint>

#include <ArduinoJson.h>

#include "device_cmd.h"
#include "device_cmd_json.h"
#include "fuzz.h"
#include "test_stubs.h"

namespace {

constexpr uint64_t kIeee = 0x00158d0001234567ULL;

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    const uint8_t f = data[0];
    stub_reset();
    stub_pool_set(kIeee, 0x1234, 1, "TS0505B", "_TZ3210_fuzz");
    JsonDocument d;
    if (deserializeJson(d, reinterpret_cast<const char*>(data + 1), size - 1)) return 0;

    static const int32_t kTransition[] = {-1, 0, 100, 65534};
    char queued[64];
    const DevCmdResult r = device_cmd_set_json(kIeee, d.as<JsonVariantConst>(), kTransition[(f >> 1) & 3], queued, sizeof queued);
    if (r != DEVCMD_BAD_ARGS && r != DEVCMD_BAD_VALUE) fuzz_reached();

    if (f & 1) {
        DevCmdValue v;
        DevCmdText t;
        device_cmd_value_from_json(d.as<JsonVariantConst>(), &v, &t);
    }
    return 0;
}
