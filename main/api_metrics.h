// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "esp_http_server.h"
// GET /metrics, the hub's internal counters as Prometheus text. Only in a build with CONFIG_METRICS_ENABLED
// (zhac-components, metrics); returns false and registers nothing in the others.
bool api_metrics_register(httpd_handle_t hd);
