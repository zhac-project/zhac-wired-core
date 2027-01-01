# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# The hub as a Linux program: the same app and shared components as the boards, on ESP-IDF's linux target.
# components/ here replaces the IDF parts that need a chip; shim/ holds headers of chip parts the app includes.
#   . ~/.espressif/v6.0/esp-idf/export.sh && idf.py --preview -B build build && build/zhacd <data dir>
cmake_minimum_required(VERSION 3.22)
set(IDF_TARGET linux)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../zhac-components/components")
if(NOT DEFINED ENV{EMBEDDED_ZHC_PATH})
    set(ENV{EMBEDDED_ZHC_PATH} "${CMAKE_CURRENT_LIST_DIR}/../../embedded-zhc")
endif()
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# IDF takes the BSD string and queue helpers from libbsd. They are a few macros: shim/bsd has them, on top of the
# system headers of the same name, whose folder depends on the compiler.
foreach(h cdefs queue)
    execute_process(COMMAND sh -c [[echo "#include <sys/$0.h>" | ${CC:-cc} -E - | grep -om1 "/[^\"]*/sys/$0\.h"]] ${h}
                    OUTPUT_VARIABLE path OUTPUT_STRIP_TRAILING_WHITESPACE)
    string(TOUPPER ${h} H)
    idf_build_set_property(COMPILE_OPTIONS "-DZHAC_SYS_${H}_H=\"${path}\"" APPEND)
endforeach()
idf_build_set_property(COMPILE_OPTIONS "-I${CMAKE_CURRENT_LIST_DIR}/shim" APPEND)
idf_build_set_property(COMPILE_OPTIONS "SHELL:-iquote ${CMAKE_CURRENT_LIST_DIR}/shim/first" APPEND)   # found before IDF's own
idf_build_set_property(COMPILE_OPTIONS "-Uunix" APPEND)   # GNU C++ predefines it; device definitions use it as a name

# A program runs only where glibc is as new as the newest function it uses, and the systems offered for boards are
# older than any build machine: shim/old_glibc.h and main/old_glibc.c keep to 2.35, and libstdc++ goes inside.
idf_build_set_property(COMPILE_OPTIONS "SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/shim/old_glibc.h" APPEND)
idf_build_set_property(LINK_OPTIONS "-static-libstdc++;-static-libgcc" APPEND)

# SANITIZE=address,undefined or thread: a program that says what it does wrong (README.md, Tests). The generated
# device definitions are left out: tables, thousands of files.
if(DEFINED ENV{SANITIZE})
    idf_build_set_property(COMPILE_OPTIONS "-fsanitize=$ENV{SANITIZE};-fno-omit-frame-pointer;-Wno-error" APPEND)   # gcc warns wrongly about checked code
    idf_build_set_property(LINK_OPTIONS "-fsanitize=$ENV{SANITIZE};-static-libasan;-static-libubsan;-static-libtsan" APPEND)
endif()

project(zhacd)

idf_component_get_property(lua georgik__lua COMPONENT_LIB)
target_compile_options(${lua} PUBLIC "SHELL:-include sdkconfig.h")   # luaconf.h uses CONFIG_LUA_MAXSTACK without including it
idf_component_get_property(mdns espressif__mdns COMPONENT_LIB)
get_target_property(libs ${mdns} LINK_LIBRARIES)
list(REMOVE_ITEM libs "-lbsd")   # shim/bsd
set_target_properties(${mdns} PROPERTIES LINK_LIBRARIES "${libs}")
get_target_property(libs ${mdns} INTERFACE_LINK_LIBRARIES)
list(REMOVE_ITEM libs "-lbsd" "$<LINK_ONLY:-lbsd>")
set_target_properties(${mdns} PROPERTIES INTERFACE_LINK_LIBRARIES "${libs}")
# IDF counts how often each line of NVS runs, for its own tests, and everything that uses NVS with it.
idf_component_get_property(nvs nvs_flash COMPONENT_LIB)
foreach(p COMPILE_OPTIONS INTERFACE_COMPILE_OPTIONS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
    get_target_property(options ${nvs} ${p})
    list(REMOVE_ITEM options --coverage "$<LINK_ONLY:--coverage>")
    set_target_properties(${nvs} PROPERTIES ${p} "${options}")
endforeach()
idf_component_get_property(ws espressif__esp_websocket_client COMPONENT_LIB)
target_compile_options(${ws} PRIVATE -Wno-overflow)   # keeps portMAX_DELAY in an int: -1, and back again unharmed
if(DEFINED ENV{SANITIZE})
    idf_component_get_property(adapter zhc_adapter COMPONENT_LIB)
    get_target_property(files ${adapter} SOURCES)
    list(FILTER files INCLUDE REGEX "/definitions/.*/generated/")
    set_source_files_properties(${files} TARGET_DIRECTORY ${adapter} PROPERTIES COMPILE_OPTIONS -fno-sanitize=all)
endif()
