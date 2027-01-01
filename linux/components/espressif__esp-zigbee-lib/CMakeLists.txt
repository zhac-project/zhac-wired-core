# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
# Stands in for the managed component of the same name, which has no Linux library.
idf_component_register(SRCS "stick.cpp" "znp_port.cpp" INCLUDE_DIRS "include" REQUIRES freertos nvs_flash esp_timer)
