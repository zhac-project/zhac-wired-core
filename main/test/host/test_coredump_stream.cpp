// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The core dump download's chunk loop (coredump_stream.h, R9): a 64 KB image in 4 KB chunks is 16 writes plus the empty
// closing chunk; a writer or reader that fails stops it; nothing is read past the image.
#include "coredump_stream.h"

#include <cstdio>
#include <cstring>
#include <vector>

static int g_fail = 0;
#define CHECK(c, m) do { if (c) std::printf("PASS: %s\n", m); else { std::printf("FAIL: %s\n", m); g_fail++; } } while (0)

namespace {
constexpr size_t k64K = 64 * 1024, k4K = 4096;

struct Rig {
    std::vector<uint8_t> image;
    std::vector<uint8_t> buf = std::vector<uint8_t>(k4K);
    std::vector<size_t> sizes;          // length of every write; 0 = the closing chunk
    std::vector<uint8_t> got;
    size_t reads = 0, max_read = 0, fail_write_at = 0, fail_read_at = 0;   // 1-based; 0 = never
    explicit Rig(size_t n) : image(n) { for (size_t i = 0; i < n; i++) image[i] = static_cast<uint8_t>(i * 7 + (i >> 8)); }
    bool run(size_t chunk) {
        return coredump_stream(
            image.size(), chunk,
            [&](size_t off, size_t n) -> const uint8_t* {
                reads++;
                if (n > max_read) max_read = n;
                if (fail_read_at && reads == fail_read_at) return nullptr;
                std::memcpy(buf.data(), image.data() + off, n);
                return buf.data();
            },
            [&](const uint8_t* p, size_t n) {
                sizes.push_back(n);
                if (fail_write_at && sizes.size() == fail_write_at) return false;
                if (n) got.insert(got.end(), p, p + n);
                return true;
            });
    }
};
}  // namespace

int main() {
    {   // the full partition: exactly 16 writes of 4 KB, then the empty closing chunk, and the bytes arrive in order
        Rig r(k64K);
        const bool ok = r.run(k4K);
        CHECK(ok, "64k_ok");
        CHECK(r.sizes.size() == 17, "64k_is_16_chunks_plus_the_terminator");
        bool all4k = r.sizes.size() == 17;
        for (size_t i = 0; all4k && i < 16; i++) all4k = r.sizes[i] == k4K;
        CHECK(all4k && r.sizes[16] == 0, "64k_chunks_are_4k_and_the_last_is_empty");
        CHECK(r.got == r.image, "64k_bytes_in_order");
        CHECK(r.reads == 16 && r.max_read == k4K, "64k_reads_never_exceed_the_chunk");
    }
    {   // a size that is not a multiple: the last chunk is the rest, nothing is read past the image
        Rig r(k4K * 2 + 100);
        CHECK(r.run(k4K) && r.sizes.size() == 4 && r.sizes[2] == 100 && r.sizes[3] == 0, "tail_chunk_is_the_rest");
        CHECK(r.got == r.image && r.max_read == k4K, "tail_bytes_exact");
    }
    {   // smaller than one chunk
        Rig r(10);
        CHECK(r.run(k4K) && r.sizes.size() == 2 && r.sizes[0] == 10 && r.sizes[1] == 0, "short_image_one_chunk");
    }
    {   // size 0: only the terminator, no read
        Rig r(0);
        CHECK(r.run(k4K) && r.sizes.size() == 1 && r.sizes[0] == 0 && r.reads == 0, "size_0_only_the_terminator");
    }
    {   // a writer error at chunk 3 (a client that went away): the loop stops there, returns false, no terminator
        Rig r(k64K);
        r.fail_write_at = 3;
        CHECK(!r.run(k4K), "writer_error_returns_false");
        CHECK(r.sizes.size() == 3 && r.reads == 3, "writer_error_stops_the_loop");
    }
    {   // a failing closing chunk is a failure too
        Rig r(k64K);
        r.fail_write_at = 17;
        CHECK(!r.run(k4K) && r.sizes.size() == 17, "terminator_error_returns_false");
    }
    {   // a flash read error: no write of garbage, no terminator
        Rig r(k64K);
        r.fail_read_at = 2;
        CHECK(!r.run(k4K) && r.sizes.size() == 1 && r.reads == 2, "read_error_stops_without_writing");
    }
    {   // a zero chunk would never advance
        Rig r(100);
        CHECK(!r.run(0) && r.sizes.empty() && r.reads == 0, "chunk_0_refused");
    }

    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\ncoredump_stream OK\n", g_fail);
    return g_fail;
}
