// Deterministic transport/NVS seams; never contacts a printer or network.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define NVS_READONLY 0
#define NVS_READWRITE 1
typedef unsigned nvs_handle_t;
typedef void *esp_http_client_handle_t;
typedef struct {
    const char *url;
    int timeout_ms, buffer_size, buffer_size_tx;
    bool disable_auto_redirect, keep_alive_enable;
} esp_http_client_config_t;
static int64_t esp_timer_get_time(void);
static esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *);
static esp_err_t esp_http_client_open(esp_http_client_handle_t, int);
static int64_t esp_http_client_fetch_headers(esp_http_client_handle_t);
static bool esp_http_client_is_chunked_response(esp_http_client_handle_t);
static int esp_http_client_get_status_code(esp_http_client_handle_t);
static int esp_http_client_read(esp_http_client_handle_t,char *,int);
static bool esp_http_client_is_complete_data_received(esp_http_client_handle_t);
static esp_err_t esp_http_client_close(esp_http_client_handle_t);
static esp_err_t esp_http_client_cleanup(esp_http_client_handle_t);
static esp_err_t nvs_open(const char *,int,nvs_handle_t *);
static esp_err_t nvs_get_u8(nvs_handle_t,const char *,uint8_t *);
static esp_err_t nvs_set_u8(nvs_handle_t,const char *,uint8_t);
static esp_err_t nvs_commit(nvs_handle_t);
static void nvs_close(nvs_handle_t);
