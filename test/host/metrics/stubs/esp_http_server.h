// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "esp_err.h"
#include <string>
// A request that keeps what the handler answered (harness.cpp).
struct httpd_req_t { std::string status = "200 OK", type, body; };
typedef void* httpd_handle_t;
enum { HTTP_GET };
enum { HTTPD_500_INTERNAL_SERVER_ERROR };
struct httpd_uri_t { const char* uri; int method; esp_err_t (*handler)(httpd_req_t*); void* user_ctx; };
inline esp_err_t httpd_resp_set_status(httpd_req_t* r, const char* s) { r->status = s; return ESP_OK; }
inline esp_err_t httpd_resp_set_type(httpd_req_t* r, const char* t) { r->type = t; return ESP_OK; }
inline esp_err_t httpd_resp_send(httpd_req_t* r, const char* b, long n) { r->body.assign(b, n); return ESP_OK; }
inline esp_err_t httpd_resp_sendstr(httpd_req_t* r, const char* s) { r->body = s; return ESP_OK; }
inline esp_err_t httpd_resp_send_err(httpd_req_t* r, int, const char* s) { r->status = "500"; r->body = s; return ESP_OK; }
