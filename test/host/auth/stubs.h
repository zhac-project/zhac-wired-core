// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host stand-ins for what main/auth.cpp touches outside itself: ESP-IDF's NVS / log / timer / random,
// FreeRTOS's mutex, PSA hashing, the HTTP server, the WebSocket server, mDNS and the set-up window.
// The fakes (harness.cpp) keep NVS in a map, serve one request at a time from its headers and body,
// and remember the installed WebSocket token and whether a socket is signed in.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

typedef int esp_err_t;
constexpr esp_err_t ESP_OK = 0;
constexpr esp_err_t ESP_FAIL = -1;
constexpr esp_err_t ESP_ERR_NVS_NOT_FOUND = 0x1102;

#define CONFIG_ZHAC_MDNS_HOSTNAME "zhac"

// Every log line goes to the harness's capture (host_log), so a test can search it for what must never be there.
void host_log(const char* level, const char* tag, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
#define ESP_LOGE(tag, fmt, ...) host_log("E", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) host_log("W", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) host_log("I", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) host_log("D", tag, fmt, ##__VA_ARGS__)

int64_t esp_timer_get_time();
void    esp_fill_random(void* buf, size_t len);

typedef void* SemaphoreHandle_t;
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
#define portMAX_DELAY 0xffffffffu
SemaphoreHandle_t xSemaphoreCreateMutex();
int xSemaphoreTake(SemaphoreHandle_t, int);
int xSemaphoreGive(SemaphoreHandle_t);

typedef uint32_t nvs_handle_t;
enum nvs_open_mode_t { NVS_READONLY, NVS_READWRITE };
esp_err_t nvs_open(const char* ns, nvs_open_mode_t mode, nvs_handle_t* out);
esp_err_t nvs_get_u8(nvs_handle_t, const char* key, uint8_t* out);
esp_err_t nvs_set_u8(nvs_handle_t, const char* key, uint8_t v);
esp_err_t nvs_get_str(nvs_handle_t, const char* key, char* out, size_t* len);
esp_err_t nvs_set_str(nvs_handle_t, const char* key, const char* v);
esp_err_t nvs_get_blob(nvs_handle_t, const char* key, void* out, size_t* len);
esp_err_t nvs_set_blob(nvs_handle_t, const char* key, const void* v, size_t len);
esp_err_t nvs_erase_key(nvs_handle_t, const char* key);
esp_err_t nvs_commit(nvs_handle_t);
void      nvs_close(nvs_handle_t);

typedef int psa_status_t;
constexpr psa_status_t PSA_SUCCESS = 0;
#define PSA_ALG_SHA_256 0
psa_status_t psa_crypto_init();
psa_status_t psa_hash_compute(int alg, const uint8_t* in, size_t in_len, uint8_t* out, size_t out_cap, size_t* out_len);

typedef struct httpd_req { size_t content_len; void* user_ctx; int fd; char uri[160] = {}; } httpd_req_t;
typedef void* httpd_handle_t;
enum httpd_method_t { HTTP_GET, HTTP_POST };
typedef struct httpd_uri {
    const char* uri; httpd_method_t method; esp_err_t (*handler)(httpd_req_t*); void* user_ctx;
} httpd_uri_t;
int       httpd_req_to_sockfd(httpd_req_t*);
size_t    httpd_req_get_hdr_value_len(httpd_req_t*, const char* field);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t*, const char* field, char* val, size_t len);
esp_err_t httpd_resp_set_status(httpd_req_t*, const char* status);
esp_err_t httpd_resp_set_type(httpd_req_t*, const char* type);
esp_err_t httpd_resp_set_hdr(httpd_req_t*, const char* field, const char* value);
esp_err_t httpd_resp_sendstr(httpd_req_t*, const char* str);
int       httpd_req_recv(httpd_req_t*, char* buf, size_t len);
esp_err_t httpd_register_uri_handler(httpd_handle_t, const httpd_uri_t*);

void ws_server_set_api_token(const char* token);
void ws_server_fd_deauth_all();
void ws_server_close_unauthed();

// net_addr.h: a new address of the hub is kept once somebody signed in on it.
void net_addr_signed_in(int fd);

// pair_button.h: the BOOT-button reader (its timer and GPIO live in the firmware; the harness drives auth_pair_tick).
bool pair_button_present();
bool pair_button_watch(bool on);

const char* net_discovery_hostname();

constexpr uint32_t kZapSetupWindowS = 600;
uint32_t zap_setup_secs_left();

inline bool g_random_ok = true;
inline bool hub_random_ok() { return g_random_ok; }
