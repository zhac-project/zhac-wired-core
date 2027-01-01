// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// What IDF's NVS takes for a flash chip is a copy of storage.bin in memory. NVS keeps its records whole by the order of
// its writes: the new one first, then the old one is marked erased, often in another page. A file does not keep that
// order: the kernel writes back what it likes first, and a power cut could leave neither. So a save (nvs_commit, or the
// end of the program) is all or nothing: the changed pages go to the file "journal" first, then to storage.bin, and a
// journal found whole at the start is written once more. test/powercut.mjs checks it. A folder that cannot be written when
// the hub starts (a worn-out card turns read-only) is used as it is: changes stay in memory (test/readonly.mjs).
#include "esp_partition.h"
#include "esp_private/partition_linux.h"
#include "esp_rom_crc.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "storage.h"
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

extern const uint8_t table_start[] asm("_binary_partition_table_bin_start");
extern const uint8_t table_end[] asm("_binary_partition_table_bin_end");

static constexpr size_t kPage = 4096;
static constexpr size_t kStorageSize = 0xD000 + 0x10000 + 0x20000 + 0x100000 + 0x3000;   // partitions.csv, up to the last whole 64 KB

struct Head { char magic[8]; uint32_t size, crc; };        // of the journal; then a Page for each changed page
struct Page { uint32_t at; uint8_t data[kPage]; };
static constexpr char kMagic[9] = "ZHACJRN1";

static std::mutex s_saving;            // one save at a time
static std::mutex s_mem;               // taken for every write of NVS, so that a save sees none half done
static uint8_t* s_now;                 // the storage as NVS sees it
static std::vector<uint8_t> s_saved;   // as it is in storage.bin
static std::vector<uint8_t> s_left;    // a journal that did not get into storage.bin whole
static std::atomic<int> s_errno{0};    // why the last save failed
static int s_file = -1, s_journal = -1;
static bool s_read_only = false;      // since the start: nothing is saved

static bool put(int fd, const void* data, size_t n, off_t at) {
    for (const char* p = static_cast<const char*>(data); n;) {
        const ssize_t k = pwrite(fd, p, n, at);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return false;
        p += k, at += k, n -= k;
    }
    return true;
}

// The pages of a whole journal into storage.bin. The journal is void after that, though maybe not on the disk yet: who
// puts back a copy of storage.bin by hand puts back the whole folder.
static bool apply(const std::vector<uint8_t>& journal) {
    const auto* p = reinterpret_cast<const Page*>(journal.data() + sizeof(Head));
    const size_t n = (journal.size() - sizeof(Head)) / sizeof(Page);
    for (size_t i = 0; i < n; i++)
        if (!put(s_file, p[i].data, kPage, p[i].at)) return false;
    if (fdatasync(s_file)) return false;
    for (size_t i = 0; i < n; i++) memcpy(&s_saved[p[i].at], p[i].data, kPage);
    static constexpr Head kVoid{};
    put(s_journal, &kVoid, sizeof kVoid, 0);
    return true;
}

static bool failed() {
    const int e = errno;
    if (s_errno.exchange(e) != e) fprintf(stderr, "zhacd: the data folder cannot be written: %s\n", strerror(e));
    return false;
}
const char* storage_save_error() { return s_errno ? strerrordesc_np(s_errno) : nullptr; }

bool storage_save() {
    std::lock_guard saving(s_saving);
    if (s_read_only) return false;
    if (!s_now) return true;
    // storage.bin may be half old and half new now, and only this journal can mend that: first it, then another.
    if (!s_left.empty()) {
        if (!apply(s_left)) return failed();
        s_left = {};
    }
    std::vector<uint8_t> j(sizeof(Head));
    {
        std::lock_guard mem(s_mem);
        for (uint32_t at = 0; at < s_saved.size(); at += kPage) {
            if (!memcmp(s_now + at, &s_saved[at], kPage)) continue;
            const auto* b = reinterpret_cast<const uint8_t*>(&at);
            j.insert(j.end(), b, b + sizeof at);
            j.insert(j.end(), s_now + at, s_now + at + kPage);
        }
    }
    if (j.size() == sizeof(Head)) { s_errno = 0; return true; }
    auto* h = reinterpret_cast<Head*>(j.data());
    memcpy(h->magic, kMagic, sizeof h->magic);
    h->size = j.size() - sizeof(Head);
    h->crc = esp_rom_crc32_le(0, j.data() + sizeof(Head), h->size);
    if (!put(s_journal, j.data(), j.size(), 0) || fdatasync(s_journal)) return failed();
    if (!apply(j)) {
        const int e = errno;
        s_left = std::move(j);
        errno = e;
        return failed();
    }
    s_errno = 0;
    return true;
}

[[noreturn]] static void fail(const char* what) {
    fprintf(stderr, "zhacd: %s: %s\n", what, strerror(errno));
    exit(1);
}

static void read_only() {
    failed();
    s_read_only = true;
    fprintf(stderr, "zhacd: going on with what was saved; changes last until the next start\n");
}

// A new storage file looks like erased flash with the partition table in it. Written beside and renamed: a power cut
// leaves either no file or a whole one.
static bool make_storage() {
    if (access("storage.bin", F_OK) == 0) return false;
    std::string img(kStorageSize, '\xff');
    img.replace(CONFIG_PARTITION_TABLE_OFFSET, table_end - table_start, reinterpret_cast<const char*>(table_start), table_end - table_start);
    const int fd = open("storage.new", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0 || !put(fd, img.data(), img.size(), 0) || fsync(fd) || close(fd) || rename("storage.new", "storage.bin")) fail("storage.bin");
    return true;
}

void storage_open() {
    const bool made = make_storage();   // an old journal does not belong to a new file
    s_file = open("storage.bin", O_RDWR | O_CLOEXEC);
    s_journal = open("journal", O_RDWR | O_CREAT | O_CLOEXEC | (made ? O_TRUNC : 0), 0600);
    const int dir = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (s_file < 0 || s_journal < 0 || dir < 0 || fsync(dir)) {
        if (made) {   // nothing was saved yet: say it before somebody sets up the hub, and at the next start too
            const int e = errno;
            unlink("storage.bin");
            errno = e;
            fail("storage.bin");
        }
        read_only();
        close(s_file), close(s_journal);
        s_file = open("storage.bin", O_RDONLY | O_CLOEXEC);
        s_journal = open("journal", O_RDONLY | O_CLOEXEC);
        if (s_journal < 0 && errno != ENOENT) fail("journal");   // storage.bin may be half written, and nothing would tell
    }
    close(dir);
    const off_t size = lseek(s_file, 0, SEEK_END), jsize = s_journal < 0 ? 0 : lseek(s_journal, 0, SEEK_END);
    if (size < 0 || jsize < 0) fail("storage.bin");
    if (size % kPage) { errno = EINVAL; fail("storage.bin"); }
    s_saved.resize(size);

    std::vector<uint8_t> j(jsize);
    if (jsize && pread(s_journal, j.data(), j.size(), 0) != jsize) fail("journal");
    const auto* h = reinterpret_cast<const Head*>(j.data());
    const bool whole = j.size() > sizeof(Head) && !memcmp(h->magic, kMagic, sizeof h->magic) && h->size <= j.size() - sizeof(Head) && h->size % sizeof(Page) == 0
        && h->crc == esp_rom_crc32_le(0, j.data() + sizeof(Head), h->size);
    const auto* p = reinterpret_cast<const Page*>(j.data() + sizeof(Head));
    const size_t n = whole ? h->size / sizeof(Page) : 0;
    for (size_t i = 0; i < n; i++)
        if (p[i].at % kPage || p[i].at >= s_saved.size()) { errno = EINVAL; fail("journal"); }
    if (n && !s_read_only) {   // before the file is read: a page torn by the power cut can be unreadable until it is written
        j.resize(sizeof(Head) + h->size);
        if (apply(j)) printf("zhacd: finished the save a power cut had stopped\n");
        else read_only();
    }
    if (pread(s_file, s_saved.data(), size, 0) != size) fail("storage.bin");
    if (s_read_only) for (size_t i = 0; i < n; i++) memcpy(&s_saved[p[i].at], p[i].data, kPage);
    // IDF opens a file for writing and maps it; only its size counts, the content comes from s_saved.
    const int shape = memfd_create("storage", MFD_CLOEXEC);
    if (shape < 0 || ftruncate(shape, size)) fail("memory for the storage");
    snprintf(esp_partition_get_file_mmap_ctrl_input()->flash_file_name, PATH_MAX, "/proc/self/fd/%d", shape);
    if (s_read_only) return;
    // Room for the largest journal now: then a save works on a full disk too.
    if (const int e = posix_fallocate(s_journal, 0, sizeof(Head) + size / kPage * sizeof(Page)))
        fprintf(stderr, "zhacd: no room for the journal: %s\n", strerror(e));
}

extern "C" {
esp_err_t __real_esp_partition_file_mmap(const uint8_t** start);
esp_err_t __wrap_esp_partition_file_mmap(const uint8_t** start) {
    const esp_err_t e = __real_esp_partition_file_mmap(start);
    if (e != ESP_OK) return e;
    std::lock_guard saving(s_saving);
    // IDF maps the file itself; at the same address now: memory of our own with the same content.
    uint8_t* p = const_cast<uint8_t*>(*start);
    if (mmap(p, s_saved.size(), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != p) return ESP_ERR_NO_MEM;
    memcpy(p, s_saved.data(), s_saved.size());
    s_now = p;
    return ESP_OK;
}

// nvs::Lock: IDF leaves it empty on Linux, and two tasks at once would spoil the lists and pages of NVS.
static std::mutex s_nvs;
static std::atomic<bool> s_nvs_locks{false};
void __wrap__ZN3nvs4LockC1Ev(void*) { s_nvs.lock(); s_nvs_locks = true; }
void __wrap__ZN3nvs4LockD1Ev(void*) { s_nvs.unlock(); }

// The values of all devices are one save, not one for each: a card that is slow to write would hold up the full backup, and
// the end of the hub, for minutes.
static thread_local bool t_later = false;
void __real__Z23device_shadow_flush_nowv(void);
void __wrap__Z23device_shadow_flush_nowv(void) {
    t_later = true;
    __real__Z23device_shadow_flush_nowv();
    t_later = false;
    storage_save();
}

esp_err_t __real_nvs_commit(nvs_handle_t h);
esp_err_t __wrap_nvs_commit(nvs_handle_t h) {
    const esp_err_t e = __real_nvs_commit(h);
    if (!s_nvs_locks) { fprintf(stderr, "zhacd: NVS has no lock: did IDF rename nvs::Lock?\n"); abort(); }
    if (e != ESP_OK || t_later || storage_save()) return e;
    // Read-only: the change lives in memory and the page says so. An error would only be tried again for ever. Who must know
    // that it is on the disk asks storage_save().
    return s_read_only || s_errno == EROFS ? ESP_OK : ESP_FAIL;
}

esp_err_t __real_esp_partition_write(const esp_partition_t* p, size_t at, const void* src, size_t n);
esp_err_t __wrap_esp_partition_write(const esp_partition_t* p, size_t at, const void* src, size_t n) {
    std::lock_guard mem(s_mem);
    return __real_esp_partition_write(p, at, src, n);
}
esp_err_t __real_esp_partition_write_raw(const esp_partition_t* p, size_t at, const void* src, size_t n);
esp_err_t __wrap_esp_partition_write_raw(const esp_partition_t* p, size_t at, const void* src, size_t n) {
    std::lock_guard mem(s_mem);
    return __real_esp_partition_write_raw(p, at, src, n);
}
esp_err_t __real_esp_partition_erase_range(const esp_partition_t* p, size_t at, size_t n);
esp_err_t __wrap_esp_partition_erase_range(const esp_partition_t* p, size_t at, size_t n) {
    std::lock_guard mem(s_mem);
    return __real_esp_partition_erase_range(p, at, n);
}
}
