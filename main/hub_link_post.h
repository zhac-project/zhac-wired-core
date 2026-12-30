// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// One POST to another hub's /api/hub-link. Plain sockets and not esp_http_client: that one has a time limit for each read
// only, so a device that sends a byte at a time would hold every other hub's events, and it logs several errors for each
// try at a hub that is off. Host-tested over real sockets (test/host/hub_link/).
#pragma once

#include <cstddef>
#include <cstdint>

constexpr int kHubConnectMs = 1500;
constexpr int kHubAnswerMs  = 1500;   // from the request to the whole answer

// The HTTP status and the body in `answer` (`cap` counts the NUL; a longer one is dropped: *n = 0). 0: no answer in time.
int hub_link_post(uint32_t ip, uint16_t port, const char* body, char* answer, size_t cap, size_t* n);
