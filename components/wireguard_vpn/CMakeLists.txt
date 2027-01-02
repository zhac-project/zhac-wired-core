# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# WireGuard client (ZHAC_WIREGUARD, off by default). In a build only through the gated rule in main/idf_component.yml;
# tools/check_sku_invariants.sh asserts it is absent from the default build graph.
idf_component_register(SRCS "wireguard_vpn.cpp" "wg_conf.cpp"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_netif esp_timer lwip mbedtls nvs_flash zap_common)

# lwIP asks zhac_wg_route() for a route, so what belongs in the tunnel never leaves in clear text while it is down.
idf_component_get_property(lwip_lib lwip COMPONENT_LIB)
target_include_directories(${lwip_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/lwip_hooks")
target_compile_definitions(${lwip_lib} PRIVATE "ESP_IDF_LWIP_HOOK_FILENAME=\"zhac_lwip_hooks.h\"")
target_link_libraries(${lwip_lib} INTERFACE ${COMPONENT_LIB})
