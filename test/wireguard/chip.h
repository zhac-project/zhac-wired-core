// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// The chip for a run on a PC: the few calls of IDF, FreeRTOS and NVS that the glue and the library make. run.sh puts it
// behind each header name they include.
#pragma once
#include "lwip/netif.h"
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif
#define CONFIG_LWIP_TCPIP_TASK_STACK_SIZE 8192
#define CONFIG_WIREGUARD_MAX_PEERS 1

typedef pthread_mutex_t StaticSemaphore_t; typedef pthread_mutex_t* SemaphoreHandle_t;
typedef int BaseType_t; typedef unsigned TickType_t;
typedef pthread_mutex_t portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED PTHREAD_MUTEX_INITIALIZER
#define portENTER_CRITICAL pthread_mutex_lock
#define portEXIT_CRITICAL pthread_mutex_unlock
#define portMAX_DELAY 0xffffffffu
#define pdTRUE 1
#define pdPASS 1
#define pdMS_TO_TICKS(x) (x)
// lwIP's sys_arch of IDF: "am I the TCP/IP task?"
#define LWIP_CORE_LOCK_QUERY_HOLDER 1
int sys_thread_tcpip(int type);

static inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t* b) { pthread_mutex_init(b, 0); return b; }
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { return xSemaphoreCreateMutexStatic((StaticSemaphore_t*)malloc(sizeof(StaticSemaphore_t))); }
static inline int xSemaphoreTake(SemaphoreHandle_t s, TickType_t t) { (void)t; return pthread_mutex_lock(s) == 0; }
static inline int xSemaphoreGive(SemaphoreHandle_t s) { return pthread_mutex_unlock(s) == 0; }

typedef void* TaskHandle_t;
unsigned ulTaskNotifyTake(int clear, TickType_t ticks);
void xTaskNotifyGive(TaskHandle_t t);
static inline unsigned uxTaskGetStackHighWaterMark(TaskHandle_t t) { (void)t; return 4242; }

int zhac_task_create(void (*fn)(void*), const char* name, unsigned stack, void* arg, int prio, TaskHandle_t* out);

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
static inline const char* esp_err_to_name(esp_err_t e) { (void)e; return "error"; }

#define ESP_LOG_DEBUG 4
#define LOG_LOCAL_LEVEL 2
#define esp_log_level_get(t) 2
#define L_(l, t, f, ...) fprintf(stderr, l " %s: " f "\n", t, ##__VA_ARGS__)
#define ESP_LOGE(t, f, ...) L_("E", t, f, ##__VA_ARGS__)
#define ESP_LOGW(t, f, ...) L_("W", t, f, ##__VA_ARGS__)
#define ESP_LOGI(t, f, ...) L_("I", t, f, ##__VA_ARGS__)
#define ESP_LOGD(t, f, ...) do { if (0) L_("D", t, f, ##__VA_ARGS__); } while (0)
#define ESP_LOGV ESP_LOGD

static inline void esp_fill_random(void* p, size_t n) { if (getrandom(p, n, 0) != (ssize_t)n) __builtin_trap(); }
static inline uint32_t esp_random(void) { uint32_t r; esp_fill_random(&r, 4); return r; }

static inline int64_t esp_timer_get_time(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000LL + t.tv_nsec / 1000; }

static inline void mbedtls_platform_zeroize(void* p, size_t n) { explicit_bzero(p, n); }

typedef int nvs_handle_t;
enum { NVS_READONLY, NVS_READWRITE };
#define ESP_ERR_NVS_NOT_FOUND 0x1102
esp_err_t nvs_open(const char*, int, nvs_handle_t*);
esp_err_t nvs_get_blob(nvs_handle_t, const char*, void*, size_t*);
esp_err_t nvs_set_blob(nvs_handle_t, const char*, const void*, size_t);
esp_err_t nvs_get_u64(nvs_handle_t, const char*, uint64_t*);
esp_err_t nvs_set_u64(nvs_handle_t, const char*, uint64_t);
esp_err_t nvs_erase_key(nvs_handle_t, const char*);
esp_err_t nvs_commit(nvs_handle_t);
void nvs_close(nvs_handle_t);

typedef struct netif esp_netif_t;
esp_err_t esp_netif_tcpip_exec(esp_err_t (*fn)(void*), void* ctx);
esp_netif_t* esp_netif_get_handle_from_ifkey(const char* key);
static inline void* esp_netif_get_netif_impl(esp_netif_t* n) { return n; }
#ifdef __cplusplus
}
#endif
