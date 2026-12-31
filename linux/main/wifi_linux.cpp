// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// wifi_hosted.h on Linux. The system's NetworkManager owns the Wi-Fi and joins the stored network by itself; the hub only
// tells it which one, through nmcli. And only when ZHAC_WIFI is set, on a computer that is there for the hub: one that
// runs on somebody's PC leaves its network alone.
//
// The set-up access point is the one of the boards (components/wifi_hosted): open, "ZHAC-XXXX", 192.168.4.1, by the same
// rule (ap_policy.h). One thing differs: the radio of a small board is an access point or in a network, not both. So the
// access point goes away while the hub tries the network it was given, and comes back when that failed.
#include "wifi_hosted.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ap_policy.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nmcli_text.h"
#include "nvs.h"

static const char* TAG = "wifi";
static constexpr char kNet[] = "zhac-wifi", kNew[] = "zhac-wifi-new", kOld[] = "zhac-wifi-old", kAp[] = "zhac-setup";   // NetworkManager's profiles

using Args = std::vector<std::string>;
struct Job { std::string ssid, pass; };   // no ssid: forget the network

static std::mutex              s_m;   // everything below
static std::condition_variable s_cv;
static std::optional<Job>      s_job;
static std::string             s_ap;            // name of the access point while it is up
static const char*             s_error = "";    // why the last network could not be joined
static std::vector<nmcli::Net> s_seen;          // networks around, from before the access point: with it up the radio may not look
static bool (*s_ap_disabled)() = nullptr;
static std::atomic<bool> s_ending{false};

// The Wi-Fi interface: the one ZHAC_WIFI names, or the first there is. "" while there is none.
static std::string interface() {
    const char* set = std::getenv("ZHAC_WIFI");
    if (!set || !*set) return "";
    std::error_code e;
    const std::filesystem::path all = "/sys/class/net";
    if (std::strcmp(set, "auto")) return std::filesystem::exists(all / set, e) ? set : "";
    std::string first;
    for (std::filesystem::directory_iterator i(all, e), end; !e && i != end; i.increment(e)) {
        const std::string name = i->path().filename();
        if (std::filesystem::exists(i->path() / "phy80211", e) && (first.empty() || name < first)) first = name;
    }
    return first;
}
bool wifi_hosted_there() {
    const char* set = std::getenv("ZHAC_WIFI");
    return set && *set;
}

// Runs nmcli; its exit code (10: there is no such profile), -1 when it could not run or took longer than `seconds`. A password is seen in the list of processes for as long as
// that takes, by whoever is signed in to this computer.
static int nm(const Args& args, std::string* out = nullptr, std::string* err = nullptr, int seconds = 100) {   // above every -w used here
    std::vector<char*> argv = {const_cast<char*>("nmcli")};
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    std::vector<char*> env;
    for (char** e = environ; *e; e++) if (std::strncmp(*e, "LC_", 3) && std::strncmp(*e, "LANG", 4)) env.push_back(*e);
    env.push_back(const_cast<char*>("LC_ALL=C.UTF-8"));   // its words in English, names of networks as they are
    env.push_back(nullptr);

    int o[2], e[2];
    if (pipe2(o, O_CLOEXEC)) return -1;
    if (pipe2(e, O_CLOEXEC)) { close(o[0]); close(o[1]); return -1; }
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&files, o[1], 1);
    posix_spawn_file_actions_adddup2(&files, e[1], 2);
    posix_spawn_file_actions_addclosefrom_np(&files, 3);   // the page's port and connections are not nmcli's
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attr, &none);   // the hub's threads block the signals that end it
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK);
    pid_t pid = 0;
    const int bad = posix_spawnp(&pid, "nmcli", &files, &attr, argv.data(), env.data());
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    close(o[1]);
    close(e[1]);
    if (bad) {
        close(o[0]);
        close(e[0]);
        ESP_LOGE(TAG, "nmcli (NetworkManager) does not run: %s", std::strerror(bad));
        return -1;
    }
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    pollfd in[2] = {{o[0], POLLIN, 0}, {e[0], POLLIN, 0}};
    bool hung = false;
    while (in[0].fd >= 0 || in[1].fd >= 0) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
        if (left <= 0) { hung = true; break; }
        if (poll(in, 2, static_cast<int>(left)) < 0 && errno != EINTR) break;
        for (int i = 0; i < 2; i++) {
            if (in[i].fd < 0 || !in[i].revents) continue;
            char buf[1024];
            const ssize_t n = read(in[i].fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { in[i].fd = -1; continue; }
            if (std::string* to = i ? err : out; to && to->size() < 65536) to->append(buf, static_cast<size_t>(n));
        }
    }
    close(o[0]);
    close(e[0]);
    if (hung) kill(pid, SIGKILL);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return !hung && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static constexpr int kAsk = 10;   // seconds for a question: the page waits for the answer

static std::vector<nmcli::Net> look(const std::string& ifc, bool fresh, bool* ok = nullptr) {
    std::string out;
    const int rc = nm({"-w", "20", "-t", "-f", "IN-USE,SIGNAL,SECURITY,SSID", "device", "wifi", "list", "ifname", ifc, "--rescan", fresh ? "yes" : "no"},
                      &out, nullptr, fresh ? 25 : kAsk);
    if (ok) *ok = rc == 0;
    return nmcli::networks(out);
}

static bool profile(const char* name) { return nm({"-t", "-f", "connection.id", "connection", "show", "id", name}, nullptr, nullptr, kAsk) == 0; }
static bool retitle(const char* from, const char* to) { return nm({"connection", "modify", "id", from, "connection.id", to}) == 0; }

// ── Has a network ever held here? Then the hub counts as set up (ap_policy.h) ────────────────
static bool remembered() {
    nvs_handle_t h;
    uint8_t seen = 0;
    if (nvs_open("wifi_sta", NVS_READONLY, &h) != ESP_OK) return false;
    nvs_get_u8(h, "net_seen", &seen);
    nvs_close(h);
    return seen;
}
static void remember(bool seen) {
    nvs_handle_t h;
    if (nvs_open("wifi_sta", NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_u8(h, "net_seen", seen) == ESP_OK) nvs_commit(h);
    nvs_close(h);
}

// ── The access point ─────────────────────────────────────────────────────
static bool ap_open(const std::string& ifc) {
    std::vector<nmcli::Net> seen = look(ifc, true);
    char mac[18] = "";
    if (FILE* f = std::fopen(("/sys/class/net/" + ifc + "/address").c_str(), "re")) {
        if (!std::fgets(mac, sizeof mac, f)) mac[0] = '\0';
        std::fclose(f);
    }
    unsigned a = 0, b = 0;
    std::sscanf(mac, "%*x:%*x:%*x:%*x:%x:%x", &a, &b);
    char name[16];
    std::snprintf(name, sizeof name, "ZHAC-%02X%02X", a & 0xFF, b & 0xFF);
    std::string err;
    // save no: only in NetworkManager's memory. shared: it gives out addresses, and names through dnsmasq.
    if (nm({"connection", "add", "save", "no", "type", "wifi", "ifname", ifc, "con-name", kAp, "autoconnect", "no", "ssid", name,
            "802-11-wireless.mode", "ap", "802-11-wireless.band", "bg", "ipv4.method", "shared", "ipv4.addresses", "192.168.4.1/24",
            "ipv6.method", "disabled"}, nullptr, &err) != 0 || s_ending ||
        nm({"-w", "30", "connection", "up", "id", kAp}, nullptr, &err) != 0) {
        ESP_LOGE(TAG, "access point failed: %.200s", err.c_str());
        nm({"connection", "delete", "id", kAp});
        return false;
    }
    ESP_LOGW(TAG, "no network -- open access point \"%s\" up: join it and the web UI opens (or browse to 192.168.4.1), "
                  "then Settings > WiFi", name);
    const std::lock_guard l(s_m);
    s_ap = name;
    s_seen = std::move(seen);
    return true;
}
// False: it may still be open, to be tried again.
static bool ap_close(const char* why) {
    std::string err;
    if (const int rc = nm({"-w", "15", "connection", "delete", "id", kAp}, nullptr, &err); rc != 0 && rc != 10) {
        ESP_LOGE(TAG, "the access point does not close (%s): %.200s", why, err.c_str());
        return false;
    }
    ESP_LOGI(TAG, "access point closed (%s)", why);
    const std::lock_guard l(s_m);
    s_ap.clear();
    return true;
}
// The hub ends: nobody would be left to close it, nor one that is just opening.
static void ap_end() { s_ending = true; nm({"-w", "15", "connection", "delete", "id", kAp}, nullptr, nullptr, 20); }

// ── Jobs from the page ───────────────────────────────────────────────────
// The old network stays until the new one works. True when the hub is in the new one.
static bool join(const std::string& ifc, const Job& j) {
    ESP_LOGI(TAG, "joining \"%s\"", j.ssid.c_str());
    nm({"connection", "delete", "id", kNew});
    const std::vector<nmcli::Net> around = look(ifc, true);
    const bool seen = std::any_of(around.begin(), around.end(), [&](const nmcli::Net& n) { return n.ssid == j.ssid; });
    Args a = {"-w", "60", "device", "wifi", "connect", j.ssid, "ifname", ifc, "name", kNew};
    if (!j.pass.empty()) a.insert(a.end(), {"password", j.pass});
    if (!seen) a.insert(a.end(), {"hidden", "yes"});
    std::string err;
    const int rc = nm(a, nullptr, &err);
    const char* why = "";
    if (rc != 0) why = !seen ? "not_found" : err.find("ecrets were required") != std::string::npos ? "password" : "failed";
    {
        const std::lock_guard l(s_m);
        s_error = why;
    }
    if (rc != 0) {
        ESP_LOGW(TAG, "cannot join \"%s\": %.200s", j.ssid.c_str(), err.c_str());
        nm({"connection", "delete", "id", kNew});
        return false;
    }
    // One name for the network in use. In steps that leave the old one or the new one, whenever the hub is cut off.
    nm({"connection", "delete", "id", kOld});
    retitle(kNet, kOld);
    // Tried for ever, not four times; and no sleep between beacons, which makes every answer late.
    if (nm({"connection", "modify", "id", kNew, "connection.id", kNet, "connection.autoconnect-retries", "0", "802-11-wireless.powersave", "2"}, nullptr, &err) != 0) {
        ESP_LOGE(TAG, "\"%s\" cannot be kept: %.200s", j.ssid.c_str(), err.c_str());
        retitle(kOld, kNet);
        nm({"connection", "delete", "id", kNew});
        const std::lock_guard l(s_m);
        s_error = "failed";
        return false;
    }
    nm({"connection", "delete", "id", kOld});
    ESP_LOGI(TAG, "joined \"%s\"", j.ssid.c_str());
    return true;
}
static void forget(const std::string& ifc) {
    std::string out;   // also a network the hub did not set, as one from the SD card's settings
    nm({"-t", "-e", "no", "-g", "GENERAL.CONNECTION", "device", "show", ifc}, &out);
    if (!out.empty() && out.back() == '\n') out.pop_back();
    if (!out.empty() && out != kNet) nm({"connection", "delete", "id", out});
    nm({"connection", "delete", "id", kNet});
    ESP_LOGI(TAG, "network forgotten");
}

static bool has_network() {   // another one than the access point's own
    esp_netif_ip_info_t i{};
    return esp_netif_get_ip_info(nullptr, &i) == ESP_OK && i.ip.addr && i.ip.addr != ESP_IP4TOADDR(192, 168, 4, 1);
}

static void wifi_task(void*) {
    using clock = std::chrono::steady_clock;
    // What a hub that was cut off left: its access point, and a change of the network half done (join()).
    nm({"connection", "delete", "id", kAp});
    if (!profile(kNet)) retitle(kOld, kNet);
    else nm({"connection", "delete", "id", kOld});
    nm({"connection", "delete", "id", kNew});
    bool set_up = remembered() || profile(kNet), settled = false, done = false, ap = false;
    std::optional<clock::time_point> down, up, opened;
    for (;;) {
        std::optional<Job> job;
        {
            std::unique_lock l(s_m);
            s_cv.wait_for(l, std::chrono::seconds(1), [] { return s_job.has_value(); });
            job.swap(s_job);
        }
        const std::string ifc = interface();
        const auto open = [&] {
            ap = ap_open(ifc);
            opened = clock::now();
            if (!ap) down = clock::now();   // again after the same time; NetworkManager may start later than the hub
        };
        if (job && !ifc.empty()) {
            const bool was_ap = ap;
            if (ap) {
                vTaskDelay(pdMS_TO_TICKS(1500));   // the page's answer first
                ap = !ap_close("joining a network");
            }
            if (job->ssid.empty()) {
                forget(ifc);
                remember(false);
                set_up = settled = done = false;   // as a new hub: without a network the access point opens again
            } else if (!join(ifc, *job)) {
                const bool back = profile(kNet) && nm({"-w", "60", "connection", "up", "id", kNet}) == 0;
                if (!back && was_ap && !ap) open();   // whoever mistyped the password is still waiting for it
            } else if (ap) {
                ap = !ap_close("joined a network");
            }
            down.reset();
            up.reset();
            continue;
        }
        if (ifc.empty()) continue;
        const auto now = clock::now();
        if (has_network()) { down.reset(); if (!up) up = now; }
        else               { up.reset(); if (!down) down = now; }
        const auto held = [now](const std::optional<clock::time_point>& t) {
            return t ? static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - *t).count()) : 0u;
        };
        if (held(up) >= kApGraceMs) {
            if (!set_up) remember(true);
            set_up = settled = true;
        }
        const bool disabled = s_ap_disabled && s_ap_disabled();
        // With the access point up a network can only be a cable, and would be open to whoever joins: no 2 minutes then.
        const int step = done ? 0 : ap_step(ap, disabled, set_up, settled, held(down), ap && up ? kApGraceMs : held(up), held(opened));
        if (step > 0) {
            open();
        } else if (step < 0) {
            done = ap_close(disabled ? "turned off in settings" : up ? "a cable is in" : "open too long");
            ap = !done;
        }
    }
}

void wifi_hosted_start(bool (*ap_disabled)()) {
    if (!wifi_hosted_there()) return;
    s_ap_disabled = ap_disabled;
    const std::string ifc = interface();
    if (ifc.empty()) ESP_LOGW(TAG, "ZHAC_WIFI is set, but there is no Wi-Fi interface");
    else ESP_LOGI(TAG, "Wi-Fi on %s, through NetworkManager", ifc.c_str());
    esp_register_shutdown_handler(ap_end);
    xTaskCreate(wifi_task, "TaskWifi", 16384, nullptr, 2, nullptr);
}

void wifi_hosted_status(WifiStatus* out) {
    *out = {};
    const std::string ifc = interface();
    if (ifc.empty()) return;
    out->ready = true;
    {
        const std::lock_guard l(s_m);
        out->error = s_error;
        std::snprintf(out->ap_ssid, sizeof out->ap_ssid, "%s", s_ap.c_str());
    }
    std::string text;
    if (!out->ap_ssid[0]) {
        for (const nmcli::Net& n : look(ifc, false)) {
            if (!n.in_use) continue;
            std::snprintf(out->ssid, sizeof out->ssid, "%s", n.ssid.c_str());
            out->rssi = static_cast<int8_t>(n.rssi);
        }
        nm({"-t", "-f", "IP4.ADDRESS", "device", "show", ifc}, &text, nullptr, kAsk);
        for (const std::string_view line : nmcli::lines(text)) {   // IP4.ADDRESS[1]:192.168.1.5/24
            const std::vector<std::string> f = nmcli::fields(line);
            if (f.size() == 2 && !out->ip[0]) std::snprintf(out->ip, sizeof out->ip, "%s", f[1].substr(0, f[1].find('/')).c_str());
        }
        out->connected = out->ssid[0] && out->ip[0];
    }
    if (!out->connected) {   // the network it is to join
        text.clear();
        nm({"-t", "-e", "no", "-g", "802-11-wireless.ssid", "connection", "show", "id", kNet}, &text, nullptr, kAsk);
        std::snprintf(out->ssid, sizeof out->ssid, "%.*s", static_cast<int>(text.find('\n') == std::string::npos ? text.size() : text.find('\n')), text.c_str());
        out->ip[0] = '\0';
        out->rssi = 0;
    }
    out->configured = out->ssid[0] != '\0';
}

int wifi_hosted_scan(WifiAp* out, size_t max) {
    const std::string ifc = interface();
    if (ifc.empty() || !out) return -1;
    std::vector<nmcli::Net> found;
    bool ok = true;
    {
        const std::lock_guard l(s_m);
        if (!s_ap.empty()) found = s_seen;
    }
    if (found.empty()) found = look(ifc, true, &ok);
    if (!ok) return -1;
    size_t n = 0;
    for (const nmcli::Net& f : found) {
        if (n == max) break;
        if (f.ssid.rfind("ZHAC-", 0) == 0 && f.in_use) continue;   // the hub's own access point
        WifiAp& a = out[n++];
        a = {};
        std::snprintf(a.ssid, sizeof a.ssid, "%s", f.ssid.c_str());
        a.rssi = static_cast<int8_t>(f.rssi);
        a.open = f.open;
    }
    return static_cast<int>(n);
}

bool wifi_hosted_connect(const char* ssid, const char* pass) {
    if (!ssid || std::strlen(ssid) > 32) return false;
    if (!pass) pass = "";
    if (std::strlen(pass) > 64) return false;
    const std::lock_guard l(s_m);
    s_job = Job{ssid, pass};
    s_error = "";
    s_cv.notify_one();
    return true;
}
