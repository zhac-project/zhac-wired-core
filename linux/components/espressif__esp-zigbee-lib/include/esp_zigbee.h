// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Espressif's Zigbee library as the hub's radio code uses it (components/esp_zigbee_backend), on Linux: the same calls,
// answered by a USB stick with TI's coordinator firmware. ezbee/ holds the library's own headers, copied unchanged
// from espressif/esp-zigbee-lib 2.1.0 (Apache-2.0, LICENSE); stick.cpp has the functions the hub calls, no others.
//
// The network lives on the stick (keys, children, counters). The hub keeps which network is its own, and never
// touches another one: a stick may be the one a home already runs on.
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#include "ezbee/af.h"
#include "ezbee/app_signals.h"
#include "ezbee/aps.h"
#include "ezbee/bdb.h"
#include "ezbee/core.h"
#include "ezbee/nwk.h"
#include "ezbee/secur.h"
#include "ezbee/zdo/zdo_bind_mgmt.h"
#include "ezbee/zdo/zdo_dev_srv_disc.h"
#include "ezbee/zdo/zdo_nwk_mgmt.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    struct {
        ezb_nwk_device_type_t device_type;
        bool install_code_policy;
        struct { uint8_t max_children; } zczr_config;
    } device_config;
    struct { const char *storage_partition_name; } platform_config;
} esp_zigbee_config_t;

// The stick on the port ZHAC_RADIO names. ESP_OK; ESP_FAIL: worth another try later; ESP_ERR_INVALID_STATE: a person
// has to decide (no stick set, or not this hub's network). esp_zigbee_stick_error() says which.
esp_err_t esp_zigbee_init(const esp_zigbee_config_t *config);
esp_err_t esp_zigbee_start(bool autostart);
esp_err_t esp_zigbee_launch_mainloop(void);
bool      esp_zigbee_lock_acquire(TickType_t block_ticks);
void      esp_zigbee_lock_release(void);
typedef void (*esp_zigbee_callback_t)(void *ctx);
esp_err_t esp_zigbee_task_queue_post(esp_zigbee_callback_t cb, void *ctx);

const char *esp_zigbee_stick_error(void);       // a word for /api/status radio_error
void        esp_zigbee_stick_may_erase(void);   // the owner asked for a new network: this start may erase the stick's

#ifdef __cplusplus
}
#endif
