# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Host tests for esp_zigbee_backend's pure ZCL frame builders, LQI mapping, request matching, interview merge and network map walk.
#
# Deliberately depends on nothing but the header under test -- no ESP-IDF, no
# FreeRTOS, no radio. That is the point: the byte layouts can be verified on
# any machine, without the hardware that everything else in this backend is
# gated on.
#
#   cmake -B build -S . && cmake --build build && ctest --test-dir build
#
# NOTE: run with a clean PATH if ESP-IDF is active in the shell -- the
# ESP32-ULP toolchain's `as` shadows the host assembler and breaks g++:
#   export PATH=/usr/bin:$PATH
cmake_minimum_required(VERSION 3.16)
project(esp_zigbee_backend_host_tests CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Werror)

enable_testing()

add_executable(zcl_frame_tests test_zcl_frame.cpp)
add_test(NAME zcl_frame COMMAND zcl_frame_tests)

add_executable(send_retry_tests test_send_retry.cpp)
add_test(NAME send_retry COMMAND send_retry_tests)

add_executable(lqi_tests test_lqi.cpp)
add_test(NAME lqi COMMAND lqi_tests)

add_executable(req_gen_tests test_req_gen.cpp)
add_test(NAME req_gen COMMAND req_gen_tests)

add_executable(forget_log_tests test_forget_log.cpp)
add_test(NAME forget_log COMMAND forget_log_tests)

add_executable(admit_gate_tests test_admit_gate.cpp)
add_test(NAME admit_gate COMMAND admit_gate_tests)

add_executable(iv_requeue_tests test_iv_requeue.cpp)
add_test(NAME iv_requeue COMMAND iv_requeue_tests)

add_executable(boot_guard_tests test_boot_guard.cpp)
add_test(NAME boot_guard COMMAND boot_guard_tests)

add_executable(configure_kick_tests test_configure_kick.cpp)
add_test(NAME configure_kick COMMAND configure_kick_tests)

add_executable(tx_track_tests test_tx_track.cpp)
add_test(NAME tx_track COMMAND tx_track_tests)

add_executable(bcast_budget_tests test_bcast_budget.cpp)
add_test(NAME bcast_budget COMMAND bcast_budget_tests)

# R7: install codes -- the label's hex or a vendor's QR text, its CRC-16/X-25 checked before the stack sees it.
add_executable(install_code_tests test_install_code.cpp)
add_test(NAME install_code COMMAND install_code_tests)

# R8: the link statistics core -- 24 hourly buckets per device, the flag rules, the threshold limits, the bounded table.
add_executable(link_stats_tests test_link_stats.cpp)
add_test(NAME link_stats COMMAND link_stats_tests)

# R8: the glue reads the stack's tables and nothing else: no radio traffic of its own (Zigbee requests, an APS send, a
# concentrator). A failing grep is the pass.
add_test(NAME linkstat_no_radio_calls
         COMMAND sh -c "test -f ../../esp_zb_linkstat.cpp && ! grep -E 'ezb_zdo_|ezb_apsde_data_request|concentrator' ../../esp_zb_linkstat.cpp"
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# A new network key or channel for the running network: the order of the steps, frames lost, the power cut at each step.
add_executable(net_change_tests test_net_change.cpp)
add_test(NAME net_change COMMAND net_change_tests)

add_executable(nvs_raw_tests test_nvs_raw.cpp)
target_compile_definitions(nvs_raw_tests PRIVATE NVS_PIN_BIN="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/nvs_pin.bin")
add_test(NAME nvs_raw COMMAND nvs_raw_tests)

# zap_common and ArduinoJson come from the sibling zhac-components checkout.
set(ZHAC_COMPONENTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../zhac-components"
    CACHE PATH "zhac-components checkout")

add_executable(interview_merge_tests test_interview_merge.cpp)
target_include_directories(interview_merge_tests PRIVATE
    ${ZHAC_COMPONENTS}/components/zap_common/include)
add_test(NAME interview_merge COMMAND interview_merge_tests)

# C11: IAS zone enrolment at interview, as zigbee-herdsman's (esp_zb_ias_enroll.h).
add_executable(ias_enroll_tests test_ias_enroll.cpp)
target_include_directories(ias_enroll_tests PRIVATE
    ${ZHAC_COMPONENTS}/components/zap_common/include)
add_test(NAME ias_enroll COMMAND ias_enroll_tests)

add_executable(netmap_tests test_netmap.cpp ../../esp_zb_netmap_walk.cpp ../../esp_zb_netmap_json.cpp)
target_include_directories(netmap_tests PRIVATE
    ${ZHAC_COMPONENTS}/components/arduinojson/src)
add_test(NAME netmap COMMAND netmap_tests)

# The delivery path (research 2026-11-18 B1), cut out of esp_zigbee_backend.cpp between "tx-delivery begin" and
# "tx-delivery end" and run against stubs of the stack, the pool and the adapter.
set(BACKEND_CPP ${CMAKE_CURRENT_SOURCE_DIR}/../../esp_zigbee_backend.cpp)
set(DELIVERY_SLICE ${CMAKE_CURRENT_BINARY_DIR}/tx_delivery.inc)
add_custom_command(
    OUTPUT ${DELIVERY_SLICE}
    COMMAND sh -c "sed -n '/tx-delivery begin/,/tx-delivery end/p' \"$0\" > \"$1\"" ${BACKEND_CPP} ${DELIVERY_SLICE}
    DEPENDS ${BACKEND_CPP}
    VERBATIM)
add_executable(tx_delivery_tests test_tx_delivery.cpp ${DELIVERY_SLICE})
target_include_directories(tx_delivery_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_options(tx_delivery_tests PRIVATE -Wno-unused-function)
add_test(NAME tx_delivery COMMAND tx_delivery_tests)

# The coordinator's endpoint registration (W6-H4: endpoints 1 + 11, F1 2026-12-15: + 110), cut out of the same file between
# "coord-endpoints begin" and "coord-endpoints end" and run against a stub of esp-zigbee-lib's AF.
set(COORD_SLICE ${CMAKE_CURRENT_BINARY_DIR}/coord_endpoints.inc)
add_custom_command(
    OUTPUT ${COORD_SLICE}
    COMMAND sh -c "sed -n '/coord-endpoints begin/,/coord-endpoints end/p' \"$0\" > \"$1\"" ${BACKEND_CPP} ${COORD_SLICE}
    DEPENDS ${BACKEND_CPP}
    VERBATIM)
add_executable(coord_endpoints_tests test_coord_endpoints.cpp ${COORD_SLICE})
target_include_directories(coord_endpoints_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
add_test(NAME coord_endpoints COMMAND coord_endpoints_tests)

# The group membership query, cut out of esp_zb_groups.cpp and run against stubs of the stack's lock and send.
set(GROUPS_CPP ${CMAKE_CURRENT_SOURCE_DIR}/../../esp_zb_groups.cpp)
set(GROUP_SLICE ${CMAKE_CURRENT_BINARY_DIR}/group_query.inc)
add_custom_command(
    OUTPUT ${GROUP_SLICE}
    COMMAND sh -c "sed -n -e '/^namespace {/,/^}  \\/\\/ namespace/p' -e '/^bool zigbee_zcl_get_group_membership(/,/^}/p' -e '/^bool zb_groups_feed_zcl(/,/^}/p' \"$0\" > \"$1\"" ${GROUPS_CPP} ${GROUP_SLICE}
    DEPENDS ${GROUPS_CPP}
    VERBATIM)
add_executable(group_query_tests test_group_query.cpp ${GROUP_SLICE})
target_include_directories(group_query_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_options(group_query_tests PRIVATE -Wno-unused-const-variable)
add_test(NAME group_query COMMAND group_query_tests)

# powerSource out of a Basic read, cut out of esp_zb_interview.cpp.
set(INTERVIEW_CPP ${CMAKE_CURRENT_SOURCE_DIR}/../../esp_zb_interview.cpp)
set(POWER_SLICE ${CMAKE_CURRENT_BINARY_DIR}/power_source.inc)
add_custom_command(
    OUTPUT ${POWER_SLICE}
    COMMAND sh -c "sed -n '/^uint8_t parse_power_source(/,/^}/p' \"$0\" > \"$1\"" ${INTERVIEW_CPP} ${POWER_SLICE}
    DEPENDS ${INTERVIEW_CPP}
    VERBATIM)
add_executable(power_source_tests test_power_source.cpp ${POWER_SLICE})
target_include_directories(power_source_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
add_test(NAME power_source COMMAND power_source_tests)

# The interview task, the announce and frame paths that fill its queue, cut out of the same file.
set(IV_TYPES ${CMAKE_CURRENT_BINARY_DIR}/interview_types.inc)
set(IV_TASK ${CMAKE_CURRENT_BINARY_DIR}/interview_task.inc)
add_custom_command(
    OUTPUT ${IV_TYPES} ${IV_TASK}
    COMMAND sh -c "sed -n -e '/^struct JoinReq {/,/^};/p' -e '/^struct IvSeen {/p' -e '/^std::atomic<bool> s_last_attempt/p' \"$0\" > \"$1\"" ${INTERVIEW_CPP} ${IV_TYPES}
    COMMAND sh -c "sed -n -e '/^bool wake_if_active(/,/^}/p' -e '/^IvSeen iv_seen(/,/^}/p' -e '/^void task_interview(/,/^}/p' -e '/^void zb_interview_enqueue(/,/^}/p' -e '/^void zb_interview_note_traffic(/,/^}/p' \"$0\" > \"$1\"" ${INTERVIEW_CPP} ${IV_TASK}
    DEPENDS ${INTERVIEW_CPP}
    VERBATIM)
add_executable(interview_task_tests test_interview_task.cpp ${IV_TYPES} ${IV_TASK})
target_include_directories(interview_task_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR}
    ${ZHAC_COMPONENTS}/components/zap_common/include)
add_test(NAME interview_task COMMAND interview_task_tests)

# One interview (do_interview), cut out of esp_zb_interview.cpp the same way: identity first, then the alarm zones.
set(DO_IV ${CMAKE_CURRENT_BINARY_DIR}/do_interview.inc)
add_custom_command(
    OUTPUT ${DO_IV}
    COMMAND sh -c "sed -n -e '/^struct CommitCtx {/,/^};/p' -e '/^void commit_fn(/,/^}/p' -e '/^bool do_interview(/,/^}/p' \"$0\" > \"$1\"" ${INTERVIEW_CPP} ${DO_IV}
    DEPENDS ${INTERVIEW_CPP}
    VERBATIM)
add_executable(do_interview_tests test_do_interview.cpp ${DO_IV})
target_include_directories(do_interview_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR}
    ${ZHAC_COMPONENTS}/components/zap_common/include)
add_test(NAME do_interview COMMAND do_interview_tests)
