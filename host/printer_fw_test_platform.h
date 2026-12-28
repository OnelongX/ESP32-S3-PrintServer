// Synthetic host platform for the real firmware-store HTTP/USB implementation.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <openssl/sha.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_INVALID_SIZE 1
#define ESP_ERR_TIMEOUT 2
#define ESP_ERR_INVALID_STATE 3
#define ESP_ERR_NO_MEM 4
#define ESP_PARTITION_TYPE_DATA 1
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define LAN_TOKEN "synthetic-test-token"
#define ESP_LOGI(tag,...) ((void)(tag))
#define ESP_LOGW(tag,...) ((void)(tag))
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#define taskENTER_CRITICAL(x) ((void)(x))
#define taskEXIT_CRITICAL(x) ((void)(x))
#define pdPASS 1
typedef struct { size_t size; } esp_partition_t;
typedef struct { uint16_t vid,pid; char device_id[384],manufacturer[48],product[48]; bool raw_stream,id_transport_failed; } usb_printer_info_t;
typedef struct { const unsigned char *body; int64_t length; size_t pos; char status[48], response[2048]; } airprint_http_t;
static const esp_partition_t *esp_partition_find_first(int,int,const char*);
static int esp_partition_read(const esp_partition_t*,size_t,void*,size_t);
static int esp_partition_write(const esp_partition_t*,size_t,const void*,size_t);
static int esp_partition_erase_range(const esp_partition_t*,size_t,size_t);
static int64_t esp_timer_get_time(void);
static const char *esp_err_to_name(int);
static bool usb_printer_get_info(usb_printer_info_t*);
static int usb_printer_firmware_begin(uint32_t);
static bool usb_printer_job_ready(void);
static int usb_printer_refresh_device_id(void);
static void usb_printer_job_end(bool);
static void usb_printer_cancel(void);
static int usb_printer_write(const uint8_t*,size_t);
static bool usb_printer_out_recoverable(void);
static int usb_printer_recover_out_stall(void);
static int usb_printer_flush(void);
static bool usb_printer_job_active(void);
static bool net_printer_job_active(void);
static bool scan_service_active(void);
static bool web_ota_busy(void);
static bool ota_confirmation_pending(void);
static bool wifi_connected(void);
static const char *airprint_http_content_type(airprint_http_t*);
static bool usb_printer_maintenance_begin(void);
static void usb_printer_maintenance_end(void);
static bool net_printer_maintenance_begin(void);
static void net_printer_maintenance_end(void);
#define pdMS_TO_TICKS(x) (x)
static void vTaskDelay(unsigned);
static int xTaskCreatePinnedToCore(void(*)(void*),const char*,unsigned,void*,int,void*,int);
#define MALLOC_CAP_INTERNAL 4
#define xTaskCreatePinnedToCoreWithCaps(f,n,s,a,p,h,c,caps) ((void)(caps),xTaskCreatePinnedToCore((f),(n),(s),(a),(p),(h),(c)))
static void vTaskDelete(void*);
static void events_poke(void);
static size_t events_json_str(char*,size_t,size_t,const char*);
static bool airprint_token_matches(const char*,const char*);
static const char *airprint_http_auth_token(airprint_http_t*);
static void airprint_http_send_ex(airprint_http_t*,const char*,const char*,const char*,const void*,size_t);
static int64_t airprint_http_body_length(airprint_http_t*);
static int airprint_http_read_some(airprint_http_t*,void*,size_t);
static void *heap_caps_malloc(size_t,unsigned);
// Synthetic PSA adapter: OpenSSL hashes plus injected failures in the test.
typedef SHA256_CTX psa_hash_operation_t;
#define PSA_HASH_OPERATION_INIT {0}
#define PSA_SUCCESS 0
#define PSA_ALG_SHA_256 0x02000009u
static int psa_crypto_init(void) { return PSA_SUCCESS; }
static int psa_hash_abort(psa_hash_operation_t *c) { (void)c; return PSA_SUCCESS; }
static int psa_hash_setup(psa_hash_operation_t *, unsigned);
static int psa_hash_update(psa_hash_operation_t *, const unsigned char *, size_t);
static int psa_hash_finish(psa_hash_operation_t *, unsigned char *, size_t, size_t *);
