# SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
# SPDX-License-Identifier: AGPL-3.0-or-later
# Replaces zhac-components' ntp_cfg: the system keeps the clock (systemd-timesyncd, chrony). Same header.
idf_component_register(SRCS "ntp_cfg.cpp" INCLUDE_DIRS "../../../../zhac-components/components/ntp_cfg/include")
