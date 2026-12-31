// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "esp_spiffs.h"
#include <errno.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
esp_err_t esp_vfs_spiffs_register(const esp_vfs_spiffs_conf_t* c) {
    return mkdir(c->base_path, 0700) == 0 || errno == EEXIST ? ESP_OK : ESP_FAIL;
}
esp_err_t esp_spiffs_info(const char* label, size_t* total, size_t* used) {
    (void)label;
    struct statvfs s;
    if (statvfs(".", &s) != 0) return ESP_FAIL;
    *total = (size_t)s.f_blocks * s.f_frsize;
    *used = (size_t)(s.f_blocks - s.f_bfree) * s.f_frsize;
    return ESP_OK;
}
