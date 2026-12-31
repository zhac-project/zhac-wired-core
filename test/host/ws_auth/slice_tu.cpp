// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The REAL auth handling and the replies it uses, cut out of main/ws_bridge.cpp by run.sh (ws_slice.inc): send_err,
// reply_ok_or_err, reply_auth_ok, parse_ieee and dispatch_envelope, with the command functions replaced by counting
// stubs (cmd_stubs.inc). The harness calls dispatch_envelope through the h_* wrappers below, because the originals
// are static.
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ArduinoJson.h>
#include "json_buf.h"      // the real JsonWriter (main/)
#include "api_version.h"   // the real version macros (main/): reply_auth_ok uses ZHAC_API_VERSION

void ws_server_reply(int fd, const char* buf, size_t len);   // harness.cpp: every frame sent
bool ws_server_fd_is_authed(int fd);                         // harness.cpp: the signed-in sockets
void ws_server_fd_set_authed(int fd);
bool auth_check_token(const char* token, int fd);            // harness.cpp: only "good" signs in
void net_addr_signed_in(int fd);                             // harness.cpp: the sockets it was called for
bool local_dev_is(uint64_t ieee);                            // harness.cpp: never

static int g_cmds;   // the commands dispatched past the auth gate

#include "cmd_stubs.inc"
#include "ws_slice.inc"

void h_dispatch(int fd, const char* json) {
    JsonDocument doc;
    if (deserializeJson(doc, json)) std::abort();   // a test line that is not JSON
    dispatch_envelope(fd, doc);
}
int h_cmds() { return g_cmds; }
