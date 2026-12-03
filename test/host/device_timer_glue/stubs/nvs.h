// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: the "dev_timer" namespace as a map; writes can be made to fail, and are counted (tries).
#pragma once
#include <cstring>
#include <map>
#include <string>
#include "esp_err.h"
#include "harness.h"
typedef int nvs_handle_t;
enum { NVS_READONLY, NVS_READWRITE };
extern std::map<std::string, std::string> g_nvs;
extern bool                               g_nvs_fail;
extern int                                g_nvs_tries;
inline esp_err_t nvs_open(const char* ns, int, nvs_handle_t* h) {
    OUTSIDE_LOCK("nvs_open");
    *h = 1;
    return std::strcmp(ns, "dev_timer") == 0 ? ESP_OK : ESP_FAIL;
}
inline esp_err_t nvs_set_blob(nvs_handle_t, const char* k, const void* d, size_t n) {
    ++g_nvs_tries;
    if (g_nvs_fail) return ESP_FAIL;
    g_nvs[k] = std::string(static_cast<const char*>(d), n);
    return ESP_OK;
}
inline esp_err_t nvs_commit(nvs_handle_t) { return ESP_OK; }
inline void nvs_close(nvs_handle_t) {}
inline esp_err_t nvs_get_blob(nvs_handle_t, const char* k, void* d, size_t* n) {
    auto it = g_nvs.find(k);
    if (it == g_nvs.end() || it->second.size() > *n) return ESP_FAIL;
    std::memcpy(d, it->second.data(), it->second.size());
    *n = it->second.size();
    return ESP_OK;
}
