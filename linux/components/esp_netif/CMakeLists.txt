# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
# The system owns the network; the hub only asks for its address (IDF's headers, our few functions).
idf_build_get_property(idf IDF_PATH)
idf_component_register(SRCS "netif.cpp" INCLUDE_DIRS "${idf}/components/esp_netif/include" REQUIRES esp_event)
