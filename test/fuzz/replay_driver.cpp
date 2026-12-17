// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The same as embedded-zhc tests/fuzz/replay_driver.cpp: keep the two in step.
//
// replay_driver.cpp — main() for a g++ build of ONE fuzz target (the one with
// LLVMFuzzerTestOneInput), so the fuzz targets run in the normal host tests
// without clang. Build it with -fsanitize=address,undefined
// -fno-sanitize-recover=all.
//
//   <exe> SEEDS_DIR [MUTANTS_PER_SEED=200] [MAX_LEN=65536]
//       pass 1: every seed once; pass 2: MUTANTS_PER_SEED fixed mutations of
//       each (the PRNG is seeded from the seed's file name, so a run is
//       reproducible). An ok-* seed must reach the code under test (the target
//       calls fuzz_reached()); a run that cannot prove it did fails.
//   <exe> FILE
//       one input, once (reproduce a crash, check a regress-* seed).
//
// A crashing input is saved to $FUZZ_OUT (default ".") as
// crash-replay-<exe>-<seed>-<k>, k = "seed" or the mutant number.
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

constexpr std::size_t kSeedBytesMax = 65536;   // all seeds of a target together

std::string g_exe;            // basename of argv[0]
std::string g_out = ".";      // $FUZZ_OUT
unsigned long g_reached = 0;  // fuzz_reached() calls

// What the SIGABRT handler needs, all filled in before an input runs so the
// handler itself only calls open/write/close (async-signal-safe).
volatile sig_atomic_t g_armed = 0;
const std::uint8_t* g_cur = nullptr;
std::size_t g_cur_size = 0;
char g_cur_path[1024];
char g_cur_msg[1280];

void on_abort(int) {
    if (g_armed) {
        g_armed = 0;
        const int fd = open(g_cur_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            std::size_t off = 0;
            while (off < g_cur_size) {
                const ssize_t n = write(fd, g_cur + off, g_cur_size - off);
                if (n <= 0) break;
                off += static_cast<std::size_t>(n);
            }
            close(fd);
        }
        std::size_t len = 0;
        while (g_cur_msg[len]) ++len;
        if (write(2, g_cur_msg, len) < 0) {}
    }
    signal(SIGABRT, SIG_DFL);
    raise(SIGABRT);
}

std::uint64_t fnv1a64(const std::string& s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (const unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    return h;
}

struct Seed {
    std::string name;
    std::vector<std::uint8_t> bytes;
};

// Run one input. It lives in its own heap block, exactly its size, so ASan
// sees any read past the end.
void run(const std::string& seed, const std::string& k, const std::vector<std::uint8_t>& in) {
    auto* block = new std::uint8_t[in.empty() ? 1 : in.size()];
    std::copy(in.begin(), in.end(), block);
    std::snprintf(g_cur_path, sizeof g_cur_path, "%s/crash-replay-%s-%s-%s",
                  g_out.c_str(), g_exe.c_str(), seed.c_str(), k.c_str());
    std::snprintf(g_cur_msg, sizeof g_cur_msg, "replay: %s mutant %s failed; input saved to %s\n",
                  seed.c_str(), k.c_str(), g_cur_path);
    g_cur = block;
    g_cur_size = in.size();
    g_armed = 1;
    LLVMFuzzerTestOneInput(block, in.size());
    g_armed = 0;
    delete[] block;
}

int fail(const std::string& why) {
    std::fprintf(stderr, "%s: FAIL: %s\n", g_exe.c_str(), why.c_str());
    return 1;
}

std::vector<std::uint8_t> slurp(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// One mutant of seeds[si]: 1 + r%4 operations, each picked by r%5, then cut to max_len.
std::vector<std::uint8_t> mutate(const std::vector<Seed>& seeds, std::size_t si, std::uint64_t& state,
                                 std::size_t max_len) {
    auto next = [&state] {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    };
    static const std::uint8_t kBytes[] = {0x00, 0x01, 0x7F, 0x80, 0xFF};
    std::vector<std::uint8_t> m = seeds[si].bytes;
    const unsigned ops = 1 + static_cast<unsigned>(next() % 4);
    for (unsigned i = 0; i < ops; ++i) {
        const std::uint64_t r = next();
        switch (r % 5) {
            case 0:  // flip one bit
                if (!m.empty()) m[(r >> 8) % m.size()] ^= static_cast<std::uint8_t>(1u << ((r >> 4) & 7));
                break;
            case 1:  // set one byte to an interesting value or a random one
                if (!m.empty()) {
                    const std::uint64_t v = next();
                    const std::size_t pick = v % 6;
                    m[(r >> 8) % m.size()] = pick < 5 ? kBytes[pick] : static_cast<std::uint8_t>(v >> 8);
                }
                break;
            case 2:  // truncate
                if (!m.empty()) m.resize((r >> 8) % m.size());
                break;
            case 3: {  // insert 1 + r%8 random bytes
                const std::size_t n = 1 + (r >> 8) % 8;
                std::vector<std::uint8_t> ins(n);
                for (auto& b : ins) b = static_cast<std::uint8_t>(next() >> 8);
                m.insert(m.begin() + static_cast<std::ptrdiff_t>((r >> 16) % (m.size() + 1)), ins.begin(), ins.end());
                break;
            }
            case 4: {  // splice: head of m + tail of another seed
                const auto& o = seeds[(r >> 8) % seeds.size()].bytes;
                const std::size_t head = (r >> 24) % (m.size() + 1);
                const std::size_t from = (next() >> 8) % (o.size() + 1);
                m.resize(head);
                m.insert(m.end(), o.begin() + static_cast<std::ptrdiff_t>(from), o.end());
                break;
            }
        }
    }
    if (m.size() > max_len) m.resize(max_len);
    return m;
}

}  // namespace

extern "C" {
void fuzz_reached() { ++g_reached; }
const char* __asan_default_options() { return "abort_on_error=1"; }
const char* __ubsan_default_options() { return "abort_on_error=1"; }
}

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    g_exe = argc > 0 ? fs::path(argv[0]).filename().string() : "replay";
    if (const char* o = std::getenv("FUZZ_OUT")) g_out = o;
    if (argc < 2 || argc > 4) return fail("usage: SEEDS_DIR [MUTANTS_PER_SEED=200] [MAX_LEN=65536] | FILE");

    struct sigaction sa {};
    sa.sa_handler = on_abort;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGABRT, &sa, nullptr);

    std::error_code ec;
    if (fs::is_regular_file(argv[1], ec)) {   // one input, once
        const fs::path p(argv[1]);
        const unsigned long before = g_reached;
        run(p.filename().string(), "seed", slurp(p));
        std::printf("%s: %s: ok (%s the code)\n", g_exe.c_str(), p.filename().c_str(),
                    g_reached > before ? "reaches" : "does not reach");
        return 0;
    }

    const unsigned long mutants_per_seed = argc > 2 ? std::strtoul(argv[2], nullptr, 10) : 200;
    const std::size_t max_len = argc > 3 ? std::strtoul(argv[3], nullptr, 10) : 65536;

    if (!fs::is_directory(argv[1], ec)) return fail(std::string("no such directory: ") + argv[1]);
    std::vector<Seed> seeds;
    std::size_t total = 0;
    for (const auto& e : fs::directory_iterator(argv[1])) {
        if (!e.is_regular_file()) continue;
        seeds.push_back({e.path().filename().string(), slurp(e.path())});
        total += seeds.back().bytes.size();
    }
    if (seeds.empty()) return fail(std::string("no seed in ") + argv[1]);
    std::sort(seeds.begin(), seeds.end(), [](const Seed& a, const Seed& b) { return a.name < b.name; });
    if (total > kSeedBytesMax) return fail("seeds are " + std::to_string(total) + " bytes in all, over 65536");
    bool has_ok = false;
    for (const auto& s : seeds) {
        if (s.bytes.size() > max_len)
            return fail("seed " + s.name + " is " + std::to_string(s.bytes.size()) + " bytes, over MAX_LEN " +
                        std::to_string(max_len));
        has_ok |= s.name.rfind("ok-", 0) == 0;
    }
    if (!has_ok) return fail(std::string("no ok-* seed in ") + argv[1]);

    // Pass 1: each seed once.
    std::size_t reach = 0;
    for (const auto& s : seeds) {
        const unsigned long before = g_reached;
        run(s.name, "seed", s.bytes);
        const bool reached = g_reached > before;
        reach += reached;
        if (!reached && s.name.rfind("ok-", 0) == 0) return fail(s.name + " does not reach the code");
    }

    // Pass 2: fixed mutations of each seed.
    unsigned long runs = 0;
    for (std::size_t si = 0; si < seeds.size(); ++si) {
        std::uint64_t state = fnv1a64(seeds[si].name) | 1;
        for (unsigned long k = 1; k <= mutants_per_seed; ++k) {
            run(seeds[si].name, std::to_string(k), mutate(seeds, si, state, max_len));
            ++runs;
        }
    }
    std::printf("%s: %zu seeds (%zu reach the code), %lu mutants: ok\n", g_exe.c_str(), seeds.size(), reach, runs);
    return 0;
}
