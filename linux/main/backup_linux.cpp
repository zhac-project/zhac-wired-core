// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "backup_linux.h"
#include "esp_log.h"
#include "lua_engine_scripts.h"
#include "sys_state.h"
#include <algorithm>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>
using namespace backup;

static const char* TAG = "backup";

namespace {
// Names made or removed in a folder are on the disk only after this.
bool sync_folder(const char* path) {
    const int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    const bool ok = fd >= 0 && fsync(fd) == 0;
    if (fd >= 0) close(fd);
    return ok;
}

// The scripts one after another, each: its name in 28 bytes, u32 its length, its text. A record without a name ends them.
struct Scripts : Flash {
    static constexpr size_t kHead = 32;
    static constexpr size_t kSize = (LUA_SCRIPT_MAX * (kHead + LUA_SCRIPT_SRC_MAX) + kHead + kSector - 1) / kSector * kSector;
    std::vector<uint8_t> m;
    uint32_t size() const override { return kSize; }
    bool read(uint32_t off, void* dst, size_t n) override {
        if (off + n > kSize) return false;
        if (off == 0) pack();   // every pass of backup_core.h's snapshot() sees the folder as it is then
        memcpy(dst, m.data() + off, n);
        return true;
    }
    bool write(uint32_t off, const void* src, size_t n) override {
        if (off + n > m.size()) return false;
        memcpy(m.data() + off, src, n);
        return true;
    }
    bool erase(uint32_t, size_t) override { m.assign(kSize, 0); return true; }
    bool sync() override { return unpack(); }

    void pack() {
        m.assign(kSize, 0);
        LuaScriptEntry list[LUA_SCRIPT_MAX + 1];
        size_t n = lua_script_cache_list(list, LUA_SCRIPT_MAX + 1);
        if (n > LUA_SCRIPT_MAX) {   // put there by hand: the hub itself saves no more
            n = LUA_SCRIPT_MAX;
            ESP_LOGE(TAG, "more than %d scripts: the backup has only those that the Scripts page shows", LUA_SCRIPT_MAX);
        }
        std::sort(list, list + n, [](auto& a, auto& b) { return strcmp(a.name, b.name) < 0; });   // a folder has no order of its own
        size_t at = 0;
        std::vector<char> text(LUA_SCRIPT_SRC_MAX + 1);
        for (size_t i = 0; i < n; i++) {
            const int len = lua_script_cache_read(list[i].name, text.data(), text.size());
            if (len < 0) {   // too large, put there by hand
                ESP_LOGE(TAG, "script '%s' cannot be read: not in the backup", list[i].name);
                continue;
            }
            strcpy(reinterpret_cast<char*>(&m[at]), list[i].name);
            detail::put32(&m[at + 28], len);
            memcpy(&m[at + kHead], text.data(), len);
            at += kHead + len;
        }
    }
    bool unpack() {
        std::vector<std::pair<std::string, std::string>> scripts;
        for (size_t at = 0; at + kHead <= m.size() && m[at];) {
            const uint32_t len = detail::get32(&m[at + 28]);
            m[at + 27] = 0;
            if (len > LUA_SCRIPT_SRC_MAX || at + kHead + len > m.size()) return false;
            scripts.emplace_back(reinterpret_cast<char*>(&m[at]), std::string(m.begin() + at + kHead, m.begin() + at + kHead + len));
            at += kHead + len;
        }
        LuaScriptEntry any;
        lua_script_cache_list(&any, 1);   // makes the folder, and finishes a save that was cut
        DIR* const d = opendir("scripts");
        if (!d) return false;
        bool ok = true;   // every other script goes, also one put there by hand under a name the hub does not take
        while (const dirent* e = readdir(d)) {
            const std::string file = e->d_name;
            if (file.size() > 4 && file.ends_with(".lua") &&
                std::none_of(scripts.begin(), scripts.end(), [&](auto& s) { return s.first + ".lua" == file; }))
                ok &= unlinkat(dirfd(d), e->d_name, 0) == 0;
        }
        closedir(d);
        if (!ok) return false;
        for (const auto& [name, text] : scripts)
            if (!lua_script_cache_write(name.c_str(), text.c_str())) return false;
        return sync_folder("scripts");   // before the copy goes
    }
};

constexpr char kFile[] = "restore.bin";
struct Stage : Flash {
    int fd = -1;
    uint32_t size() const override { return 4 << 20; }   // a limit, as the slot's on a board; the file is as long as the backup
    bool read(uint32_t off, void* dst, size_t n) override { return pread(fd, dst, n, off) == static_cast<ssize_t>(n); }
    bool write(uint32_t off, const void* src, size_t n) override { return pwrite(fd, src, n, off) == static_cast<ssize_t>(n); }
    bool erase(uint32_t off, size_t n) override {
        static const std::vector<uint8_t> ff(kSector, 0xFF);
        for (; n; off += kSector, n -= kSector)
            if (!write(off, ff.data(), kSector)) return false;
        return true;
    }
    bool sync() override { return fsync(fd) == 0 && sync_folder("."); }
} s_stage;
}  // namespace

Flash* backup_scripts() {
    static Scripts s;
    return &s;
}

Flash* backup_stage(bool fresh) {
    if (s_stage.fd >= 0) close(s_stage.fd);
    s_stage.fd = open(kFile, O_RDWR | O_CLOEXEC | (fresh ? O_CREAT | O_TRUNC : 0), 0600);
    if (s_stage.fd < 0 && !fresh && errno != ENOENT) sys_note_start_failure("full restore: waiting, but the data folder cannot be written");
    return s_stage.fd >= 0 ? &s_stage : nullptr;
}

void backup_stage_drop() {
    if (s_stage.fd >= 0) close(s_stage.fd);
    s_stage.fd = -1;
    unlink(kFile);
}
