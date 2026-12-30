// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Network import (R2): the network the next boot forms. main/zb_import.cpp stages it in NVS (namespace kNs, the blob
// under kStageKey, then the mark kMarkKey = 1, written last) and restarts; esp_zigbee_backend.cpp's
// network_import_if_marked() takes it back before the stack starts. Here, not in main/, because that boot path
// decodes it and components never include main/ headers. Pure C++, no IDF: host check test/host/zb_import/.
//
// THE BLOB AND THE STAGE HOLD THE NETWORK KEY: never log them; wipe() every copy once it is used.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace zbstage {

constexpr char kNs[] = "zb_import", kStageKey[] = "stage", kMarkKey[] = "mark";

// Addresses as the hub writes them everywhere (ZapDevice::ieee_addr, the coordinator pin, the import file): numbers,
// most significant byte first. The key in byte order, as the stack takes it.
struct Stage {
    uint64_t coordinator_ieee;
    uint16_t pan_id;
    uint64_t ext_pan;
    uint8_t  channel;      // 11..26
    uint8_t  key[16];
    uint8_t  update_id;    // counts the network's channel changes
    uint32_t min_fc;       // the NWK frame counter the formed network sends above (backup::fc_target)
};

// "ZHACIM02" (02 is the version), the fields little-endian (64-bit ones as eui64_to_le writes them), then the
// CRC-32 of all that: 8 + 8 + 2 + 8 + 1 + 16 + 1 + 4 + 4.
constexpr size_t kStageLen = 52;

// The stack's EUI-64 and extended PAN id (ezb_eui64_s) are little-endian byte arrays: 00124b0012345678 is
// 78 56 34 12 00 4b 12 00 there and on the air. The one place the hub's numbers become those bytes and back.
inline void eui64_to_le(uint64_t v, uint8_t* out) {
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)(v >> (8 * i));
}
inline uint64_t eui64_from_le(const uint8_t* in) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | in[i];
    return v;
}

// A memset the compiler cannot drop: a key copy is dead right after it.
inline void wipe(void* p, size_t n) {
    volatile uint8_t* b = static_cast<volatile uint8_t*>(p);
    while (n--) *b++ = 0;
}

// CRC-32, IEEE 802.3 (reflected 0xEDB88320), as main/log_cloud_core.cpp's.
inline uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

// kStageLen, or 0 when `out` has less room. The values are not checked here: the apply validated them.
inline size_t encode_stage(const Stage& s, uint8_t* out, size_t cap) {
    if (!out || cap < kStageLen) return 0;
    const auto put32 = [](uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); };
    memcpy(out, "ZHACIM02", 8);
    eui64_to_le(s.coordinator_ieee, out + 8);
    out[16] = (uint8_t)s.pan_id;
    out[17] = (uint8_t)(s.pan_id >> 8);
    eui64_to_le(s.ext_pan, out + 18);
    out[26] = s.channel;
    memcpy(out + 27, s.key, 16);
    out[43] = s.update_id;
    put32(out + 44, s.min_fc);
    put32(out + 48, crc32(out, 48));
    return kStageLen;
}

// What a boot does with what it finds under kNs (esp_zigbee_backend.cpp network_import_if_marked): the mark means the
// apply finished, so the stage is formed (a missing or damaged one is reported there); a stage without its mark is an
// apply cut short, dropped so the key does not stay at rest.
enum class BootStep : uint8_t { Nothing, Import, DropStage };
inline BootStep boot_step(bool mark, bool stage) {
    return mark ? BootStep::Import : stage ? BootStep::DropStage : BootStep::Nothing;
}

// False, `*out` untouched, unless `in` is exactly one whole blob of this version with a channel 11..26 (the boot path
// shifts by it).
inline bool decode_stage(const uint8_t* in, size_t len, Stage* out) {
    if (!in || !out || len != kStageLen || memcmp(in, "ZHACIM02", 8) != 0) return false;
    const auto get32 = [](const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; };
    if (get32(in + 48) != crc32(in, 48) || in[26] < 11 || in[26] > 26) return false;
    out->coordinator_ieee = eui64_from_le(in + 8);
    out->pan_id = (uint16_t)(in[16] | in[17] << 8);
    out->ext_pan = eui64_from_le(in + 18);
    out->channel = in[26];
    memcpy(out->key, in + 27, 16);
    out->update_id = in[43];
    out->min_fc = get32(in + 44);
    return true;
}

}  // namespace zbstage
