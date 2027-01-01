# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
# Replaces IDF's kernel: its own headers and Kconfig, our functions (rtos_pthread.cpp).
idf_build_get_property(idf IDF_PATH)
set(k "${idf}/components/freertos")
idf_component_register(
    SRCS "rtos_pthread.cpp"
    INCLUDE_DIRS "${k}/config/include" "${k}/config/include/freertos" "${k}/config/linux/include"
                 "${k}/FreeRTOS-Kernel/include" "${k}/FreeRTOS-Kernel/portable/linux/include"
                 "${k}/FreeRTOS-Kernel/portable/linux/include/freertos" "${k}/esp_additions/include"
    KCONFIG "${k}/Kconfig")
target_compile_definitions(${COMPONENT_LIB} PUBLIC "projCOVERAGE_TEST=0")
target_link_libraries(${COMPONENT_LIB} PUBLIC pthread)
