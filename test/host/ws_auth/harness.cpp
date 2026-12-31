// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host check of the WS `auth` reply (main/ws_bridge.cpp, R5): both auth sites name the API version, a wrong token and
// a command before sign-in are refused as before. The real code is in slice_tu.cpp; here are its neighbours: the
// reply sink, the signed-in sockets and the token, faked.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include "api_version.h"

void h_dispatch(int fd, const char* json);
int h_cmds();

static int g_fail = 0, g_checks = 0;
#define CHECK(c, m) do { g_checks++; if (!(c)) { std::printf("FAIL: %s (line %d)\n", (m), __LINE__); g_fail++; } } while (0)
#define CHECK_EQ(got, want, m) do { const std::string g_ = (got), w_ = (want); g_checks++; if (g_ != w_) { \
    std::printf("FAIL: %s (line %d)\n  got:  %s\n  want: %s\n", (m), __LINE__, g_.c_str(), w_.c_str()); g_fail++; } } while (0)

static std::vector<std::string> g_replies;
static std::set<int> g_authed, g_opened;
void net_addr_signed_in(int fd) { if (fd >= 0) g_opened.insert(fd); }
void ws_server_reply(int, const char* buf, size_t len) { g_replies.emplace_back(buf, len); }
bool ws_server_fd_is_authed(int fd) { return g_authed.count(fd) != 0; }
void ws_server_fd_set_authed(int fd) { g_authed.insert(fd); }
bool auth_check_token(const char* token, int) { return std::strcmp(token, "good") == 0; }
bool local_dev_is(uint64_t) { return false; }

// What socket `fd` gets for one frame: the reply, or how many replies there were when there is not exactly one
static std::string send(int fd, const char* json) {
    g_replies.clear();
    h_dispatch(fd, json);
    return g_replies.size() == 1 ? g_replies[0] : "<" + std::to_string(g_replies.size()) + " replies>";
}

int main() {
    const std::string V = ZHAC_API_VERSION;
    const auto OK = [&](int id) { return R"({"id":)" + std::to_string(id) + R"(,"ok":true,"data":{"api_version":")" + V + R"("}})"; };

    CHECK_EQ(std::to_string(ZHAC_API_VERSION_MAJOR) + "." + std::to_string(ZHAC_API_VERSION_MINOR), V,
             "version_is_major_dot_minor");

    // fd 5 is not signed in: its first auth frame signs it in and names the version
    CHECK(!g_authed.count(5), "fd 5 starts not signed in");
    CHECK_EQ(send(5, R"({"id":7,"cmd":"auth","args":{"token":"good"}})"), OK(7), "first_sign_in_names_the_version: reply");
    CHECK(g_authed.count(5) == 1, "first_sign_in_names_the_version: fd 5 is signed in");

    // signed in already (or let in while sign-in is off): any token, the same reply
    CHECK_EQ(send(5, R"({"id":8,"cmd":"auth","args":{"token":"x"}})"), OK(8), "signed_in_auth_names_the_version");

    // the remote relay (fd < 0) has its own authentication; its auth frame is the same reply
    CHECK_EQ(send(-1, R"({"id":9,"cmd":"auth"})"), OK(9), "relay_auth_names_the_version");

    // a wrong token: refused, no version, still not signed in
    CHECK_EQ(send(6, R"({"id":10,"cmd":"auth","args":{"token":"bad"}})"), R"({"id":10,"ok":false,"err":"auth failed"})",
             "wrong_token_has_no_version: reply");
    CHECK(g_authed.count(6) == 0, "wrong_token_has_no_version: fd 6 is still not signed in");

    // a command before sign-in: refused, and never reaches a handler
    CHECK_EQ(send(6, R"({"id":11,"cmd":"ping"})"), R"({"id":11,"ok":false,"err":"auth required"})",
             "command_before_auth_refused: reply");
    CHECK(h_cmds() == 0, "command_before_auth_refused: no handler ran");

    // a signed-in socket's command goes to its handler (the stub counts it and sends nothing)
    CHECK_EQ(send(5, R"({"id":12,"cmd":"ping"})"), "<0 replies>", "signed_in_command_dispatched: no reply from the slice");
    CHECK(h_cmds() == 1, "signed_in_command_dispatched: the handler ran once");
    CHECK(g_opened == std::set<int>{5}, "a command of a signed-in browser counts as the hub opened on its address, nothing else");

    std::printf("%s (%d checks, %d failed)\n", g_fail ? "FAILED" : "ALL PASSED", g_checks, g_fail);
    return g_fail;
}
