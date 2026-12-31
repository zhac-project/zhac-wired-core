# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
idf_build_get_property(idf IDF_PATH)
idf_component_register(SRCS "esp_timer.cpp" INCLUDE_DIRS "${idf}/components/esp_timer/include" PRIV_REQUIRES freertos)
