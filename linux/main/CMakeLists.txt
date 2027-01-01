# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
set(app "${CMAKE_CURRENT_LIST_DIR}/../../main")
include("${app}/sources.cmake")
list(TRANSFORM ZHAC_APP_SRCS PREPEND "${app}/")
idf_component_register(
    SRCS ${ZHAC_APP_SRCS} "zhacd.cpp" "storage.cpp" "board_linux.cpp" "net_linux.cpp" "wifi_linux.cpp" "backup_linux.cpp"
         "clock_linux.cpp" "kept_linux.cpp" "old_glibc.c"
    INCLUDE_DIRS "." "${app}" "${app}/../components/wifi_hosted/include"
    KCONFIG_PROJBUILD "${app}/Kconfig.projbuild"
    WHOLE_ARCHIVE
    REQUIRES
        esp_system esp_timer esp_app_format nvs_flash esp_partition spiffs esp_event esp_netif esp_http_server
        esp_http_client app_update zap_tls mbedtls lwip esp_zigbee_backend esp_hw_support
        zap_common zigbee_mgr event_bus metrics zap_store device_shadow device_backend zhc_adapter device_cmd
        simple_rules rule_store cron_parser mqtt_gw ntp_cfg ha_bridge mqtt arduinojson tg_gw http_out lua_engine
        lua_cjson lua ws_server remote_client mdns)

# The web page and the partition table, both inside the program (see main/CMakeLists.txt for the pack).
set(dist "${app}/../../www-spa/dist")
set(pack "${CMAKE_BINARY_DIR}/spa.pack")
idf_build_get_property(python PYTHON)
add_custom_command(OUTPUT "${pack}" COMMAND "${python}" "${app}/../tools/pack_spa.py" "${dist}" "${pack}"
                   DEPENDS "${app}/../tools/pack_spa.py" "${dist}/index.html" VERBATIM)
add_custom_target(zhac_spa_pack DEPENDS "${pack}")
add_dependencies(${COMPONENT_LIB} zhac_spa_pack)
target_add_binary_data(${COMPONENT_LIB} "${pack}" BINARY)
target_add_binary_data(${COMPONENT_LIB} "${CMAKE_BINARY_DIR}/partition_table/partition-table.bin" BINARY)
target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_ZHAC_WIFI_HOSTED=1)   # always in; ZHAC_WIFI turns it on (wifi_linux.cpp)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-security)   # api_io.cpp's writer passes its literal formats on
foreach(f nvs_commit _ZN3nvs4LockC1Ev _ZN3nvs4LockD1Ev esp_partition_file_mmap esp_partition_write esp_partition_write_raw
          esp_partition_erase_range _Z23device_shadow_flush_nowv   # storage.cpp
          cs_create_ctrl_sock cs_free_ctrl_sock cs_send_to_ctrl_sock    # zhacd.cpp
          time gettimeofday settimeofday    # clock_linux.cpp
          esp_reset_reason    # kept_linux.cpp
          esp_log_timestamp heap_caps_get_free_size heap_caps_get_minimum_free_size heap_caps_get_largest_free_block)   # board_linux.cpp
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
endforeach()
if("$ENV{SANITIZE}" STREQUAL "thread")
    target_sources(${COMPONENT_LIB} PRIVATE "tsan.c")
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=pthread_mutex_clocklock")
endif()
