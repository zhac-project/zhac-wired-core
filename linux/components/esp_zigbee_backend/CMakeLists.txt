# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
# The boards' own radio code (components/esp_zigbee_backend) on a USB stick (../espressif__esp-zigbee-lib).
set(board "${CMAKE_CURRENT_LIST_DIR}/../../../components/esp_zigbee_backend")
idf_component_register(
    SRCS "unsupported.cpp"
         "${board}/esp_zigbee_backend.cpp" "${board}/esp_zb_interview.cpp" "${board}/esp_zb_configure.cpp"
         "${board}/esp_zb_groups.cpp" "${board}/esp_zb_netmap.cpp" "${board}/esp_zb_netmap_walk.cpp"
         "${board}/esp_zb_netmap_json.cpp" "${board}/esp_zb_linkstat.cpp"
    INCLUDE_DIRS "${board}/include" "${board}"
    REQUIRES espressif__esp-zigbee-lib device_backend zhc_adapter zap_common zap_store zigbee_mgr event_bus device_shadow
             arduinojson nvs_flash esp_timer freertos)
