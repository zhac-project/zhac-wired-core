// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include ZHAC_SYS_QUEUE_H
#define SLIST_FOREACH_SAFE(v, h, f, t) for ((v) = SLIST_FIRST(h); (v) && ((t) = SLIST_NEXT(v, f), 1); (v) = (t))
#define LIST_FOREACH_SAFE(v, h, f, t) for ((v) = LIST_FIRST(h); (v) && ((t) = LIST_NEXT(v, f), 1); (v) = (t))
#define STAILQ_FOREACH_SAFE(v, h, f, t) for ((v) = STAILQ_FIRST(h); (v) && ((t) = STAILQ_NEXT(v, f), 1); (v) = (t))
#define TAILQ_FOREACH_SAFE(v, h, f, t) for ((v) = TAILQ_FIRST(h); (v) && ((t) = TAILQ_NEXT(v, f), 1); (v) = (t))
