// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stub: see ../run.sh.
#pragma once
// httpd_ws_send_data() alone uses them, and nothing here calls it.
#include "FreeRTOS.h"
typedef void* EventGroupHandle_t;
#define xEventGroupCreate() ((EventGroupHandle_t)0)
#define xEventGroupSetBits(g, b) ((void)(g), (void)(b))
#define xEventGroupWaitBits(g, b, c, a, t) ((void)(g), (EventBits_t)(b))
#define vEventGroupDelete(g) ((void)(g))
