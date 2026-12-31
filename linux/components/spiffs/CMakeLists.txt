# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
# The scripts live in an ordinary folder of the data directory.
idf_build_get_property(idf IDF_PATH)
idf_component_register(SRCS "folder.c" INCLUDE_DIRS "${idf}/components/spiffs/include" REQUIRES esp_common)
