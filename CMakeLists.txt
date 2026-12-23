# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# zhac-wired-core — the ZHAC hub firmware (ESP32-S31, or ESP32-P4 with an
# ESP32-C6 radio; wired Ethernet). Sibling repos are read-only inputs.
cmake_minimum_required(VERSION 3.22)

# Shared components: ONLY zhac-components, with a three-way fallback.
#
# The scope is deliberate. ESP-IDF *builds* only what is reachable from main's
# REQUIRES, but it *resolves requirements* for everything it discovers, so a
# wider search path drags in dependencies this firmware does not have. Adding
# the archived zhac-main-core's components failed configure outright:
#
#   Failed to resolve component 'lua' required by component 'lua_cjson'
#
# zhac-components is safe to scan: everything there resolves in this build,
# and its components with registry dependencies declare them in their own
# idf_component.yml (see main/idf_component.yml, and its arduinojson trap).
if(DEFINED ENV{IDF_COMPONENT_OVERRIDE_PATH})
    set(EXTRA_COMPONENT_DIRS "$ENV{IDF_COMPONENT_OVERRIDE_PATH}")
elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../zhac-components/components")
    set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../zhac-components/components")
elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../components")
    set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")
else()
    message(FATAL_ERROR
        "shared components dir not found — set IDF_COMPONENT_OVERRIDE_PATH or "
        "clone zhac-components as a sibling")
endif()

# embedded-zhc is the host-testable C++20 device library; firmwares resolve it
# via EMBEDDED_ZHC_PATH (zhc_adapter's CMakeLists checks this var). Default to
# the sibling repo so a manual `idf.py build` from this dir works.
if(NOT DEFINED ENV{EMBEDDED_ZHC_PATH})
    set(ENV{EMBEDDED_ZHC_PATH} "${CMAKE_CURRENT_LIST_DIR}/../embedded-zhc")
endif()

# Build ONLY what main actually requires, transitively.
#
# Without this, ESP-IDF compiles every component it discovers on
# EXTRA_COMPONENT_DIRS. A component that is never compiled cannot be linked in
# by accident; tools/check_sku_invariants.sh asserts the resulting graph.
set(COMPONENTS main)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(zhac-wired-core)

# The web UI (www-spa dist/) is packed into the app image by main/CMakeLists.txt
# (tools/pack_spa.py), not into a SPIFFS partition: an OTA update then carries
# firmware and UI together. Run `npm run build` in ../www-spa first; without
# dist/ the firmware still builds and serves a "web UI not built" note.
