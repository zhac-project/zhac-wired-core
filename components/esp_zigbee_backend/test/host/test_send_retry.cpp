// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// af_send's request loop (esp_zb_send_retry.h): a definition's reply leaves from the decode, on the stack task, and
// must never wait there (C9 review M6) — the stack's buffer pool drains only while the stack task runs. From any
// other task an exhausted pool is waited out, as before.
#include <cstdio>

#include "../../esp_zb_send_retry.h"

static int g_fail = 0;
static void expect(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_fail++;
}

int main() {
    constexpr int kNoMem = 1;
    int requests = 0, sleeps = 0;
    auto no_mem = [&] { ++requests; return kNoMem; };
    auto sleep = [&](unsigned) { ++sleeps; };

    int err = zb_send::request_with_retry(/*on_stack_task=*/true, no_mem, sleep, kNoMem);
    expect("stack task (a decoder's reply): one request, no wait, the NO_MEM error back",
           err == kNoMem && requests == 1 && sleeps == 0);

    requests = sleeps = 0;
    err = zb_send::request_with_retry(false, no_mem, sleep, kNoMem);
    expect("another task: waits for buffers between up to 8 requests", err == kNoMem && requests == 8 && sleeps == 8);

    requests = sleeps = 0;
    auto ok_second = [&] { return ++requests == 2 ? 0 : kNoMem; };
    err = zb_send::request_with_retry(false, ok_second, sleep, kNoMem);
    expect("another task: sent once buffers free up", err == 0 && requests == 2 && sleeps == 1);

    requests = sleeps = 0;
    auto other_error = [&] { ++requests; return 7; };
    err = zb_send::request_with_retry(false, other_error, sleep, kNoMem);
    expect("any other error is not retried", err == 7 && requests == 1 && sleeps == 0);

    std::printf("%s\n", g_fail ? "FAILED" : "passed");
    return g_fail ? 1 : 0;
}
