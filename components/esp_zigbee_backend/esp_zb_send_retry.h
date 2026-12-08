// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// esp_zb_send_retry -- af_send's APSDE request loop, ESP-free so the host test pins it.
//
// EZB_ERR_NO_MEM means the stack's buffer pool is spent (frames queued for sleeping children hold a buffer each
// until delivered or expired, ~8 s). From a task the loop waits for the pool to drain and asks again, up to 8 times.
// On the stack task -- a stack callback, and every reply a definition sends from the decode (C9) -- it never waits:
// the pool only drains while that task runs, so it fails at once and returns the error.
#pragma once

namespace zb_send {

// `request()` makes one APSDE-DATA.request and returns its error (0 = taken); `sleep(ms)` waits.
template <class Request, class Sleep>
int request_with_retry(bool on_stack_task, Request request, Sleep sleep, int no_mem) {
    int err = 0;
    for (int attempt = 0; attempt < 8; attempt++) {
        err = request();
        if (err != no_mem || on_stack_task) break;
        sleep(500);
    }
    return err;
}

}  // namespace zb_send
