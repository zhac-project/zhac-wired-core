// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// coredump_stream -- the chunk loop of GET /api/system/coredump (R9), with the flash read and the HTTP write
// injected, so main/test/host runs it without ESP-IDF.
#pragma once

#include <cstddef>
#include <cstdint>

// Sends `size` bytes in pieces of at most `chunk`, then the empty closing chunk write(nullptr, 0).
//   read(off, n)  -> the n bytes at offset off (valid until the next read), or nullptr when the flash read failed
//   write(p, n)   -> false when the client is gone
// Stops at the first failure and returns false (no closing chunk then); the caller frees its buffer on every path.
template <class ReadFn, class WriteFn>
bool coredump_stream(size_t size, size_t chunk, ReadFn read, WriteFn write) {
    if (chunk == 0) return false;
    for (size_t off = 0; off < size;) {
        const size_t n = size - off < chunk ? size - off : chunk;
        const uint8_t* p = read(off, n);
        if (!p || !write(p, n)) return false;
        off += n;
    }
    return write(static_cast<const uint8_t*>(nullptr), static_cast<size_t>(0));
}
