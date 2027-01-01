# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
# No image slots: the system (package, container, zhac-os) updates the program. The running "image" is always settled.
idf_component_register(SRCS "ota.c" INCLUDE_DIRS "include" REQUIRES esp_partition)
