# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
# The radio of the Linux hub, behind the boards' own headers.
idf_component_register(SRCS "no_radio.cpp"
                       INCLUDE_DIRS "../../../components/esp_zigbee_backend/include" "../../../components/esp_zigbee_backend"
                       REQUIRES zap_common zap_store zigbee_mgr device_backend zhc_adapter)
