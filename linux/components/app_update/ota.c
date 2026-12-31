// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#include "esp_ota_ops.h"
// No image slots: the program is updated as a whole, by the system it runs on.
const esp_partition_t* esp_ota_get_running_partition(void) { return 0; }
const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t* from) { (void)from; return 0; }
esp_err_t esp_ota_invalidate_inactive_ota_data_slot(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t esp_ota_get_state_partition(const esp_partition_t* p, esp_ota_img_states_t* s) {
    (void)p;
    *s = ESP_OTA_IMG_VALID;
    return ESP_OK;
}
