// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// auth — access control for the REST and WebSocket APIs. A port of the
// dual-chip S3's (zhac-net-core main.cpp + rest_ops.cpp): same NVS keys
// (`zhac_auth`), same wire credential (a 32-hex API token, `X-Api-Key` on
// REST, a first `auth` message on WS), same admin-password login that trades
// the password for the token, same per-peer lockout. Secure by default:
// CONFIG_ZHAC_API_AUTH_DEFAULT_ENABLED, and a stored choice always wins.
#pragma once

#include <cstdint>
#include <cstddef>

#include "esp_http_server.h"

void   auth_init();                              // after nvs_flash_init
bool   auth_enabled();
bool   auth_storage_error();                    // true when zhac_auth could not be opened: sign-in forced on, no password set-up
bool   auth_set_enabled(bool en);                // applies at once to REST + WS; false: not saved, a restart
                                                  // brings the saved setting back (review 2026-12-16 R06)
bool   auth_password_is_set();
uint32_t auth_setup_secs_left();               // >0 only while setup is open (no password, hub booted < 10 min ago)
bool   auth_token_old();                        // made before hub_random.cpp: the page asks for a new one
void   auth_new_token(char out[33]);              // 128 random bits in hex: for a token or an id
bool   auth_rotate_token(char* out, size_t cap); // out >= 33; deauths live WS clients
bool   auth_check_token(const char* token, int fd);   // WS first-message auth; fd = the socket (failures lock out its peer)

// The cross-site filter (req_filter.h, review 2026-10-24 HS-01). `from_hub_page`
// is false for a request with a foreign Origin, or a Host that is not the
// hub's IP address or name. `allowed` applies it only while sign-in is off,
// when nothing else stands between a web page and the hub; every API route and
// the WebSocket upgrade use it. Neither answers; callers send the 403 below.
bool   auth_request_from_hub_page(httpd_req_t* req);
bool   auth_request_allowed(httpd_req_t* req);
esp_err_t auth_reply_cross_site(httpd_req_t* req);   // 403 {"error":"cross_site"}
// True with sign-in off, or when the request carries the API token. A request
// that sends no key is no guess: only a key that is sent and wrong counts
// toward its peer's lockout. GET /api/status answers in full only to these
// (review 2026-10-24 HS-08).
bool   auth_request_signed_in(httpd_req_t* req);

// Register a route that needs the API token while auth is on: answers 401
// JSON instead of calling `u->handler` (403 first if the filter above refuses
// the request). Use for every route except the public ones (GET /api/status,
// /api/auth/login, /api/auth/setup, the SPA), which apply the filter themselves.
esp_err_t auth_register_uri(httpd_handle_t hd, const httpd_uri_t* u);

// POST /api/auth/login and /api/auth/setup (public), /api/auth/password, and the link-button pairing routes
// POST /api/auth/pair and GET /api/auth/pair/<request_id> (public; pair_core.h has the rules, the token is
// handed out once to the client that asked after the owner held the hub's button 3-10 s).
void auth_register(httpd_handle_t hd);

// One sample of the pairing button (pair_button.cpp's 50 ms timer, `pressed` = the level is low). True while
// a request is still waiting for the button; false when there is none (or it just ended): stop sampling.
bool   auth_pair_tick(bool pressed);
