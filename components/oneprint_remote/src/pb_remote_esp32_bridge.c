// Native ESP32-S3-PrintServer bridge for OnePrint Remote Print v1:
// Connects pb_remote.c + pb_remote_esp32.c directly to src/usb_printer.h and src/print_job.h
// with zero placeholder TODOs and full FIFO USB arbitration against AirPrint, RAW 9100, and USB/IP.

#include "pb_remote_esp32_bridge.h"

#include "pb_remote.h"
#include "pb_remote_pal.h"
#include "pb_scheduler.h"
#include "print_job.h"
#include "printer_target.h"
#include "usb_printer.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "pb_remote_esp32_bridge";

#define OP_NVS_NS        "oneprint"
#define OP_NVS_CLOUD_KEY "cloud_v1"

// ============================================================================
// 1. Minimal pb_scheduler implementation (FreeRTOS slot mutexes + esp_timer)

static SemaphoreHandle_t s_slot_mu[PB_USB_SLOTS];
static portMUX_TYPE s_slot_init_spin = portMUX_INITIALIZER_UNLOCKED;

static void ensure_slot_mutex(unsigned slot)
{
    if (slot >= PB_USB_SLOTS || s_slot_mu[slot]) {
        return;
    }
    SemaphoreHandle_t cand = xSemaphoreCreateMutex();
    portENTER_CRITICAL(&s_slot_init_spin);
    if (!s_slot_mu[slot]) {
        s_slot_mu[slot] = cand;
        cand = NULL;
    }
    portEXIT_CRITICAL(&s_slot_init_spin);
    if (cand) {
        vSemaphoreDelete(cand);
    }
}

uint64_t pb_now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000LL);
}

bool pb_slot_wait(unsigned slot, pb_usb_owner_t owner, unsigned timeout_ms,
                  pb_usb_cancel_fn cancelled, void *ctx)
{
    (void)owner;
    if (slot >= PB_USB_SLOTS) {
        return false;
    }
    ensure_slot_mutex(slot);
    if (!s_slot_mu[slot]) {
        return false;
    }
    uint64_t deadline = pb_now_ms() + timeout_ms;
    for (;;) {
        if (cancelled && cancelled(ctx)) {
            return false;
        }
        if (xSemaphoreTake(s_slot_mu[slot], pdMS_TO_TICKS(100)) == pdTRUE) {
            return true;
        }
        if (pb_now_ms() >= deadline) {
            return false;
        }
    }
}

void pb_slot_release(unsigned slot, pb_usb_owner_t owner)
{
    (void)owner;
    if (slot < PB_USB_SLOTS && s_slot_mu[slot]) {
        xSemaphoreGive(s_slot_mu[slot]);
    }
}

// ============================================================================
// 2. pb_remote_ops_t callbacks wired directly to src/usb_printer.h & print_job.h
//    ESP32-S3 OTG exposes slot 0 (single USB Host printer-class port).

static bool esp_probe_slot(void *ctx, unsigned slot,
                           pb_usb_printer_t *out, const printer_driver_t **drv_out)
{
    (void)ctx;
    if (slot != 0 || !out || !drv_out) {
        return false;
    }
#ifdef PRINTSERVER_NO_USB
    const printer_driver_t *drv = net_printer_configured() ? printer_target_driver() : NULL;
    printer_target_config_t tcfg;
    printer_target_get(&tcfg);
    if (!drv || !tcfg.host[0]) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    strlcpy(out->busid, "net-9100", sizeof(out->busid));
    out->vid = 0xfffe;
    out->pid = tcfg.port;
    strlcpy(out->product, drv->make_model ? drv->make_model : tcfg.host, sizeof(out->product));
    snprintf(out->device_id, sizeof(out->device_id), "MFG:%s;MDL:%s;CMD:RAW;",
             drv->usb_mfg ? drv->usb_mfg : "Network", drv->usb_mdl ? drv->usb_mdl : tcfg.driver_id);
    strlcpy(out->interface, "tcp/9100", sizeof(out->interface));
    out->ipp_usb = false;
    *drv_out = drv;
    return true;
#else
    usb_printer_info_t info = {0};
    if (!usb_printer_get_info(&info)) {
        return false;
    }
    const printer_driver_t *drv = print_job_match_usb(&info);
    if (!drv) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    strlcpy(out->busid, "usb-otg0", sizeof(out->busid));
    out->vid = info.vid;
    out->pid = info.pid;
    strlcpy(out->product, info.product, sizeof(out->product));
    strlcpy(out->device_id, info.device_id, sizeof(out->device_id));
    strlcpy(out->interface, info.ipp_usb ? "7/1/4" : "7/1/2", sizeof(out->interface));
    out->ipp_usb = info.ipp_usb;

    *drv_out = drv;
    return true;
#endif
}

static int esp_slot_open(void *ctx, unsigned slot, const printer_driver_t *drv)
{
    (void)ctx;
    if (slot != 0 || !drv) {
        return -1;
    }
#ifdef PRINTSERVER_NO_USB
    return net_printer_configured() && net_printer_job_begin() == 0 ? 0 : -1;
#else
    // Wait in FIFO order behind active AirPrint, RAW 9100, scan, or USB/IP jobs.
    usb_printer_local_want(true);
    esp_err_t err = usb_printer_job_begin_wait(NULL, NULL);
    usb_printer_local_want(false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "usb_printer_job_begin_wait failed: %s", esp_err_to_name(err));
        return -1;
    }
    print_job_reset_sync();
    return 0;
#endif
}

static int esp_slot_write(void *ctx, unsigned slot, const uint8_t *data, size_t len)
{
    (void)ctx;
    if (slot != 0 || (!data && len > 0)) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }
#ifdef PRINTSERVER_NO_USB
    return net_printer_write(data, len) == 0 ? (int)len : -1;
#else
    return usb_printer_write(data, len) == ESP_OK ? (int)len : -1;
#endif
}

static int esp_slot_read(void *ctx, unsigned slot, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)ctx;
    if (slot != 0 || !buf || cap == 0) {
        return -1;
    }
#ifdef PRINTSERVER_NO_USB
    (void)timeout_ms;
    return -1;
#else
    return usb_printer_read(buf, cap, timeout_ms);
#endif
}

static int esp_slot_sync(void *ctx, unsigned slot, const char *what)
{
    (void)ctx;
    if (slot != 0) {
        return -1;
    }
#ifdef PRINTSERVER_NO_USB
    (void)what;
    return net_printer_flush() == 0 ? 0 : -1;
#else
    if (what && what[0]) {
        return print_job_sync(what);
    }
    return usb_printer_flush() == ESP_OK ? 0 : -1;
#endif
}

static void esp_slot_close(void *ctx, unsigned slot, bool link_ok)
{
    (void)ctx;
    if (slot != 0) {
        return;
    }
#ifdef PRINTSERVER_NO_USB
    if (link_ok) {
        (void)net_printer_flush();
    } else {
        net_printer_cancel();
    }
    net_printer_job_end(!link_ok);
#else
    if (link_ok) {
        (void)usb_printer_flush();
    }
    // Issue USB Printer Class SOFT_RESET when a job aborts or is canceled mid-stream.
    usb_printer_job_end(!link_ok);
#endif
}

static const pb_remote_ops_t s_esp_remote_ops = {
    .ctx = NULL,
    .idle_ms = 3000u,
    .slot0_x_shift_hmm = 0,
    .probe_slot = esp_probe_slot,
    .slot_open = esp_slot_open,
    .slot_write = esp_slot_write,
    .slot_read = esp_slot_read,
    .slot_sync = esp_slot_sync,
    .slot_close = esp_slot_close,
};

// ============================================================================
// 3. Lifecycle, NVS token helper & HTTP workbench router

void pb_remote_esp32_bootstrap(void)
{
    for (unsigned s = 0; s < PB_USB_SLOTS; s++) {
        ensure_slot_mutex(s);
    }
    if (!pb_pal_clock_valid()) {
        ESP_LOGI(TAG, "waiting for SNTP wall clock before TLS WSS dial");
    }
    pb_remote_init(&s_esp_remote_ops);
    pb_remote_start();
    ESP_LOGI(TAG, "OnePrint Remote Print v1 started (chunk=%u B)", (unsigned)PB_REMOTE_CHUNK_PLAIN);
}

void pb_remote_esp32_shutdown(void)
{
    pb_remote_stop();
}

void pb_remote_esp32_on_usb_changed(void)
{
    pb_remote_notify_usb_changed();
}

esp_err_t pb_remote_esp32_save_cloud_token(const char *token_hex64)
{
    if (!token_hex64 || strlen(token_hex64) != 64) {
        return ESP_ERR_INVALID_ARG;
    }
    char cfg[70];
    snprintf(cfg, sizeof(cfg), "2:%s", token_hex64);

    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open(OP_NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        pb_pal_zeroize(cfg, sizeof(cfg));
        return err;
    }
    err = nvs_set_str(nvs, OP_NVS_CLOUD_KEY, cfg);
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    pb_pal_zeroize(cfg, sizeof(cfg));
    nvs_close(nvs);
    return err;
}

bool pb_remote_esp32_http(airprint_http_t *h, const char *method, const char *path)
{
    return pb_remote_http(h, method, path);
}
