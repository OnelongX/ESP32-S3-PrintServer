#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>
typedef uint32_t TickType_t;
typedef void *SemaphoreHandle_t;
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL 1
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_LOGI(tag, ...) ((void)(tag))
#define USB_JOB_WAIT_MS 90000
static const char *TAG = "share-test";
typedef bool (*usb_job_stop_fn)(void *ctx);
typedef struct { bool owned; } usb_job_gate_t;
static usb_job_gate_t s_jobs;
static atomic_bool s_share_owned, s_share_requested, s_share_suspended, s_import_waiting;
static TickType_t s_share_restore_at;
static struct {
    void *dev, *client;
    bool out_inflight, in_inflight, scan_intr_pending, p_intr_pending, ctrl_inflight, scan_claimed, claimed;
    bool connected, gone;
    uint8_t ep_out, ep_in, scan_ep_intr, p_intr, scan_intf, intf, pending_addr;
    struct { uint8_t ep; } scan_wait;
    SemaphoreHandle_t scan_intr_sem, p_intr_sem, scan_in_sem, scan_out_sem, ctrl_mutex, lock;
    atomic_uint generation;
    void (*conn_cb)(bool connected, void *info);
} s_p;
static int xSemaphoreTake(SemaphoreHandle_t sem, unsigned ticks);
static void xSemaphoreGive(SemaphoreHandle_t sem);
static TickType_t xTaskGetTickCount(void);
static void vTaskDelay(TickType_t ticks);
static bool usb_job_gate_take(usb_job_gate_t *gate, unsigned wait, usb_job_stop_fn stop, void *ctx);
static void usb_job_gate_give(usb_job_gate_t *gate);
static unsigned usb_job_gate_waiting(usb_job_gate_t *gate);
static esp_err_t usb_host_endpoint_halt(void *dev, uint8_t ep);
static esp_err_t usb_host_endpoint_flush(void *dev, uint8_t ep);
static esp_err_t usb_host_endpoint_clear(void *dev, uint8_t ep);
static esp_err_t usb_host_interface_release(void *client, void *dev, uint8_t iface);
static esp_err_t usb_host_device_close(void *client, void *dev);
static esp_err_t usb_host_device_addr_list_fill(unsigned cap, uint8_t *addr, int *count);
static void open_device(uint8_t addr);
static void release_device(void);
static void scan_wait_complete(void *wait);
void usb_printer_share_end(void);
