// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// cmd_status() cut out of ws_bridge.cpp, for a page of the hub and for the cloud link.
#include <cstdint>
#include <cstdio>

#include "ArduinoJson.h"

constexpr int REMOTE_VIRTUAL_FD = -100;
static const char* const kHomeOnly[] = {"location", "sunrise", "sunset", "http_allow"};
static JsonDocument g_reply;

static ArduinoJson::Allocator* psram_json() { return ArduinoJson::detail::DefaultAllocator::instance(); }
static void api_status_fill(JsonObject d) {
    d["fw"] = "v1";
    for (const char* k : kHomeOnly) d[k] = "secret";
}
static void reply_data(int, uint32_t, JsonDocument& d) { g_reply = d; }

#include "slice.inc"

int main() {
    int fails = 0;
    for (int fd : {5, REMOTE_VIRTUAL_FD}) {
        const bool page = fd == 5;
        cmd_status(fd, 1);
        for (const char* k : kHomeOnly) {
            const bool ok = g_reply[k].isNull() != page && g_reply["fw"] == "v1";
            std::printf("%s %s: %s\n", ok ? "ok  " : "FAIL", page ? "the hub's page has" : "the cloud link does not get", k);
            fails += !ok;
        }
    }
    return fails;
}
