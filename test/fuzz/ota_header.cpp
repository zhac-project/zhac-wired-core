// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Fuzz target: the Zigbee device OTA core (main/device_ota_core.h): the file check, the Query Next Image read and the
// session state machine, driven by events from the input.
//   input: [file_len LE16][file: min(file_len, rest) bytes][events]
//   event: op byte (bit 7: device 2 instead of 1; op % 7 = the kind), then its operand; one cut short is skipped
//     0 query / 1 start: 12 bytes, a Query Next Image frame    2 block: 4 bytes, the offset (LE32)
//     3 end: 1 byte, the status    4 tick: 2 bytes (LE16), seconds added to the clock    5 cancel    6 fail
// Every buffer handed to the code ends at the end of its own heap block, so ASan sees an over-read.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

#include "device_ota_core.h"
#include "fuzz.h"

using namespace devota;

namespace {

std::unique_ptr<uint8_t[]> exact(const uint8_t* p, size_t n) {
    auto b = std::make_unique<uint8_t[]>(n);   // exactly n bytes
    if (n) std::memcpy(b.get(), p, n);
    return b;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const uint8_t* const end = data + size;
    const size_t n = size - 2 < rd16(data) ? size - 2 : rd16(data);
    const auto file = exact(data + 2, n);
    const uint8_t* ev = data + 2 + n;

    Header h{};
    const bool parsed = parse(file.get(), n, &h) == FileErr::None;
    if (parsed) {
        fuzz_reached();
        FUZZ_CHECK(h.header_len >= kHeaderMin && h.total >= h.header_len && uint64_t{h.start} + h.total <= n &&
                       rd32(file.get() + h.start) == kMagic,
                   "ota: a parsed header lies inside the file");
    }

    uint32_t now = 0;
    Session s;
    begin(s, 1, parsed ? h : Header{.total = 1000, .file_version = 1, .header_len = 56, .manuf = 0x117C,
                                    .image_type = 0x2101}, now);
    while (ev < end) {
        const uint8_t op = *ev++;
        const uint64_t ieee = op & 0x80 ? 2 : 1;
        const unsigned kind = op % 7;
        const size_t need = kind <= 1 ? 12 : kind == 2 ? 4 : kind == 3 ? 1 : kind == 4 ? 2 : 0;
        if (static_cast<size_t>(end - ev) < need) continue;   // an operand cut short: the event is skipped
        const uint8_t* const arg = ev;
        ev += need;
        switch (kind) {
            case 0:
            case 1: {
                const auto z = exact(arg, 12);
                Query q;
                if (!parse_query(z.get(), 12, &q)) break;
                fuzz_reached();
                if (kind == 0) on_query(s, ieee, q);
                else on_start(s, ieee, q, now);
                break;
            }
            case 2: on_block(s, rd32(arg), now); break;
            case 3: on_end(s, arg[0]); break;
            case 4: now += rd16(arg); silent(s, now); break;
            case 5: cancel(s); break;
            default: fail(s, "fuzz"); break;
        }
        FUZZ_CHECK(pct(s) >= 0 && pct(s) <= 100, "ota: pct is 0..100");
    }
    return 0;
}
