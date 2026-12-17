// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Fuzz target: the JSON helpers behind the WebSocket and REST commands.
//   input: [f][body]; the call is picked by the low six bits of f, % 5; the two flag bits are 0x40 and 0x80
//     0 alarm_cfg_from_json (the API form); with 0x40 the config to keep is the defaults, else none
//     1 alarm_cfg_unpack (the stored form)
//     2 user_io_cfg_from_json for a board with GPIOs 2, 3, 4, 20-23 (ADC on 20 and 21); 0x80 = skip the bad rows
//     3 transition_arg on the body's "transition": -1 or 0..65534
//     4 opt_key_parse on the body as a text: a key that parses prints back the same
// "Reached" is the call returning true. The body is the input's tail (the text of sel 4 an exact-size copy with its NUL),
// so ASan sees any read past it.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

#include <ArduinoJson.h>

#include "alarm_core.h"
#include "device_options_key.h"
#include "fuzz.h"
#include "transition_arg.h"
#include "user_io_config.h"

namespace {

void alarm_api(uint8_t f, const char* body, size_t n) {
    static AlarmConfig keep, out;   // ~4.4 KB each
    static bool have_keep = false;
    if (!have_keep) { alarm_cfg_defaults(&keep); have_keep = true; }
    char err[160];
    if (alarm_cfg_from_json(body, n, f & 0x40 ? &keep : nullptr, &out, err, sizeof err)) fuzz_reached();
}

void alarm_stored(const char* body, size_t n) {
    static AlarmConfig out;
    if (alarm_cfg_unpack(body, n, &out)) fuzz_reached();
}

void user_io(uint8_t f, const char* body, size_t n) {
    UserIoCaps caps{};
    for (uint8_t p : {2, 3, 4, 20, 21, 22, 23}) caps.allowed[caps.n_allowed++] = p;
    caps.adc_mask = (1ULL << 20) | (1ULL << 21);
    static UserIoConfig cfg;
    char err[160];
    if (user_io_cfg_from_json(body, n, caps, &cfg, err, sizeof err, (f & 0x80) != 0)) fuzz_reached();
}

void transition(const char* body, size_t n) {
    JsonDocument d;
    if (deserializeJson(d, body, n)) return;
    int32_t ds = 12345;
    if (transition_arg(d["transition"], &ds)) fuzz_reached();
    FUZZ_CHECK(ds == -1 || (ds >= 0 && ds <= 65534), "ws_json: transition is -1 or 0..65534");
}

void option_key(const char* body, size_t n) {
    const auto s = std::make_unique<char[]>(n + 1);   // an exact-size copy and its NUL
    if (n) std::memcpy(s.get(), body, n);
    uint64_t ieee;
    if (!opt_key_parse(s.get(), &ieee)) return;
    fuzz_reached();
    char k[16];
    opt_key(ieee, k);
    FUZZ_CHECK(std::strcmp(k, s.get()) == 0, "ws_json: a parsed option key prints back the same");
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    const uint8_t f = data[0];
    const char* body = reinterpret_cast<const char*>(data + 1);
    const size_t n = size - 1;
    switch ((f & 0x3F) % 5) {
        case 0: alarm_api(f, body, n); break;
        case 1: alarm_stored(body, n); break;
        case 2: user_io(f, body, n); break;
        case 3: transition(body, n); break;
        default: option_key(body, n); break;
    }
    return 0;
}
