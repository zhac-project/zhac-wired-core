# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host tests for pure helpers in main/ (no ESP-IDF, no FreeRTOS).
#
#   cmake -B build -S . && cmake --build build && ctest --test-dir build
#
# NOTE: run with a clean PATH if ESP-IDF is active in the shell -- the
# ESP32-ULP toolchain's `as` shadows the host assembler and breaks g++:
#   export PATH=/usr/bin:$PATH
cmake_minimum_required(VERSION 3.16)
project(wired_main_host_tests CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Werror)

enable_testing()

# The ArduinoJson the firmware vendors (header-only), from the sibling zhac-components checkout.
set(ZHAC_COMPONENTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../../zhac-components"
    CACHE PATH "zhac-components checkout")
if(NOT EXISTS "${ZHAC_COMPONENTS}/components/arduinojson/src/ArduinoJson.h")
    message(FATAL_ERROR "ArduinoJson not found; pass -DZHAC_COMPONENTS=<zhac-components checkout>")
endif()

add_executable(devlist_page_tests test_devlist_page.cpp)
add_test(NAME devlist_page COMMAND devlist_page_tests)

# json_buf.h (Task 3) includes utf8_seq.h from zhac-components' ws_server (ZHAC_COMPONENTS above).

add_executable(log_cloud_core_tests
    test_log_cloud_core.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../log_cloud_core.cpp)
target_include_directories(log_cloud_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    ${ZHAC_COMPONENTS}/components/ws_server/include)
add_test(NAME log_cloud_core COMMAND log_cloud_core_tests)

add_executable(req_filter_tests test_req_filter.cpp)
target_include_directories(req_filter_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
add_test(NAME req_filter COMMAND req_filter_tests)

# Hub pin configuration: PUT /api/io validation, defaults, lookups (spec 2026-11-15 GPIO control).
add_executable(user_io_config_tests test_user_io_config.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../user_io_config.cpp)
target_include_directories(user_io_config_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/arduinojson/src")
add_test(NAME user_io_config COMMAND user_io_config_tests)

# The last 24 hours of the devices' numbers: the ring of ten-minute points and the table of values.
add_executable(history_core_tests test_history_core.cpp)
target_include_directories(history_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/zap_common/include")
add_test(NAME history_core COMMAND history_core_tests)

# The hub's own address: PUT /api/net/address validation, the trial of a new one, a network that changed.
add_executable(net_addr_core_tests test_net_addr_core.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../net_addr_core.cpp)
target_include_directories(net_addr_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/arduinojson/src")
add_test(NAME net_addr_core COMMAND net_addr_core_tests)

# Home modes: PUT /api/modes validation and which values an entry takes.
add_executable(home_modes_config_tests test_home_modes_config.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../home_modes_config.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../user_io_config.cpp)
target_include_directories(home_modes_config_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/arduinojson/src"
    "${ZHAC_COMPONENTS}/components/zap_common/include")
add_test(NAME home_modes_config COMMAND home_modes_config_tests)

# Alarm panel: the state machine, the keypad code policy and the config JSON
# (spec 2026-11-24 security mode).
add_executable(alarm_core_tests test_alarm_core.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../alarm_core.cpp)
target_include_directories(alarm_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/arduinojson/src"
    "${ZHAC_COMPONENTS}/components/ws_server/include"
    "${ZHAC_COMPONENTS}/components/zap_common/include")   # zcl_attr_key_channel
add_test(NAME alarm_core COMMAND alarm_core_tests)

# Device timers: the slot table, the cancel rules, confirming and the boot table
# (spec 2026-12-03 device timers).
add_executable(device_timer_core_tests test_device_timer_core.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../device_timer_core.cpp)
target_include_directories(device_timer_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/device_cmd/include"
    "${ZHAC_COMPONENTS}/components/zap_common/include")
add_test(NAME device_timer_core COMMAND device_timer_core_tests)

# Wall panels: the frames, the list of entities, their states, a panel's commands and its charts, on what the hub's own
# discovery makes of a device.
add_executable(panel_core_tests test_panel_core.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../panel_core.cpp
    "${ZHAC_COMPONENTS}/components/ha_bridge/ha_discovery.cpp")
target_include_directories(panel_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/arduinojson/src"
    "${ZHAC_COMPONENTS}/components/ha_bridge/include"
    "${ZHAC_COMPONENTS}/components/zap_common/include")
add_test(NAME panel_core COMMAND panel_core_tests)

# Hub sounds: the built-in sound table and the synthesizer (spec 2026-11-25 hub sounds).
add_executable(sound_synth_tests test_sound_synth.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../sound_synth.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../alarm_core.cpp)   # alarm_output_misfit: the Hub Sound must fit a warning output
target_include_directories(sound_synth_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/arduinojson/src"
    "${ZHAC_COMPONENTS}/components/ws_server/include"
    "${ZHAC_COMPONENTS}/components/zap_common/include")
add_test(NAME sound_synth COMMAND sound_synth_tests)

# /api/sound's request-body checks and GET body (spec 2026-11-25 hub sounds).
add_executable(api_sound_json_tests test_api_sound_json.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../sound_synth.cpp)
target_include_directories(api_sound_json_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/arduinojson/src")
add_test(NAME api_sound_json COMMAND api_sound_json_tests)

# zhac.sound_* (lua_io.cpp) under the vendored Lua 5.5, the player behind fake sound.h calls (hub-sounds
# review M4, L195). Lua is managed_components/georgik__lua, there after an IDF configure of this repo.
set(LUA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../managed_components/georgik__lua" CACHE PATH "georgik__lua")
if(EXISTS "${LUA_DIR}/lua/lapi.c")
    enable_language(C)
    file(GLOB LUA_SRCS "${LUA_DIR}/lua/*.c")
    list(FILTER LUA_SRCS EXCLUDE REGEX "/(lua|luac|onelua|ltests)\\.c$")
    add_library(host_lua STATIC ${LUA_SRCS})
    target_include_directories(host_lua PUBLIC "${LUA_DIR}/include" "${LUA_DIR}/lua")
    # CONFIG_LUA_MAXSTACK: luaconf.h reads it (the firmware's Kconfig default).
    target_compile_definitions(host_lua PUBLIC CONFIG_LUA_MAXSTACK=1000000 PRIVATE LUA_USE_POSIX)
    target_compile_options(host_lua PRIVATE -w)   # vendored code, as upstream ships it
    add_executable(lua_io_tests test_lua_io.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../lua_io.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../sound_synth.cpp)
    target_include_directories(lua_io_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/lua_io_stubs   # sdkconfig.h
        ${CMAKE_CURRENT_SOURCE_DIR}/../..
        "${ZHAC_COMPONENTS}/components/lua_engine/include")
    target_link_libraries(lua_io_tests PRIVATE host_lua m)
    add_test(NAME lua_io COMMAND lua_io_tests)
else()
    message(WARNING "Lua 5.5 not found at ${LUA_DIR}: lua_io_tests not built "
                    "(configure the firmware with IDF once, or pass -DLUA_DIR=<georgik__lua>)")
endif()

# Link-button pairing: the request window, the button hold and the one-time pickup (R7).
add_executable(pair_core_tests test_pair_core.cpp)
target_include_directories(pair_core_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
add_test(NAME pair_core COMMAND pair_core_tests)

# Find my hub: when hub.identify answers ok and when it gives a reason (R7).
add_executable(hub_identify_core_tests test_hub_identify_core.cpp)
target_include_directories(hub_identify_core_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
add_test(NAME hub_identify_core COMMAND hub_identify_core_tests)

# The LED's millisecond deadlines: two askers for the white blink, clear on expiry past the 24.8 day wrap (R7).
add_executable(status_led_core_tests test_status_led_core.cpp)
target_include_directories(status_led_core_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
add_test(NAME status_led_core COMMAND status_led_core_tests)

# Weak-link settings: `link_thresholds` merged all-or-nothing, and the JSON they and the flags are reported in (R8).
add_executable(link_settings_tests test_link_settings.cpp)
target_include_directories(link_settings_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../components/esp_zigbee_backend/include
    "${ZHAC_COMPONENTS}/components/arduinojson/src")
add_test(NAME link_settings COMMAND link_settings_tests)

# The last-crash download: the chunk loop over the stored core dump, with an injected reader and writer (R9).
add_executable(coredump_stream_tests test_coredump_stream.cpp)
target_include_directories(coredump_stream_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
add_test(NAME coredump_stream COMMAND coredump_stream_tests)

# Vendor update feeds: the per-format parsers over hand-written fixtures, the match rules, the image check, the
# LEDVANCE URLs and the identity table (R10).
add_executable(ota_feed_core_tests test_ota_feed_core.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../ota_feed_core.cpp)
target_include_directories(ota_feed_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/arduinojson/src")
target_compile_definitions(ota_feed_core_tests PRIVATE OTA_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/ota_feed")
add_test(NAME ota_feed_core COMMAND ota_feed_core_tests)

# Per-device OTA policy: the window, the option keys, when an automatic start is due, the retry rules, when a waiting
# transfer ends, and the table entry that holds a policy (R10).
add_executable(ota_policy_core_tests test_ota_policy_core.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../ota_feed_core.cpp)
target_include_directories(ota_policy_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/arduinojson/src")
add_test(NAME ota_policy_core COMMAND ota_policy_core_tests)

# The `ota` object of device.get and the answer of device.ota.get: what the hub knows of a device's firmware, the
# update a list offered, the last check, the policy and the engine's session (R10).
add_executable(ota_json_tests test_ota_json.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../../ota_feed_core.cpp)
target_include_directories(ota_json_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    "${ZHAC_COMPONENTS}/components/arduinojson/src")
add_test(NAME ota_json COMMAND ota_json_tests)
