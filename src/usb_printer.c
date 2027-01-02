// USB printer class host driver (single device, no hub support).
//
// Tasks:
//   usb_lib     - runs usb_host_lib_handle_events()
//   usb_client  - runs usb_host_client_handle_events(); opens/claims/tears
//                 down the printer and executes all transfer callbacks
// A print job runs in its own task and talks to the printer through
// usb_printer_write()/flush()/wait_response(). A scan uses the device's
// vendor interface through usb_scanner_*(); it holds the device like a job.
#ifdef ONEPRINT_USB_SHARE_TEST
#include "usb_share_test_hal.h"
#else
#include "usb_printer.h"
#include "cloud_control.h"
#include "printer_fw_store.h"
#include "printer_fw_policy.h"
#include "usb_diag.h"
#include "usb_scan_wait.h"
#include "brother_scan.h"
#include "printer_driver.h"
#ifdef PRINTSERVER_USBIP_IMPORT
#include "usbip_printer.h"
static bool s_import;
#endif

#include <stdatomic.h>
#include <string.h>

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/usb_helpers.h"
#include "usb/usb_host.h"

static const char *TAG = "usb_printer";

#define OUT_XFER_SIZE 4096      // two of these: one filling while one is sent; DMA/internal RAM is scarce
#define OUT_XFER_COUNT 2
#define IN_XFER_SIZE 512        // multiple of the 64-byte full-speed MPS
#define PRN_ID_BUFFER_SIZE 1024
#define CTRL_XFER_SIZE (sizeof(usb_setup_packet_t) + PRN_ID_BUFFER_SIZE)
#define RESP_BUF_SIZE 2048
#define MSG_BUF_SIZE 4096       // reassembly of one XML reply (status is ~1 KB)
#define BIN_RX_BUF_SIZE 1024    // binary back-channel ring buffer (Canon CAPT)
#define USBIP_RX_BUF_SIZE 4096  // reverse data forwarded to a USB/IP client
#define IN_POLL_IDLE_MS 2000    // back-channel poll interval; every read returns
#define IN_POLL_JOB_MS 250      // a fresh ~1 KB status, so don't read back-to-back

#define SCAN_OUT_SIZE 4224      // largest scanner command: gamma table, 16 + 2056 bytes
#define SCAN_IN_SIZE USB_SCAN_MAX_READ
#define SCAN_MAX_BULK_PACKETS 127   // ESP32-S3 host controller limit per transfer

// These buffers come from internal DMA-capable RAM. The S3 has ~210 KB of
// internal heap on this board; exceeding this budget starves the scan and
// HTTP/IPP worker threads (they could not even allocate a TCB).
_Static_assert(OUT_XFER_SIZE * OUT_XFER_COUNT <= 8 * 1024,
               "USB print OUT DMA buffers exceed 8 KB");
_Static_assert(OUT_XFER_SIZE * OUT_XFER_COUNT + SCAN_OUT_SIZE + SCAN_IN_SIZE <= 24 * 1024,
               "USB DMA buffers exceed the 24 KB internal budget");

#define USB_CLASS_PRINTER 0x07
#define USB_CLASS_VENDOR 0xff
#define PRN_REQ_GET_DEVICE_ID 0
#define PRN_REQ_GET_PORT_STATUS 1
#define PRN_REQ_SOFT_RESET 2

typedef struct {
    usb_host_client_handle_t client;
    TaskHandle_t client_task;
    usb_printer_conn_cb_t conn_cb;
    SemaphoreHandle_t lock;             // protects resp buffer and info

    // device (owned by the client task)
    uint8_t pending_addr;
    atomic_bool gone;
    atomic_bool closing;                // teardown started: no new IN submissions
    atomic_bool connected;
    usb_device_handle_t dev;
    uint8_t intf, alt, ep_out, ep_in, protocol, config_index, ep0_mps;
    uint8_t p_intr;                     // printer-class interrupt IN (0x81)
    uint16_t p_intr_mps;
    usb_transfer_t *p_intr_xfer;        // persistent URB: never freed while queued in HCD
    SemaphoreHandle_t p_intr_sem;
    bool p_intr_pending;
    bool claimed;
    usb_printer_info_t info;

    // transfers
    usb_transfer_t *out[OUT_XFER_COUNT];
    usb_transfer_t *in;
    usb_transfer_t *ctrl;
    QueueHandle_t out_free;             // OUT transfers not in flight
    usb_transfer_t *fill;               // OUT transfer being filled by the job
    atomic_int out_inflight;            // OUT transfers submitted, not completed
    atomic_bool in_inflight;
    atomic_bool in_stopped;             // IN endpoint failed, stop polling
    TickType_t in_last;                 // when the last IN read completed
    atomic_bool ctrl_inflight;
    SemaphoreHandle_t ctrl_sem;
    SemaphoreHandle_t ctrl_mutex;
    atomic_bool bin_rx_active;          // raw binary back-channel mode (Canon CAPT)
    uint8_t bin_rx[BIN_RX_BUF_SIZE];    // circular buffer protected by s_p.lock
    size_t bin_rx_head, bin_rx_len;
    SemaphoreHandle_t bin_rx_sem;

    // scanner interface
    uint8_t scan_intf, scan_ep_out, scan_ep_in, scan_ep_intr;
    uint16_t scan_intr_mps;
    uint16_t scan_mps;                  // bulk IN max packet size: reads are multiples of it
    bool scan_claimed, scan_brother, scan_hp_escl;
    atomic_bool scan_active;
    atomic_bool scan_stuck;             // unresolved session: quarantine until detach
    scan_wait_t scan_wait;              // worker owns until job_active is released
    atomic_uint scan_last_ep;
    usb_transfer_t *scan_out, *scan_in;
    SemaphoreHandle_t scan_out_sem, scan_in_sem, scan_intr_sem;
    // A missing interrupt is normal. Keep the transfer queued (possibly
    // across jobs) instead of halting the channel on each polling timeout.
    usb_transfer_t *scan_intr;
    bool scan_intr_pending;             // scan worker, then client task after the job releases ownership

    // job state
    atomic_uint generation;             // change when the device is detached
    atomic_bool job_active;             // a print job or a scan holds the device
    atomic_bool cancel;
    TickType_t stall_limit;             // RAW only, 0 preserves the original wait
    atomic_int out_status;  // first failed OUT status in the job
    bool firmware_job;                 // cold-boot firmware delivery, not print data

    char resp[RESP_BUF_SIZE];           // non-status replies, one line each
    size_t resp_len;
    char msg[MSG_BUF_SIZE];             // XML reply being reassembled (client task)
    size_t msg_len;
    char last_status[320];              // last logged status summary
    usb_printer_status_t status;        // parsed GetStatusResponse (under lock)
    uint8_t port_status;                // last successful GET_PORT_STATUS
    bool port_status_valid;             // port_status can be served to USB/IP
    bool port_status_unsupported;       // class GET_PORT_STATUS returned STALL
    bool soft_reset_unsupported;        // class SOFT_RESET returned STALL
    uint8_t *usbip_rx;                  // PSRAM ring for a USB/IP client
    size_t usbip_rx_head, usbip_rx_len;
} printer_t;

static printer_t s_p;
#if defined(PRINTSERVER_USBIP_IMPORT) && defined(USBIP_IMPORT_HOST)
static void usbip_import_task(void *arg)
{
    (void)arg;
    // Give the boot health confirmation time, then retry the import.
    vTaskDelay(pdMS_TO_TICKS(10000));
    for (int i = 0; i < 8; ++i) {
        vTaskDelay(pdMS_TO_TICKS(3000));
        if (usbip_printer_import(USBIP_IMPORT_HOST, 3240)) {
            s_import = true;
            usb_printer_info_t info;
            if (usbip_printer_info(&info) && s_p.conn_cb)
                s_p.conn_cb(true, &info);
            ESP_LOGI("usbip_import", "import active: %04x:%04x", info.vid, info.pid);
            vTaskDelete(NULL);
        }
    }
    ESP_LOGE("usbip_import", "import failed after retries");
    vTaskDelete(NULL);
}
#endif
static usb_job_gate_t s_jobs = USB_JOB_GATE_INIT;
static atomic_bool s_share_owned, s_share_requested, s_share_suspended, s_import_waiting;
static atomic_bool s_scan_capable;
static TickType_t s_share_restore_at;


// ---------------------------------------------------------------------------
// transfer callbacks (run in the client task)

// Reset only after the previous job has returned every OUT transfer.
static atomic_uint job_out_bytes;
unsigned usb_printer_fw_bytes(void) { return atomic_load(&job_out_bytes); }

static void out_cb(usb_transfer_t *xfer)
{
    if (xfer->actual_num_bytes > 0)
        atomic_fetch_add(&job_out_bytes,(unsigned)xfer->actual_num_bytes);
    if (xfer->status != USB_TRANSFER_STATUS_COMPLETED && s_p.out_status == USB_TRANSFER_STATUS_COMPLETED) {
        s_p.out_status = xfer->status;
        ESP_LOGW(TAG, "bulk OUT failed, status %d", xfer->status);
    }
    atomic_fetch_sub(&s_p.out_inflight, 1);
    xQueueSend(s_p.out_free, &xfer, 0);
}

static bool is_capt_printer(const usb_printer_info_t *info)
{
    return info->vid == CANON_VID &&
           (info->pid == 0x2676 || info->pid == 0x266a || info->pid == 0x26da || info->pid == 0x26db ||
            info->pid == 0x271a || strstr(info->device_id, "CMD:CAPT") != NULL ||
            strstr(info->device_id, "MDL:LBP2900") != NULL || strstr(info->device_id, "MDL:LBP3000") != NULL ||
            strstr(info->device_id, "MDL:LBP3010") != NULL || strstr(info->device_id, "MDL:LBP3018") != NULL ||
            strstr(info->device_id, "MDL:LBP3100") != NULL || strstr(info->device_id, "MDL:LBP6000") != NULL ||
            strstr(info->device_id, "MDL:LBP6018") != NULL);
}

static void in_submit(void)
{
    // IPP responses belong to usb_printer_read(). Polling here can consume
    // the HTTP status line before the synchronous reader starts.
    if (s_share_owned || s_p.gone || s_p.scan_active || s_p.scan_stuck || atomic_load(&s_p.bin_rx_active) ||
        is_capt_printer(&s_p.info) || s_p.info.vid != CANON_VID || s_p.protocol == 4 ||
        !s_p.ep_in || atomic_load(&s_p.in_stopped) || atomic_load(&s_p.closing))
        return;
    if (atomic_exchange(&s_p.in_inflight, true))
        return;
    s_p.in->num_bytes = IN_XFER_SIZE;
    if (usb_host_transfer_submit(s_p.in) != ESP_OK)
        atomic_store(&s_p.in_inflight, false);
}

// copies the text of <tag>...</tag> (first occurrence) into out
static void xml_value(const char *msg, const char *tag, char *out, size_t n)
{
    out[0] = 0;
    const char *p = strstr(msg, tag);
    if (!p)
        return;
    p += strlen(tag);
    size_t i = 0;
    while (p[i] && p[i] != '<' && p[i] != ']' && i < n - 1) {
        out[i] = p[i];
        i++;
    }
    out[i] = 0;
}

static void resp_append(const char *line)
{
    size_t n = strlen(line);
    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    if (s_p.resp_len + n + 1 >= RESP_BUF_SIZE)     // full: drop the history
        s_p.resp_len = 0;
    memcpy(s_p.resp + s_p.resp_len, line, n);
    s_p.resp_len += n;
    s_p.resp[s_p.resp_len++] = '\n';
    s_p.resp[s_p.resp_len] = 0;
    xSemaphoreGive(s_p.lock);
}

// One complete IVEC reply. Status replies are only logged when they change;
// everything else (StartJobResponse, ...) is logged and kept for
// usb_printer_wait_response().
static void handle_reply(const char *msg)
{
    char op[48], resp[24], detail[64];
    xml_value(msg, "<ivec:operation>", op, sizeof(op));
    xml_value(msg, "<ivec:response>", resp, sizeof(resp));
    xml_value(msg, "<ivec:response_detail>", detail, sizeof(detail));
    if (strcmp(op, "GetStatusResponse") == 0) {
        char status[24], sdetail[48], data[240], summary[sizeof(s_p.last_status)];
        xml_value(msg, "<ivec:status>", status, sizeof(status));
        xml_value(msg, "<ivec:status_detail>", sdetail, sizeof(sdetail));
        xml_value(msg, "<![CDATA[", data, sizeof(data));
        snprintf(summary, sizeof(summary), "%s (%s) %s", status, sdetail[0] ? sdetail : "-", data);
        xSemaphoreTake(s_p.lock, portMAX_DELAY);
        s_p.status.valid = true;
        snprintf(s_p.status.state, sizeof(s_p.status.state), "%s", status);
        snprintf(s_p.status.detail, sizeof(s_p.status.detail), "%s", sdetail);
        snprintf(s_p.status.data, sizeof(s_p.status.data), "%s", data);
        xSemaphoreGive(s_p.lock);
        if (strcmp(summary, s_p.last_status) != 0) {
            strcpy(s_p.last_status, summary);
            ESP_LOGI(TAG, "printer status: %s", summary);
        }
        return;
    }
    char line[160];
    snprintf(line, sizeof(line), "%s %s %s", op[0] ? op : "?", resp, detail);
    ESP_LOGI(TAG, "printer reply: %s", line);
    resp_append(line);
}

static void bin_rx_push(const uint8_t *src, size_t n)
{
    if (!n)
        return;
    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    if (n >= BIN_RX_BUF_SIZE) {
        src += n - BIN_RX_BUF_SIZE;
        n = BIN_RX_BUF_SIZE;
        s_p.bin_rx_head = 0;
        s_p.bin_rx_len = 0;
    } else if (s_p.bin_rx_len + n > BIN_RX_BUF_SIZE) {
        size_t drop = s_p.bin_rx_len + n - BIN_RX_BUF_SIZE;
        s_p.bin_rx_head = (s_p.bin_rx_head + drop) % BIN_RX_BUF_SIZE;
        s_p.bin_rx_len -= drop;
    }
    for (size_t i = 0; i < n; i++) {
        size_t idx = (s_p.bin_rx_head + s_p.bin_rx_len) % BIN_RX_BUF_SIZE;
        s_p.bin_rx[idx] = src[i];
        s_p.bin_rx_len++;
    }
    xSemaphoreGive(s_p.lock);
}

static size_t bin_rx_pop(uint8_t *dst, size_t cap)
{
    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    size_t n = s_p.bin_rx_len < cap ? s_p.bin_rx_len : cap;
    for (size_t i = 0; i < n; i++) {
        dst[i] = s_p.bin_rx[s_p.bin_rx_head];
        s_p.bin_rx_head = (s_p.bin_rx_head + 1) % BIN_RX_BUF_SIZE;
        s_p.bin_rx_len--;
    }
    xSemaphoreGive(s_p.lock);
    return n;
}

// A USB/IP client may read the printer's reverse channel through the virtual
// bulk IN endpoint. Keep a separate bounded copy: the local driver still gets
// the original bytes and this ring only drops data when no client drains it.
static void usbip_rx_push(const uint8_t *src, size_t n)
{
    if (!n)
        return;
    if (!s_p.usbip_rx) {
        // Keep the 4 KiB reverse ring out of internal RAM: the USB/IP tasks
        // need their stacks there, and this buffer is only a convenience copy.
        s_p.usbip_rx = heap_caps_malloc(USBIP_RX_BUF_SIZE, MALLOC_CAP_SPIRAM);
        if (!s_p.usbip_rx)
            return;
    }
    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    if (n >= USBIP_RX_BUF_SIZE) {
        src += n - USBIP_RX_BUF_SIZE;
        n = USBIP_RX_BUF_SIZE;
        s_p.usbip_rx_head = 0;
        s_p.usbip_rx_len = 0;
    } else if (s_p.usbip_rx_len + n > USBIP_RX_BUF_SIZE) {
        size_t drop = s_p.usbip_rx_len + n - USBIP_RX_BUF_SIZE;
        s_p.usbip_rx_head = (s_p.usbip_rx_head + drop) % USBIP_RX_BUF_SIZE;
        s_p.usbip_rx_len -= drop;
    }
    for (size_t i = 0; i < n; i++) {
        size_t idx = (s_p.usbip_rx_head + s_p.usbip_rx_len) % USBIP_RX_BUF_SIZE;
        s_p.usbip_rx[idx] = src[i];
        s_p.usbip_rx_len++;
    }
    xSemaphoreGive(s_p.lock);
}

size_t usb_printer_usbip_rx_take(uint8_t *dst, size_t cap)
{
    if (!dst || !cap || !s_p.usbip_rx) return 0;
    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    size_t n = s_p.usbip_rx_len < cap ? s_p.usbip_rx_len : cap;
    for (size_t i = 0; i < n; i++) {
        dst[i] = s_p.usbip_rx[s_p.usbip_rx_head];
        s_p.usbip_rx_head = (s_p.usbip_rx_head + 1) % USBIP_RX_BUF_SIZE;
        s_p.usbip_rx_len--;
    }
    xSemaphoreGive(s_p.lock);
    return n;
}

static void in_cb(usb_transfer_t *xfer)
{
    atomic_store(&s_p.in_inflight, false);
    s_p.in_last = xTaskGetTickCount();
    // Teardown owns the endpoint from here: do not touch the ring buffers and
    // never re-submit a transfer that release_device() is about to free.
    if (atomic_load(&s_p.closing))
        return;
    if (xfer->status == USB_TRANSFER_STATUS_COMPLETED && xfer->actual_num_bytes > 0 &&
        s_p.protocol != 4)
        usbip_rx_push(xfer->data_buffer, (size_t)xfer->actual_num_bytes);
    if (atomic_load(&s_p.bin_rx_active)) {
        if (xfer->status == USB_TRANSFER_STATUS_COMPLETED && xfer->actual_num_bytes > 0) {
            bin_rx_push(xfer->data_buffer, (size_t)xfer->actual_num_bytes);
        } else if (xfer->status != USB_TRANSFER_STATUS_COMPLETED && xfer->status != USB_TRANSFER_STATUS_CANCELED &&
                   xfer->status != USB_TRANSFER_STATUS_NO_DEVICE) {
            ESP_LOGW(TAG, "bulk IN failed (status %d), binary back channel disabled", xfer->status);
            atomic_store(&s_p.in_stopped, true);
        }
        xSemaphoreGive(s_p.bin_rx_sem);
        return;
    }
    if (xfer->status == USB_TRANSFER_STATUS_COMPLETED && xfer->actual_num_bytes > 0) {
        size_t n = xfer->actual_num_bytes;
        if (s_p.protocol == 4) return;
        if (s_p.msg_len + n >= MSG_BUF_SIZE) {
            ESP_LOGW(TAG, "back-channel message too long, dropped");
            s_p.msg_len = 0;
        }
        memcpy(s_p.msg + s_p.msg_len, xfer->data_buffer, n);
        s_p.msg_len += n;
        s_p.msg[s_p.msg_len] = 0;
        char *end;
        while ((end = strstr(s_p.msg, "</cmd>")) != NULL) {
            end += strlen("</cmd>");
            char saved = *end;
            *end = 0;
            handle_reply(s_p.msg);
            *end = saved;
            size_t used = end - s_p.msg;
            memmove(s_p.msg, end, s_p.msg_len - used + 1);
            s_p.msg_len -= used;
        }
        // skip whitespace between replies
        while (s_p.msg_len && (s_p.msg[0] == '\r' || s_p.msg[0] == '\n' || s_p.msg[0] == ' ')) {
            memmove(s_p.msg, s_p.msg + 1, s_p.msg_len--);
        }
        if (s_p.msg_len)
            in_submit();        // rest of a reply is still pending
    } else if (xfer->status != USB_TRANSFER_STATUS_COMPLETED && xfer->status != USB_TRANSFER_STATUS_CANCELED &&
               xfer->status != USB_TRANSFER_STATUS_NO_DEVICE) {
        ESP_LOGW(TAG, "bulk IN failed (status %d), back channel disabled", xfer->status);
        atomic_store(&s_p.in_stopped, true);
    }
}

static void ctrl_cb(usb_transfer_t *xfer)
{
    atomic_store(&s_p.ctrl_inflight, false);
    xSemaphoreGive(s_p.ctrl_sem);
}

// Synchronous control transfer. Callable from any task: from the client task
// it pumps client events itself, since that is where the callback runs.
static esp_err_t ctrl_request(uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue, uint16_t wIndex,
                              uint16_t wLength, uint8_t *data, size_t *actual)
{
    if (!s_p.dev || s_p.gone)
        return ESP_ERR_INVALID_STATE;
    if (wLength > CTRL_XFER_SIZE - sizeof(usb_setup_packet_t))
        return ESP_ERR_INVALID_SIZE;
    xSemaphoreTake(s_p.ctrl_mutex, portMAX_DELAY);
    if (!s_p.ctrl || !s_p.dev || s_p.gone || atomic_load(&s_p.ctrl_inflight) ||
        (s_share_owned && xTaskGetCurrentTaskHandle() != s_p.client_task)) {
        xSemaphoreGive(s_p.ctrl_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    usb_setup_packet_t *setup = (usb_setup_packet_t *)s_p.ctrl->data_buffer;
    setup->bmRequestType = bmRequestType;
    setup->bRequest = bRequest;
    setup->wValue = wValue;
    setup->wIndex = wIndex;
    setup->wLength = wLength;
    if (!(bmRequestType & USB_BM_REQUEST_TYPE_DIR_IN) && wLength && data)
        memcpy(s_p.ctrl->data_buffer + sizeof(usb_setup_packet_t), data, wLength);
    // Control IN DMA needs room for complete endpoint packets. The device
    // still sees the original wLength, and callers receive at most that length.
    unsigned data_len = wLength;
    if (bmRequestType & USB_BM_REQUEST_TYPE_DIR_IN)
        data_len = usb_round_up_to_mps(wLength, s_p.ep0_mps);
    s_p.ctrl->num_bytes = sizeof(usb_setup_packet_t) + data_len;
    s_p.ctrl->device_handle = s_p.dev;
    s_p.ctrl->bEndpointAddress = 0;
    atomic_store(&s_p.ctrl_inflight, true);
    xSemaphoreTake(s_p.ctrl_sem, 0);

    esp_err_t err = usb_host_transfer_submit_control(s_p.client, s_p.ctrl);
    if (err == ESP_OK) {
        bool in_client = xTaskGetCurrentTaskHandle() == s_p.client_task;
        TickType_t start = xTaskGetTickCount();
        while (atomic_load(&s_p.ctrl_inflight) && xTaskGetTickCount() - start < pdMS_TO_TICKS(2000)) {
            if (in_client)
                usb_host_client_handle_events(s_p.client, pdMS_TO_TICKS(10));
            else
                xSemaphoreTake(s_p.ctrl_sem, pdMS_TO_TICKS(100));
        }
        if (atomic_load(&s_p.ctrl_inflight)) {
            err = ESP_ERR_TIMEOUT;
            usb_diag_event(UD_TIMEOUT, 0, bRequest);
            ESP_LOGW(TAG, "USB control transfer 0x%02x/0x%02x timed out", bmRequestType, bRequest);
        } else if (s_p.ctrl->status != USB_TRANSFER_STATUS_COMPLETED) {
            usb_diag_control_failed(bmRequestType, bRequest, s_p.ctrl->status);
            err = ESP_FAIL;
        }
    } else {
        atomic_store(&s_p.ctrl_inflight, false);
    }
    if (err == ESP_OK && (bmRequestType & USB_BM_REQUEST_TYPE_DIR_IN) && data) {
        size_t n = s_p.ctrl->actual_num_bytes >= (int)sizeof(usb_setup_packet_t)
                     ? (size_t)s_p.ctrl->actual_num_bytes - sizeof(usb_setup_packet_t) : 0;
        if (n > wLength)
            n = wLength;
        memcpy(data, s_p.ctrl->data_buffer + sizeof(usb_setup_packet_t), n);
        if (actual)
            *actual = n;
    }
    xSemaphoreGive(s_p.ctrl_mutex);
    return err;
}

// ---------------------------------------------------------------------------
// attach / detach (client task)

static void str_desc_ascii(const usb_str_desc_t *d, char *out, size_t out_len)
{
    size_t j = 0;
    if (d && d->bLength >= 2) {
        for (size_t i = 0; i < (size_t)(d->bLength - 2) / 2 && j < out_len - 1; i++) {
            uint16_t ch = d->wData[i];
            out[j++] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '?';
        }
    }
    out[j] = 0;
}

static void free_scan_transfers(void)
{
    if (s_p.scan_out)
        usb_host_transfer_free(s_p.scan_out);
    if (s_p.scan_in)
        usb_host_transfer_free(s_p.scan_in);
    s_p.scan_out = s_p.scan_in = NULL;
}

// Defined below; needed by release_device() to stop a pending bulk IN before
// the transfer is freed.
static void abort_endpoint(uint8_t ep);

static void release_device(void)
{
    // Stop new IN submissions first, then make sure the canned bulk IN (which
    // re-submits itself) has really been reaped before any transfer is freed.
    // Freeing an in-flight transfer lets the HCD complete into freed memory.
    atomic_store(&s_p.closing, true);
    if (atomic_load(&s_p.in_inflight) && !atomic_load(&s_p.gone))
        abort_endpoint(s_p.ep_in);
    for (int i = 0; i < 20 && atomic_load(&s_p.in_inflight); i++)
        vTaskDelay(pdMS_TO_TICKS(5));
    if (atomic_load(&s_p.in_inflight)) {
        // The HCD still owns the transfer: keep the device and every transfer
        // allocated rather than free memory a callback may still write to.
        ESP_LOGW(TAG, "bulk IN still in flight at release; device kept");
        return;
    }
    if (s_p.claimed)
        usb_host_interface_release(s_p.client, s_p.dev, s_p.intf);
    s_p.claimed = false;
    // All outstanding callbacks have been reaped before detach.
    free_scan_transfers();
    if (s_p.scan_claimed)
        usb_host_interface_release(s_p.client, s_p.dev, s_p.scan_intf);
    s_p.scan_claimed = s_p.scan_brother = s_p.scan_hp_escl = false;
    if (s_p.scan_intr)
        usb_host_transfer_free(s_p.scan_intr);  // detach reaps the interrupt before releasing the device
    s_p.scan_intr = NULL;
    s_p.scan_ep_in = s_p.scan_ep_out = s_p.scan_ep_intr = 0;
    s_p.scan_intr_mps = 0;
    if (s_p.p_intr_xfer)
        usb_host_transfer_free(s_p.p_intr_xfer);
    s_p.p_intr_xfer = NULL;
    s_p.p_intr_pending = false;
    s_p.p_intr = 0;
    s_p.p_intr_mps = 0;
    for (int i = 0; i < OUT_XFER_COUNT; i++) {
        if (s_p.out[i])
            usb_host_transfer_free(s_p.out[i]);
        s_p.out[i] = NULL;
    }
    if (s_p.in)
        usb_host_transfer_free(s_p.in);
    if (s_p.ctrl)
        usb_host_transfer_free(s_p.ctrl);
    s_p.in = s_p.ctrl = NULL;
    xQueueReset(s_p.out_free);
    if (s_p.dev)
        usb_host_device_close(s_p.client, s_p.dev);
    s_p.dev = NULL;
    s_p.ep_in = s_p.ep_out = 0;
    s_p.intf = s_p.alt = s_p.protocol = 0;
}

// Ranks printer-class protocols: 2 = bidirectional (preferred), 1 =
// unidirectional, 3 = IEEE 1284.4 (packetized, we only use it as a plain
// OUT pipe).
static int proto_rank(int proto)
{
    return proto == 2 ? 3 : proto == 1 ? 2 : proto == 3 ? 1 : 0;
}

static bool canon_capt_pid(uint16_t pid)
{
    return pid == 0x2676 || pid == 0x266a || pid == 0x26da || pid == 0x26db || pid == 0x271a;
}

// Finds the printer-class interface, preferring the bidirectional protocol.
static bool find_printer_interface(const usb_config_desc_t *cfg, bool canon_legacy, bool capt_vendor_ok)
{
    int offset = 0, best_rank = -1;
    uint8_t cur_intf = 0, cur_alt = 0, cur_out = 0, cur_in = 0, cur_intr = 0;
    uint16_t cur_intr_mps = 0;
    bool in_printer = false, vendor_capt = false;
    const usb_standard_desc_t *d = (const usb_standard_desc_t *)cfg;

    // commits the interface collected so far if it beats the current best
    #define COMMIT()                                                                        \
        do {                                                                                \
            int rank = proto_rank(cur_proto);                                               \
            if (capt_vendor_ok && cur_proto == 2) {                                         \
                /* Prefer a complete printer-class pair over vendor bulk. */                \
                if (vendor_capt && !cur_in) rank = 0;                                       \
                else if (cur_in) rank += vendor_capt ? 1 : 2;                               \
            }                                                                               \
            if (in_printer && cur_out && rank > 0 && rank > best_rank) {                    \
                best_rank = rank;                                                           \
                s_p.intf = cur_intf;                                                        \
                s_p.protocol = cur_proto;                                                  \
                s_p.alt = cur_alt;                                                          \
                s_p.ep_out = cur_out;                                                       \
                s_p.ep_in = cur_proto == 2 ? cur_in : 0;                                    \
                s_p.p_intr = cur_intr;                                                      \
                s_p.p_intr_mps = cur_intr_mps;                                              \
            }                                                                               \
        } while (0)

    int cur_proto = 0;
    while ((d = usb_parse_next_descriptor(d, cfg->wTotalLength, &offset)) != NULL) {
        if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            COMMIT();
            const usb_intf_desc_t *intf = (const usb_intf_desc_t *)d;
            vendor_capt = capt_vendor_ok && intf->bInterfaceClass == USB_CLASS_VENDOR &&
                          intf->bAlternateSetting == 0;
            in_printer = (intf->bInterfaceClass == USB_CLASS_PRINTER && intf->bInterfaceSubClass == 1 &&
                          (intf->bInterfaceProtocol != 3 || canon_legacy)) || vendor_capt;
            cur_intf = intf->bInterfaceNumber;
            cur_alt = intf->bAlternateSetting;
            // CAPT devices can expose a vendor-specific bulk interface with
            // protocol 0. Treat it as bidirectional after endpoint discovery
            // so the existing CAPT transport can use the same job path.
            cur_proto = vendor_capt ? 2 : intf->bInterfaceProtocol;
            cur_out = cur_in = cur_intr = 0;
            cur_intr_mps = 0;
        } else if (in_printer && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)d;
            if ((ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK) == USB_BM_ATTRIBUTES_XFER_BULK) {
                if (ep->bEndpointAddress & USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK)
                    cur_in = ep->bEndpointAddress;
                else
                    cur_out = ep->bEndpointAddress;
            } else if ((ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK) == USB_BM_ATTRIBUTES_XFER_INT &&
                       (ep->bEndpointAddress & USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK)) {
                cur_intr = ep->bEndpointAddress;
                cur_intr_mps = ep->wMaxPacketSize & 0x7ff;
            }
        }
    }
    COMMIT();
    #undef COMMIT
    return best_rank >= 0;
}

static bool find_ipp_usb_interface(const usb_config_desc_t *cfg, uint8_t *out_intf, uint8_t *out_alt,
                                   uint8_t *out_ep_out, uint8_t *out_ep_in)
{
    int offset = 0;
    const usb_standard_desc_t *d = (const usb_standard_desc_t *)cfg;
    bool in_ipp = false;
    uint8_t cur_intf = 0, cur_alt = 0, cur_out = 0, cur_in = 0;
    for (;;) {
        d = usb_parse_next_descriptor(d, cfg->wTotalLength, &offset);
        if (!d || d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            if (in_ipp && cur_out && cur_in) {
                *out_intf = cur_intf;
                *out_alt = cur_alt;
                *out_ep_out = cur_out;
                *out_ep_in = cur_in;
                return true;
            }
            if (!d)
                break;
            const usb_intf_desc_t *intf = (const usb_intf_desc_t *)d;
            in_ipp = intf->bInterfaceClass == USB_CLASS_PRINTER && intf->bInterfaceSubClass == 1 &&
                     intf->bInterfaceProtocol == 4;
            cur_intf = intf->bInterfaceNumber;
            cur_alt = intf->bAlternateSetting;
            cur_out = cur_in = 0;
        } else if (in_ipp && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)d;
            if ((ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK) == USB_BM_ATTRIBUTES_XFER_BULK) {
                if (ep->bEndpointAddress & USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK)
                    cur_in = ep->bEndpointAddress;
                else
                    cur_out = ep->bEndpointAddress;
            }
        }
    }
    return false;
}

// Logs every interface and endpoint (useful when a new device shows up).
// Vendor-class IPP-over-USB: some printers (HP DeskJet 2700) keep IPP on a
// vendor interface instead of class 7/1/4. Only alt setting 0 with a bulk IN
// and a bulk OUT endpoint qualifies; the caller claims it only for a driver
// that requires IPP-over-USB, so an unmatched device keeps its interfaces.
static bool find_vendor_ipp_interface(const usb_config_desc_t *cfg, bool deskjet, uint8_t *out_intf, uint8_t *out_alt,
                                      uint8_t *out_ep_out, uint8_t *out_ep_in)
{
    int offset = 0;
    const usb_standard_desc_t *d = (const usb_standard_desc_t *)cfg;
    bool in_vendor = false;
    uint8_t cur_intf = 0, cur_alt = 0, cur_out = 0, cur_in = 0;
    for (;;) {
        d = usb_parse_next_descriptor(d, cfg->wTotalLength, &offset);
        if (!d || d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            if (in_vendor && cur_out && cur_in) {
                *out_intf = cur_intf;
                *out_alt = cur_alt;
                *out_ep_out = cur_out;
                *out_ep_in = cur_in;
                return true;
            }
            if (!d)
                break;
            const usb_intf_desc_t *intf = (const usb_intf_desc_t *)d;
            in_vendor = intf->bInterfaceClass == USB_CLASS_VENDOR && intf->bAlternateSetting == 0 &&
                        (!deskjet || (intf->bInterfaceSubClass == 0xcc && intf->bInterfaceProtocol == 0));
            cur_intf = intf->bInterfaceNumber;
            cur_alt = intf->bAlternateSetting;
            cur_out = cur_in = 0;
        } else if (in_vendor && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)d;
            if ((ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK) == USB_BM_ATTRIBUTES_XFER_BULK) {
                if (ep->bEndpointAddress & USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK)
                    cur_in = ep->bEndpointAddress;
                else
                    cur_out = ep->bEndpointAddress;
            }
        }
    }
    return false;
}

static void log_interfaces(const usb_config_desc_t *cfg)
{
    int offset = 0;
    const usb_standard_desc_t *d = (const usb_standard_desc_t *)cfg;
    while ((d = usb_parse_next_descriptor(d, cfg->wTotalLength, &offset)) != NULL) {
        if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            const usb_intf_desc_t *i = (const usb_intf_desc_t *)d;
            ESP_LOGI(TAG, "  interface %d alt %d: class %02x/%02x/%02x", i->bInterfaceNumber, i->bAlternateSetting,
                     i->bInterfaceClass, i->bInterfaceSubClass, i->bInterfaceProtocol);
        } else if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)d;
            static const char *const types[] = {"control", "isoc", "bulk", "interrupt"};
            ESP_LOGI(TAG, "    endpoint 0x%02x %s, max packet %d", ep->bEndpointAddress,
                     types[ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK], ep->wMaxPacketSize & 0x7ff);
        }
    }
}

// The scanner function: a vendor-specific interface with a bulk IN and a
// bulk OUT endpoint (SANE's pixma backend uses interface 0 of the MG2500).
static bool find_scanner_interface(const usb_config_desc_t *cfg, bool brother, bool hp_escl)
{
    int offset = 0;
    const usb_standard_desc_t *d = (const usb_standard_desc_t *)cfg;
    bool cand = false, found = false;
    uint8_t intf = 0, in = 0, out = 0, intr = 0;
    uint16_t mps = 0, intr_mps = 0;
    for (;;) {
        d = usb_parse_next_descriptor(d, cfg->wTotalLength, &offset);
        if (!d || d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            if (cand && in && out && !found) {
                found = true;
                s_p.scan_intf = intf;
                s_p.scan_ep_in = in;
                s_p.scan_ep_out = out;
                s_p.scan_mps = mps;
                s_p.scan_ep_intr = intr;
                s_p.scan_intr_mps = intr_mps;
            }
            if (!d)
                break;
            const usb_intf_desc_t *i = (const usb_intf_desc_t *)d;
            cand = i->bInterfaceClass == USB_CLASS_VENDOR && i->bAlternateSetting == 0 &&
                   i->bInterfaceNumber != s_p.intf &&
                   (!hp_escl || (i->bInterfaceSubClass == 4 && i->bInterfaceProtocol == 1)) &&
                   (!brother || i->bInterfaceNumber == BROTHER_SCAN_INTERFACE);
            intf = i->bInterfaceNumber;
            in = out = intr = 0;
            mps = intr_mps = 0;
        } else if (cand && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)d;
            unsigned type = ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK;
            unsigned packet = ep->wMaxPacketSize & 0x7ff;
            if (type == USB_BM_ATTRIBUTES_XFER_INT &&
                (ep->bEndpointAddress & USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK) && packet >= 8 && packet <= 64) {
                intr = ep->bEndpointAddress;
                intr_mps = packet;
            }
            if (type != USB_BM_ATTRIBUTES_XFER_BULK)
                continue;
            if (ep->bEndpointAddress & USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK) {
                in = ep->bEndpointAddress;
                mps = ep->wMaxPacketSize & 0x7ff;
            } else {
                out = ep->bEndpointAddress;
            }
        }
    }
    return found && s_p.scan_mps > 0;
}

// Use the same GET_DEVICE_ID request at enumeration and after an HP RAM
// firmware load. The wire reply budget is independent of our cached ID size.
static esp_err_t read_printer_id(uint8_t data[PRN_ID_BUFFER_SIZE], size_t *actual)
{
    const uint8_t req = USB_BM_REQUEST_TYPE_DIR_IN | USB_BM_REQUEST_TYPE_TYPE_CLASS |
                        USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    return ctrl_request(req, PRN_REQ_GET_DEVICE_ID, s_p.config_index, (s_p.intf << 8) | s_p.alt,
                        PRN_ID_BUFFER_SIZE - 1, data, actual);
}

// Keep older USB identity matching tolerant outside the guarded HP path.
static bool decode_attach_id(const uint8_t *data, size_t got, usb_printer_info_t *info)
{
    if (printer_fw_coldboot_model(info->vid, info->pid))
        return printer_fw_decode_hp_device_id(data, got, info->device_id, sizeof(info->device_id));
    if (printer_fw_decode_device_id(data, got, info->device_id, sizeof(info->device_id))) return true;
    if (printer_fw_coldboot_model(info->vid, info->pid) || got <= 2) return false;
    size_t len = ((size_t)data[0] << 8) | data[1];
    if (len < 2 || len > got) len = got;
    len -= 2;
    if (len >= sizeof(info->device_id)) len = sizeof(info->device_id)-1;
    memcpy(info->device_id, data + 2, len);
    info->device_id[len] = 0;
    return true;
}

static void printer_intr_cb(usb_transfer_t *x);

static void open_device(uint8_t addr)
{
    if (s_p.dev) {
        usb_diag_event(UD_IGNORED, addr, 0);
        ESP_LOGW(TAG, "ignoring device %d: a printer is already attached", addr);
        return;
    }
    atomic_store(&s_p.closing, false);
    atomic_store(&s_p.in_stopped, false);
    usb_diag_event(UD_ATTACH, addr, 0);
    ESP_LOGI(TAG, "new USB device at address %d", addr);
    esp_err_t err = usb_host_device_open(s_p.client, addr, &s_p.dev);
    if (err != ESP_OK) {
        usb_diag_event(UD_OPEN_FAIL, addr, err);
        ESP_LOGW(TAG, "cannot open USB device %u: %s", addr, esp_err_to_name(err));
        s_p.dev = NULL;
        return;
    }
    const usb_device_desc_t *dd;
    const usb_config_desc_t *cfg;
    usb_device_info_t di;
    usb_host_get_device_descriptor(s_p.dev, &dd);
    usb_host_get_active_config_descriptor(s_p.dev, &cfg);
    usb_host_device_info(s_p.dev, &di);
    s_p.config_index = cfg->bConfigurationValue - 1;
    s_p.ep0_mps = dd->bMaxPacketSize0;
    if (s_p.ep0_mps != 8 && s_p.ep0_mps != 16 && s_p.ep0_mps != 32 && s_p.ep0_mps != 64) {
        usb_diag_event(UD_SETUP_FAIL, 0, ESP_ERR_INVALID_SIZE);
        usb_host_device_close(s_p.client, s_p.dev);
        s_p.dev = NULL;
        return;
    }

    usb_printer_info_t info = {.vid = dd->idVendor, .pid = dd->idProduct};
    usb_diag_event(UD_IDS, info.vid, info.pid);
    str_desc_ascii(di.str_desc_manufacturer, info.manufacturer, sizeof(info.manufacturer));
    str_desc_ascii(di.str_desc_product, info.product, sizeof(info.product));
    str_desc_ascii(di.str_desc_serial_num, info.serial, sizeof(info.serial));
    ESP_LOGI(TAG, "%04x:%04x \"%s\" \"%s\" serial \"%s\"", info.vid, info.pid, info.manufacturer, info.product,
             info.serial);

    log_interfaces(cfg);
    bool has_std = find_printer_interface(cfg, info.vid == CANON_VID,
                                          info.vid == CANON_VID && canon_capt_pid(info.pid));
    uint8_t ipp_intf = 0, ipp_alt = 0, ipp_out = 0, ipp_in = 0;
    bool has_ipp = find_ipp_usb_interface(cfg, &ipp_intf, &ipp_alt, &ipp_out, &ipp_in);
    uint8_t vin_intf = 0, vin_alt = 0, vin_out = 0, vin_in = 0;
    bool deskjet = info.vid == 0x03f0 && info.pid == 0x1853;
    bool has_vendor = !has_ipp && find_vendor_ipp_interface(cfg, deskjet, &vin_intf, &vin_alt, &vin_out, &vin_in);
    // A vendor IPP interface is only ever claimed for a driver that requires
    // IPP-over-USB: an unmatched device keeps its interfaces untouched.
    bool vendor_ok = false;
    if (!has_std && has_vendor) {
        const printer_driver_t *m = cloud_profile_driver(
            &info, printer_driver_match_usb(info.vid, info.pid, info.device_id, info.product));
        vendor_ok = m && m->usb_ipp;
    }
    if (!has_std && !has_ipp && !vendor_ok) {
        usb_diag_event(UD_NO_PRINT, 0, 0);
        ESP_LOGW(TAG, "not a printer (no printer-class interface with a bulk OUT endpoint), ignoring");
        usb_host_device_close(s_p.client, s_p.dev);
        s_p.dev = NULL;
        return;
    }

    err = usb_host_transfer_alloc(CTRL_XFER_SIZE, 0, &s_p.ctrl);
    for (int i = 0; i < OUT_XFER_COUNT && err == ESP_OK; i++)
        err = usb_host_transfer_alloc(OUT_XFER_SIZE, 0, &s_p.out[i]);
    if (err == ESP_OK)
        err = usb_host_transfer_alloc(IN_XFER_SIZE, 0, &s_p.in);
    if (err != ESP_OK) {
        usb_diag_event(UD_SETUP_FAIL, has_std ? s_p.intf : ipp_intf, err);
        ESP_LOGE(TAG, "transfer alloc failed: %s", esp_err_to_name(err));
        release_device();
        return;
    }
    s_p.ctrl->callback = ctrl_cb;

    static uint8_t idbuf[PRN_ID_BUFFER_SIZE];
    if (has_std) {
        err = usb_host_interface_claim(s_p.client, s_p.dev, s_p.intf, s_p.alt);
        if (err != ESP_OK) {
            usb_diag_event(UD_SETUP_FAIL, s_p.intf, err);
            ESP_LOGE(TAG, "setup failed: %s", esp_err_to_name(err));
            release_device();
            return;
        }
        s_p.claimed = true;
        if (s_p.alt != 0) {
            uint8_t sreq = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_STANDARD |
                           USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
            if (ctrl_request(sreq, USB_B_REQUEST_SET_INTERFACE, s_p.alt, s_p.intf, 0, NULL, NULL) != ESP_OK)
                ESP_LOGW(TAG, "SET_INTERFACE alt %d failed", s_p.alt);
        }
        size_t got = 0;
        esp_err_t id_err = read_printer_id(idbuf, &got);
        info.id_transport_failed = id_err == ESP_ERR_TIMEOUT || id_err == ESP_FAIL;
        if (id_err == ESP_OK && decode_attach_id(idbuf, got, &info)) {
            ESP_LOGI(TAG, "IEEE 1284 ID: %s", info.device_id);
        } else {
            ESP_LOGW(TAG, "GET_DEVICE_ID failed or returned a truncated/malformed ID");
        }
        const printer_driver_t *matched = cloud_profile_driver(
            &info, printer_driver_match_usb(info.vid, info.pid, info.device_id, info.product));
        // IPP-over-USB first on the standard 7/1/4 interface, then on a vendor
        // interface, but the latter only for a driver that requires IPP-over-USB.
        if (!has_ipp && !deskjet && matched && !strcmp(matched->id, "hp-deskjet-2700"))
            has_vendor = find_vendor_ipp_interface(cfg, true, &vin_intf, &vin_alt, &vin_out, &vin_in);
        bool use_vendor_ipp = !has_ipp && matched && matched->usb_ipp && has_vendor;
        if ((!matched || matched->usb_ipp) && (has_ipp || use_vendor_ipp)) {
            if (matched)
                ESP_LOGI(TAG, "driver %s requires IPP-over-USB %s (interface %d)", matched->id,
                         has_ipp ? "7/1/4" : "vendor", has_ipp ? ipp_intf : vin_intf);
            else
                ESP_LOGI(TAG, "no legacy driver for %04x:%04x; switching to IPP-over-USB 7/1/4 (interface %d)",
                         info.vid, info.pid, ipp_intf);
            usb_host_interface_release(s_p.client, s_p.dev, s_p.intf);
            s_p.claimed = false;
            s_p.intf = has_ipp ? ipp_intf : vin_intf;
            s_p.alt = has_ipp ? ipp_alt : vin_alt;
            s_p.protocol = 4;
            s_p.ep_out = has_ipp ? ipp_out : vin_out;
            s_p.ep_in = has_ipp ? ipp_in : vin_in;
            info.ipp_usb = true;
            info.ipp_usb_vendor = !has_ipp;
        }
    } else {
        s_p.intf = has_ipp ? ipp_intf : vin_intf;
        s_p.alt = has_ipp ? ipp_alt : vin_alt;
        s_p.protocol = 4;
        s_p.ep_out = has_ipp ? ipp_out : vin_out;
        s_p.ep_in = has_ipp ? ipp_in : vin_in;
        info.ipp_usb = true;
        info.ipp_usb_vendor = !has_ipp;
    }

    if (!s_p.claimed) {
        err = usb_host_interface_claim(s_p.client, s_p.dev, s_p.intf, s_p.alt);
        if (err != ESP_OK) {
            usb_diag_event(UD_SETUP_FAIL, s_p.intf, err);
            ESP_LOGE(TAG, "IPP-over-USB claim failed: %s", esp_err_to_name(err));
            release_device();
            return;
        }
        s_p.claimed = true;
        if (s_p.alt != 0) {
            uint8_t sreq = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_STANDARD |
                           USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
            if (ctrl_request(sreq, USB_B_REQUEST_SET_INTERFACE, s_p.alt, s_p.intf, 0, NULL, NULL) != ESP_OK)
                ESP_LOGW(TAG, "SET_INTERFACE alt %d failed", s_p.alt);
        }
        if (!info.device_id[0]) {
            size_t got = 0;
            if (read_printer_id(idbuf, &got) == ESP_OK &&
                decode_attach_id(idbuf, got, &info)) {
                ESP_LOGI(TAG, "IEEE 1284 ID: %s", info.device_id);
            } else {
                ESP_LOGW(TAG, "GET_DEVICE_ID failed or returned a truncated/malformed ID");
            }
        }
    }

    info.bidirectional = s_p.ep_in != 0;
    info.raw_stream = s_p.protocol == 1 || s_p.protocol == 2;
    ESP_LOGI(TAG, "printer interface %d alt %d proto %d, bulk OUT 0x%02x, bulk IN 0x%02x%s",
             s_p.intf, s_p.alt, s_p.protocol, s_p.ep_out, s_p.ep_in, info.ipp_usb ? " (IPP-over-USB)" : "");
    usb_diag_event(UD_PRINT_IF, s_p.intf, (s_p.ep_out << 8) | s_p.ep_in);
    s_p.scan_stuck = false;
    s_p.port_status_unsupported = false;
    s_p.soft_reset_unsupported = false;
    s_p.scan_brother = brother_scan_model(info.vid, info.pid);
    // DeskJet 2700 / 2722 has separate HTTP functions. Never run PIXMA on
    // an IPP endpoint or use the generic vendor scanner heuristic here.
    s_p.scan_hp_escl = deskjet && info.ipp_usb &&
                       printer_driver_match_usb(info.vid, info.pid, info.device_id, info.product) ==
                           printer_driver_find("hp-deskjet-2700");
    if ((s_p.scan_hp_escl || (s_p.protocol != 4 && (info.vid == CANON_VID || s_p.scan_brother))) &&
        find_scanner_interface(cfg, s_p.scan_brother, s_p.scan_hp_escl)) {
        err = usb_host_interface_claim(s_p.client, s_p.dev, s_p.scan_intf, 0);
        s_p.scan_claimed = err == ESP_OK;
        usb_diag_event(s_p.scan_claimed ? UD_SCAN_IF : UD_SCAN_CLAIM_FAIL, s_p.scan_intf,
                       s_p.scan_claimed ? (s_p.scan_ep_out << 8) | s_p.scan_ep_in : err);
        if (s_p.scan_claimed) {
            ESP_LOGI(TAG, "scanner interface %d, bulk OUT 0x%02x, bulk IN 0x%02x (max packet %d)", s_p.scan_intf,
                     s_p.scan_ep_out, s_p.scan_ep_in, s_p.scan_mps);
            if (!s_p.scan_brother) {
                usb_host_endpoint_clear(s_p.dev, s_p.scan_ep_out);
                usb_host_endpoint_clear(s_p.dev, s_p.scan_ep_in);
            }
        } else
            ESP_LOGW(TAG, "cannot claim scanner interface %d: %s", s_p.scan_intf, esp_err_to_name(err));
        if (s_p.scan_claimed && s_p.scan_ep_intr)
            ESP_LOGI(TAG, "scanner interrupt IN 0x%02x (max packet %u)", s_p.scan_ep_intr, s_p.scan_intr_mps);
    } else {
        usb_diag_event(UD_NO_SCAN, 0, 0);
        ESP_LOGI(TAG, "no scanner interface");
    }
    for (int i = 0; i < OUT_XFER_COUNT; i++) {
        s_p.out[i]->device_handle = s_p.dev;
        s_p.out[i]->bEndpointAddress = s_p.ep_out;
        s_p.out[i]->callback = out_cb;
        xQueueSend(s_p.out_free, &s_p.out[i], 0);
    }
    s_p.in->device_handle = s_p.dev;
    s_p.in->bEndpointAddress = s_p.ep_in;
    s_p.in->callback = in_cb;
    if (s_p.claimed && !info.ipp_usb && s_p.p_intr && s_p.p_intr_mps >= 1 && s_p.p_intr_mps <= 64 &&
        s_p.p_intr_sem) {
        if (usb_host_transfer_alloc(s_p.p_intr_mps, 0, &s_p.p_intr_xfer) == ESP_OK) {
            s_p.p_intr_xfer->device_handle = s_p.dev;
            s_p.p_intr_xfer->bEndpointAddress = s_p.p_intr;
            s_p.p_intr_xfer->callback = printer_intr_cb;
            s_p.p_intr_xfer->context = s_p.p_intr_sem;
            s_p.p_intr_xfer->num_bytes = s_p.p_intr_mps;
            s_p.p_intr_pending = false;
        } else {
            ESP_LOGW(TAG, "cannot alloc printer interrupt transfer (mps=%u)", (unsigned)s_p.p_intr_mps);
        }
    }

    uint8_t st;
    if (s_p.protocol != 4 && !printer_fw_needs_upload(info.vid, info.pid, info.device_id) &&
        usb_printer_port_status(&st) == ESP_OK)
        ESP_LOGI(TAG, "port status 0x%02x (%s%s%s)", st, (st & 0x20) ? "paper empty " : "",
                 (st & 0x10) ? "selected " : "", (st & 0x08) ? "no error" : "ERROR");

    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    bool changed = s_share_owned && s_p.connected &&
        (s_p.info.vid != info.vid || s_p.info.pid != info.pid ||
         strcmp(s_p.info.serial, info.serial) || strcmp(s_p.info.product, info.product));
    s_p.info = info;
    s_p.resp_len = 0;
    s_p.resp[0] = 0;
    xSemaphoreGive(s_p.lock);
    if (changed) {
        atomic_fetch_add(&s_p.generation, 1);
        if (s_p.conn_cb) s_p.conn_cb(false, NULL);
    }
    s_p.msg_len = 0;
    s_p.last_status[0] = 0;
    memset(&s_p.status, 0, sizeof(s_p.status));
    atomic_store(&s_p.in_stopped, false);
    s_scan_capable = s_p.scan_claimed;
    s_p.connected = true;
    s_p.port_status = 0x18;
    s_p.port_status_valid = false;
    s_p.usbip_rx_head = 0;
    s_p.usbip_rx_len = 0;
    in_submit();
    if (s_p.conn_cb)
        s_p.conn_cb(true, &info);
}

#endif // ONEPRINT_USB_SHARE_TEST

static void abort_endpoint(uint8_t ep)
{
    if (!ep || !s_p.dev)
        return;
    usb_host_endpoint_halt(s_p.dev, ep);
    usb_host_endpoint_flush(s_p.dev, ep);
    usb_host_endpoint_clear(s_p.dev, ep);
}

// Runs only in the local USB client task. Acknowledgement happens after
// callbacks have returned, including idle IN and scanner interrupt requests.
static bool share_release_device(void)
{
    if (!s_p.dev) return true;
    if (s_p.out_inflight) abort_endpoint(s_p.ep_out);
    if (s_p.in_inflight) abort_endpoint(s_p.ep_in);
    if (s_p.scan_intr_pending) {
        abort_endpoint(s_p.scan_ep_intr);
        if (xSemaphoreTake(s_p.scan_intr_sem, 0) == pdTRUE)
            s_p.scan_intr_pending = false;
    }
    if (s_p.p_intr_pending) {
        abort_endpoint(s_p.p_intr);
        if (xSemaphoreTake(s_p.p_intr_sem, 0) == pdTRUE)
            s_p.p_intr_pending = false;
    }
    if (s_p.scan_wait.ep) {
        abort_endpoint(s_p.scan_wait.ep);
        SemaphoreHandle_t sem = (s_p.scan_wait.ep & 0x80) ? s_p.scan_in_sem : s_p.scan_out_sem;
        if (xSemaphoreTake(sem, 0) == pdTRUE) scan_wait_complete(&s_p.scan_wait);
    }
    if (s_p.out_inflight || s_p.in_inflight || s_p.ctrl_inflight ||
        s_p.scan_intr_pending || s_p.p_intr_pending || s_p.scan_wait.ep ||
        xSemaphoreTake(s_p.ctrl_mutex, 0) != pdTRUE) return false;
    bool ok = true;
    if (s_p.scan_claimed) {
        ok = usb_host_interface_release(s_p.client, s_p.dev, s_p.scan_intf) == ESP_OK;
        if (ok) s_p.scan_claimed = false;
    }
    if (ok && s_p.claimed) {
        ok = usb_host_interface_release(s_p.client, s_p.dev, s_p.intf) == ESP_OK;
        if (ok) s_p.claimed = false;
    }
    if (ok) {
        ok = usb_host_device_close(s_p.client, s_p.dev) == ESP_OK;
        if (ok) {
            s_p.dev = NULL;
            release_device();
        }
    }
    xSemaphoreGive(s_p.ctrl_mutex);
    return ok;
}

static void share_poll(void)
{
    if (!s_share_owned) return;
    if (!s_share_suspended) {
        if (!share_release_device()) return;
        atomic_store(&s_share_suspended, true);
        ESP_LOGI(TAG, "USB interfaces handed to USB/IP");
    }
    if (s_share_requested) return;
    if (!s_share_restore_at) s_share_restore_at = xTaskGetTickCount();
    // The USB/IP session frees its URBs and DMA after it has been asked to
    // stop. Reopening immediately can return ESP_ERR_NO_MEM for every attempt;
    // give the cleanup a short grace before restoring the local driver.
    if (xTaskGetTickCount() - s_share_restore_at < pdMS_TO_TICKS(2000)) return;
    uint8_t addresses[8];
    int count = 0;
    s_p.pending_addr = 0;
    s_p.gone = false;
    if (usb_host_device_addr_list_fill(sizeof(addresses), addresses, &count) == ESP_OK)
        for (int i = 0; i < count && !s_p.dev; ++i) open_device(addresses[i]);
    if (!s_p.dev && s_p.connected &&
        xTaskGetTickCount() - s_share_restore_at < pdMS_TO_TICKS(5000)) return;
    if (!s_p.dev && s_p.connected) {
        s_p.connected = false;
        atomic_fetch_add(&s_p.generation, 1);
        if (s_p.conn_cb) s_p.conn_cb(false, NULL);
    }
    s_share_suspended = false;
    s_share_owned = false;
    usb_job_gate_give(&s_jobs);
    ESP_LOGI(TAG, "USB returned to local print/scan queue");
}

bool usb_printer_share_active(void) { return atomic_load(&s_share_owned); }

static atomic_bool s_local_want;

void usb_printer_local_want(bool on) { atomic_store(&s_local_want, on); }

bool usb_printer_wait_connected(uint32_t ms)
{
    TickType_t start = xTaskGetTickCount(), budget = pdMS_TO_TICKS(ms);
    while (!usb_printer_connected()) {
        if (xTaskGetTickCount() - start >= budget) return false;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return true;
}

bool usb_printer_local_waiting(void)
{
    unsigned waiting = usb_job_gate_waiting(&s_jobs);
    // A USB/IP import also waits in this FIFO. Do not mistake that one
    // remote request for local print/scan work that should reclaim USB.
    if (waiting && atomic_load(&s_import_waiting)) --waiting;
    return waiting != 0 || atomic_load(&s_local_want);
}

bool usb_printer_share_begin(usb_job_stop_fn stop, void *ctx)
{
    if (!s_p.lock) return false;
    // This caller is USB/IP, not local print/scan. usb_printer_local_waiting()
    // subtracts it so an idle exported session cannot hand back for its own
    // pending import.
    atomic_store(&s_import_waiting, true);
    bool taken = usb_job_gate_take(&s_jobs, USB_JOB_WAIT_MS, stop, ctx);
    atomic_store(&s_import_waiting, false);
    if (!taken) return false;
    s_share_restore_at = 0;
    s_share_suspended = false;
    s_share_requested = true;
    s_share_owned = true;
    TickType_t start = xTaskGetTickCount();
    while (!s_share_suspended) {
        if ((stop && stop(ctx)) || xTaskGetTickCount() - start >= pdMS_TO_TICKS(5000)) {
            usb_printer_share_end();
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

void usb_printer_share_end(void) { atomic_store(&s_share_requested, false); }

void usb_printer_share_detached(void)
{
    atomic_fetch_add(&s_p.generation, 1);
    s_p.connected = false;
    if (s_p.conn_cb) s_p.conn_cb(false, NULL);
}


#ifndef ONEPRINT_USB_SHARE_TEST
static void client_event_cb(const usb_host_client_event_msg_t *msg, void *arg)
{
    if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV)
        s_p.pending_addr = msg->new_dev.address;
    else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE && msg->dev_gone.dev_hdl == s_p.dev) {
        s_p.gone = true;
        atomic_fetch_add(&s_p.generation, 1);
    }
}

static void client_task(void *arg)
{
    bool teardown = false;
    while (1) {
        usb_host_client_handle_events(s_p.client, pdMS_TO_TICKS(50));
        bool sharing = s_share_owned;
        share_poll();
        if (s_share_owned) continue;
        if (sharing) { teardown = false; s_p.cancel = false; }
        // Both events can arrive in one pump. Don't drop the new address
        // while the old device is marked gone but still owns its handle.
        if (s_p.pending_addr && !teardown && !s_p.gone) {
            uint8_t addr = s_p.pending_addr;
            s_p.pending_addr = 0;
            open_device(addr);
        }
        if (s_p.connected && !s_p.gone && !atomic_load(&s_p.in_inflight) && !s_p.scan_active &&
            !atomic_load(&s_p.bin_rx_active) && !is_capt_printer(&s_p.info) &&
            xTaskGetTickCount() - s_p.in_last >= pdMS_TO_TICKS(s_p.job_active ? IN_POLL_JOB_MS : IN_POLL_IDLE_MS))
            in_submit();
        if (s_p.gone && !teardown) {
            usb_diag_event(UD_DETACH, 0, 0);
            ESP_LOGW(TAG, "printer disconnected");
            teardown = true;
            xSemaphoreTake(s_p.lock, portMAX_DELAY);
            s_p.connected = false;
            s_p.cancel = true;
            xSemaphoreGive(s_p.lock);
            if (s_p.conn_cb)
                s_p.conn_cb(false, NULL);
        }
        // free everything once the job and all transfers are finished
        if (teardown && !s_p.job_active) {
            if (atomic_load(&s_p.out_inflight) > 0)
                abort_endpoint(s_p.ep_out);
            if (atomic_load(&s_p.in_inflight))
                abort_endpoint(s_p.ep_in);
            if (s_p.scan_intr_pending) {
                if (xSemaphoreTake(s_p.scan_intr_sem, 0) == pdTRUE)
                    s_p.scan_intr_pending = false;
                // DEV_GONE flushes this endpoint; keep pumping callbacks.
            }
            if (s_p.p_intr_pending) {
                if (xSemaphoreTake(s_p.p_intr_sem, 0) == pdTRUE)
                    s_p.p_intr_pending = false;
            }
            if (s_p.scan_wait.ep) {
                SemaphoreHandle_t sem = (s_p.scan_wait.ep & 0x80) ? s_p.scan_in_sem : s_p.scan_out_sem;
                if (xSemaphoreTake(sem, 0) == pdTRUE)
                    scan_wait_complete(&s_p.scan_wait);
            }
            if (!s_p.scan_wait.ep && !s_p.scan_intr_pending && !s_p.p_intr_pending &&
                atomic_load(&s_p.out_inflight) == 0 &&
                !atomic_load(&s_p.in_inflight) &&
                !atomic_load(&s_p.ctrl_inflight) &&
                xSemaphoreTake(s_p.ctrl_mutex, 0) == pdTRUE) {
                release_device();
                xSemaphoreGive(s_p.ctrl_mutex);
                s_p.gone = false;
                s_p.cancel = false;
                teardown = false;
                ESP_LOGI(TAG, "printer resources released");
            }
        }
    }
}

static void lib_task(void *arg)
{
    while (1) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS)
            usb_host_device_free_all();
    }
}

// ---------------------------------------------------------------------------
// public API

esp_err_t usb_printer_start(usb_printer_conn_cb_t cb)
{
    s_p.conn_cb = cb;
#ifdef PRINTSERVER_USBIP_IMPORT
#if defined(USBIP_IMPORT_HOST)
    // The network stack is not up yet at this point; importing here would
    // create a socket too early and crash. Try again once Wi-Fi/lwIP is up.
    xTaskCreate(usbip_import_task, "usbip_import", 8192, NULL, 4, NULL);
    return ESP_OK;
#endif
#endif
    s_p.lock = xSemaphoreCreateMutex();
    s_p.ctrl_mutex = xSemaphoreCreateMutex();
    s_p.ctrl_sem = xSemaphoreCreateBinary();
    s_p.out_free = xQueueCreate(OUT_XFER_COUNT, sizeof(usb_transfer_t *));
    s_p.scan_out_sem = xSemaphoreCreateBinary();
    s_p.scan_in_sem = xSemaphoreCreateBinary();
    s_p.scan_intr_sem = xSemaphoreCreateBinary();
    s_p.p_intr_sem = xSemaphoreCreateBinary();
    s_p.bin_rx_sem = xSemaphoreCreateBinary();
    if (!s_p.lock || !s_p.ctrl_mutex || !s_p.ctrl_sem || !s_p.out_free ||
        !s_p.scan_out_sem || !s_p.scan_in_sem || !s_p.scan_intr_sem || !s_p.p_intr_sem || !s_p.bin_rx_sem)
        return ESP_ERR_NO_MEM;

    const usb_host_config_t host_cfg = {.skip_phy_setup = false, .intr_flags = ESP_INTR_FLAG_LEVEL1};
    ESP_RETURN_ON_ERROR(usb_host_install(&host_cfg), TAG, "usb_host_install");
    if (xTaskCreate(lib_task, "usb_lib", 4096, NULL, 6, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;

    const usb_host_client_config_t client_cfg = {
        .is_synchronous = false,
        .max_num_event_msg = 5,
        .async = {.client_event_callback = client_event_cb, .callback_arg = NULL},
    };
    ESP_RETURN_ON_ERROR(usb_host_client_register(&client_cfg, &s_p.client), TAG, "client register");
    usb_diag_event(UD_HOST, 0, 0);
    if (xTaskCreate(client_task, "usb_client", 6144, NULL, 5, &s_p.client_task) != pdPASS)
        return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "USB host started, waiting for a printer");
    return ESP_OK;
}

bool usb_printer_connected(void)
{
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import)
        return true;
#endif
    return s_p.connected && !s_p.gone;
}

bool usb_printer_job_active(void)
{
    return s_p.job_active || s_share_owned;
}

bool usb_printer_get_status(usb_printer_status_t *out)
{
    if (!usb_printer_connected())
        return false;
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import) {
        if (out)
            memset(out, 0, sizeof *out);
        return false;  // the imported backend has no back-channel status yet
    }
#endif
    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    *out = s_p.status;
    xSemaphoreGive(s_p.lock);
    return out->valid;
}

uint32_t usb_printer_generation(void)
{
    return atomic_load(&s_p.generation);
}

#ifdef PRINTSERVER_QEMU_G3810
static _Atomic(qemu_g3810_usb_t) s_g3810 = QEMU_G3810_IVEC;

void usb_printer_qemu_g3810_set(qemu_g3810_usb_t state)
{
    if (atomic_exchange(&s_g3810, state) != state)
        atomic_fetch_add(&s_p.generation, 1);
}
#endif

#ifdef PRINTSERVER_QEMU_CLOUD_TEST
static _Atomic(qemu_cups_usb_t) s_qemu_cups;
void usb_printer_qemu_cups_fixture(qemu_cups_usb_t mode)
{
    if(atomic_exchange(&s_qemu_cups,mode)!=mode)atomic_fetch_add(&s_p.generation,1);
}
bool usb_printer_qemu_cups_mismatch(void)
{
    return atomic_load(&s_qemu_cups)==QEMU_CUPS_MISMATCH;
}
#endif

bool usb_printer_get_info(usb_printer_info_t *out)
{
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import)
        return usbip_printer_info(out);
#endif
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
    qemu_cups_usb_t mode=atomic_load(&s_qemu_cups);
    if(mode!=QEMU_CUPS_SAMSUNG) {
        *out=(usb_printer_info_t){.vid=CANON_VID,.pid=0x183b,.product="Canon G3810",
            .device_id="MFG:Canon;MDL:G3010 series;SN:fixture-private-serial;",.bidirectional=true,.raw_stream=true};
        if(mode==QEMU_CUPS_MISMATCH)strcat(out->device_id,"CMD:IVEC;");
        return true;
    }
    // A synthetic ambiguous model: the built-in matcher must choose generic SPL2.
    static const usb_printer_info_t fixture = {
        .vid = 0x04e8, .pid = 0x3297, .product = "Samsung Test Fixture",
        .serial = "fixture-private-serial",
        .device_id = "MFG:Samsung;MDL:ML-191x Test Fixture;CMD:SPL;SN:fixture-private-serial;",
    };
    *out = fixture;
    return true;
#elif defined(PRINTSERVER_QEMU_G3810)
    // Observed PID; IEEE 1284 and product strings are synthetic.
    const qemu_g3810_usb_t state = atomic_load(&s_g3810);
    if (state == QEMU_G3810_UNPLUGGED)
        return false;
    *out = (usb_printer_info_t){.vid = CANON_VID, .pid = 0x183b,
        .product = "Canon G3810", .serial = "fixture-private-serial",
        .device_id = "MFG:Canon;MDL:G3010 series;CMD:IVEC;SN:fixture-private-serial;", .bidirectional = true};
    if (state == QEMU_G3810_CONFLICT)
        strcpy(out->device_id, "MFG:Canon;MDL:G3010 series;CMD:PCL;SN:fixture-private-serial;");
    return true;
#endif
    if (!usb_printer_connected())
        return false;
    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    bool present = usb_printer_connected();
    if (present)
        *out = s_p.info;
    xSemaphoreGive(s_p.lock);
    return present;
}

bool usb_printer_maintenance_begin(void)
{
    return usb_job_gate_take(&s_jobs, 0, NULL, NULL);
}

void usb_printer_maintenance_end(void)
{
    usb_job_gate_give(&s_jobs);
}

typedef struct { usb_job_stop_fn stop; void *ctx; unsigned generation; } claim_t;

static bool abandoned(void *ctx)
{
    const claim_t *c = ctx;
    // Do not abandon a queued local job just because USB/IP currently owns the
    // device. The ticket must stay in the FIFO so the handback can hand the
    // gate directly to it; claim_device accepts the new generation after the
    // local device is re-enumerated. Only a stuck scan, an explicit stop, or
    // the caller's own deadline may remove the ticket.
    (void)c->generation;
    return s_p.scan_stuck || (c->stop && c->stop(c->ctx));
}

// Admit only while the original device remains attached. A reconnect must
// not redirect queued data to a different device (even the same model).
static bool claim_device(uint32_t wait_ms, usb_job_stop_fn stop, void *ctx)
{
    if (!s_p.lock) return false;
    claim_t claim = {stop, ctx, atomic_load(&s_p.generation)};
    // Claim the FIFO before waiting for the USB driver to come back. This is
    // what lets a queued local 9100/631/scan job reserve its turn while USB/IP
    // owns the device: the USB/IP handback closes its session, then the gate is
    // handed directly to this already-queued local ticket. Without the early
    // claim Windows can re-import and steal the device in the gap.
    if (!usb_job_gate_take(&s_jobs, wait_ms, abandoned, &claim)) return false;
    const TickType_t start = xTaskGetTickCount(), budget = pdMS_TO_TICKS(wait_ms);
    bool canceled = stop && stop(ctx);
    bool ready = false;
    while (!canceled && !ready) {
        xSemaphoreTake(s_p.lock, portMAX_DELAY);
        // Re-enumeration after a handback changes the generation; accept the
        // new device once it is actually connected instead of failing the job.
        ready = usb_printer_connected() && !s_p.scan_stuck;
        if (ready) claim.generation = atomic_load(&s_p.generation);
        xSemaphoreGive(s_p.lock);
        if (ready) break;
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= budget) break;
        vTaskDelay(pdMS_TO_TICKS(50));
        canceled = stop && stop(ctx);
    }
    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    bool ok = !canceled && ready;
    if (ok) {
        s_p.cancel = false;
        s_p.job_active = true;
    }
    xSemaphoreGive(s_p.lock);
    if (!ok) usb_job_gate_give(&s_jobs);
    return ok;
}

static void release_claim(void)
{
    s_p.firmware_job = false;
    s_p.job_active = false;
    usb_job_gate_give(&s_jobs);
}

static esp_err_t claim_print_device(bool firmware, uint32_t wait_ms, usb_job_stop_fn stop, void *ctx)
{
    const TickType_t start = xTaskGetTickCount(), budget = pdMS_TO_TICKS(wait_ms);
    for (;;) {
        if (stop && stop(ctx)) return ESP_ERR_TIMEOUT;
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (budget && elapsed >= budget) return ESP_ERR_TIMEOUT;

        // Queue during USB/IP handback, but leave a connected cold printer
        // available to the firmware loader, which takes the same FIFO gate.
        if (firmware || !usb_printer_connected() || printer_fw_ready_for_jobs()) {
            uint32_t remaining = (uint32_t)pdTICKS_TO_MS(budget ? budget - elapsed : 0);
            if (!claim_device(remaining, stop, ctx)) return ESP_ERR_INVALID_STATE;
            // The printer may have re-enumerated while we were queued.
            if (firmware || printer_fw_ready_for_jobs()) return ESP_OK;
            release_claim();
        }
        elapsed = xTaskGetTickCount() - start;
        if (elapsed >= budget) return ESP_ERR_TIMEOUT;
        TickType_t poll = pdMS_TO_TICKS(50);
        vTaskDelay(budget - elapsed < poll ? budget - elapsed : poll);
    }
}

static esp_err_t begin_print(bool raw, bool firmware, uint32_t stall_ms, uint32_t wait_ms,
                             usb_job_stop_fn stop, void *ctx)
{
    if (!s_p.lock) return ESP_ERR_INVALID_STATE;
    esp_err_t claim_err = claim_print_device(firmware, wait_ms, stop, ctx);
    if (claim_err != ESP_OK) return claim_err;
    // IEEE 1284.4 and IPP-over-USB do not carry a bare printer byte stream.
    if (raw && s_p.protocol != 1 && s_p.protocol != 2) {
        release_claim();
        return ESP_ERR_NOT_SUPPORTED;
    }
    // transfers cancelled by a previous job may still be returning
    for (int i = 0; i < 100 && uxQueueMessagesWaiting(s_p.out_free) < OUT_XFER_COUNT; i++)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (uxQueueMessagesWaiting(s_p.out_free) < OUT_XFER_COUNT) {
        release_claim();
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&job_out_bytes,0);
    s_p.stall_limit = pdMS_TO_TICKS(stall_ms);
    s_p.firmware_job = firmware;
    s_p.out_status = USB_TRANSFER_STATUS_COMPLETED;
    s_p.fill = NULL;
    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    s_p.resp_len = 0;
    s_p.resp[0] = 0;
    s_p.bin_rx_head = 0;
    s_p.bin_rx_len = 0;
    xSemaphoreGive(s_p.lock);
    atomic_store(&s_p.bin_rx_active, false);
    return ESP_OK;
}

esp_err_t usb_printer_job_begin(void)
{
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import)
        return ESP_OK;
#endif
    return begin_print(false, false, 0, 0, NULL, NULL);
}

esp_err_t usb_printer_job_begin_wait(usb_job_stop_fn stop, void *ctx)
{
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import)
        return ESP_OK;
#endif
    return begin_print(false, false, 0, USB_JOB_WAIT_MS, stop, ctx);
}

esp_err_t usb_printer_firmware_begin(uint32_t stall_ms)
{
    return begin_print(true, true, stall_ms, USB_JOB_WAIT_MS, NULL, NULL);
}

esp_err_t usb_printer_raw_job_begin_wait(uint32_t stall_ms)
{
    return usb_printer_raw_job_begin_interruptible(stall_ms, NULL, NULL);
}

esp_err_t usb_printer_raw_job_begin_interruptible(uint32_t stall_ms, usb_job_stop_fn stop, void *ctx)
{
    return begin_print(true, false, stall_ms, USB_JOB_WAIT_MS, stop, ctx);
}

static esp_err_t job_check(void)
{
    if (s_p.gone || !s_p.connected)
        return ESP_ERR_INVALID_STATE;
    if (s_p.cancel)
        return ESP_ERR_INVALID_STATE;
    if (s_p.out_status != USB_TRANSFER_STATUS_COMPLETED)
        return ESP_FAIL;
    return ESP_OK;
}

bool usb_printer_job_ready(void)
{
    return job_check() == ESP_OK;
}

bool usb_printer_raw_capt(void)
{
    return s_p.protocol == 2 && s_p.ep_in && s_p.in && is_capt_printer(&s_p.info);
}

bool usb_printer_raw_hp_bidi(void)
{
    // P1108 shares this USB ID with the P1102. No guessing for other HP families.
    return s_p.info.vid == 0x03f0 && s_p.info.pid == 0x002a && s_p.protocol == 2 &&
           s_p.ep_in && s_p.in && !atomic_load(&s_p.in_stopped);
}

static void log_stall(TickType_t since)
{
    uint32_t secs = (xTaskGetTickCount() - since) / configTICK_RATE_HZ;
    uint8_t st = 0;
    if (!s_p.firmware_job && usb_printer_port_status(&st) == ESP_OK)
        ESP_LOGW(TAG, "printer not accepting data for %lus, port status 0x%02x%s", (unsigned long)secs, st,
                 (st & 0x20) ? " (PAPER EMPTY?)" : "");
    else
        ESP_LOGW(TAG, "printer not accepting data for %lus", (unsigned long)secs);
}

// Waits for a free OUT transfer. The printer NAKs while its buffer is full,
// which can last as long as it takes to print (or until paper is loaded).
static esp_err_t get_fill_buffer(void)
{
    TickType_t since = xTaskGetTickCount(), last_log = since;
    while (!s_p.fill) {
        ESP_RETURN_ON_ERROR(job_check(), TAG, "job aborted");
        if (xQueueReceive(s_p.out_free, &s_p.fill, pdMS_TO_TICKS(200)) == pdTRUE) {
            s_p.fill->num_bytes = 0;
            break;
        }
        if (s_p.stall_limit && xTaskGetTickCount() - since >= s_p.stall_limit)
            return ESP_ERR_TIMEOUT;
        if (xTaskGetTickCount() - last_log > pdMS_TO_TICKS(15000)) {
            last_log = xTaskGetTickCount();
            log_stall(since);
        }
    }
    return ESP_OK;
}

static esp_err_t submit_fill(void)
{
    ESP_RETURN_ON_ERROR(job_check(), TAG, "job aborted");
    usb_transfer_t *x = s_p.fill;
    s_p.fill = NULL;
    if (x->num_bytes == 0) {
        xQueueSend(s_p.out_free, &x, 0);
        return ESP_OK;
    }
    atomic_fetch_add(&s_p.out_inflight, 1);
    esp_err_t err = usb_host_transfer_submit(x);
    if (err != ESP_OK) {
        atomic_fetch_sub(&s_p.out_inflight, 1);
        xQueueSend(s_p.out_free, &x, 0);
    }
    return err;
}

// A stalled bulk OUT rejects the transaction it stalled on, so the accepted
// prefix is exactly usb_printer_fw_bytes() and the caller may resume there.
// Print data is never recovered this way: replaying it duplicates page content.
bool usb_printer_out_recoverable(void)
{
    if (!s_p.firmware_job || s_p.gone || !s_p.connected || s_p.cancel)
        return false;
    int status = atomic_load(&s_p.out_status);
    return status != USB_TRANSFER_STATUS_COMPLETED &&
           status != USB_TRANSFER_STATUS_NO_DEVICE &&
           status != USB_TRANSFER_STATUS_CANCELED;
}

esp_err_t usb_printer_recover_out_stall(void)
{
    if (!usb_printer_out_recoverable())
        return ESP_ERR_INVALID_STATE;
    // Every submitted transfer must finish first, otherwise the accepted count
    // is not final and the resume offset could resend bytes.
    for (int i = 0; i < 200 && atomic_load(&s_p.out_inflight) > 0; i++)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (atomic_load(&s_p.out_inflight) > 0 || s_p.gone || !s_p.connected || s_p.cancel)
        return ESP_ERR_INVALID_STATE;
    // Bytes still in the fill buffer were never submitted; dropping them keeps
    // the resume offset equal to what the printer actually accepted.
    if (s_p.fill)
        s_p.fill->num_bytes = 0;
    if (s_p.dev)
        (void)usb_host_endpoint_clear(s_p.dev, s_p.ep_out);
    atomic_store(&s_p.out_status, USB_TRANSFER_STATUS_COMPLETED);
    return ESP_OK;
}

esp_err_t usb_printer_write(const uint8_t *data, size_t len)
{
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import)
        return usbip_printer_write(data, len) < 0 ? ESP_FAIL : ESP_OK;
#endif
    while (len > 0) {
        ESP_RETURN_ON_ERROR(job_check(), TAG, "job aborted");
        ESP_RETURN_ON_ERROR(get_fill_buffer(), TAG, "no buffer");
        size_t room = OUT_XFER_SIZE - s_p.fill->num_bytes;
        size_t n = len < room ? len : room;
        memcpy(s_p.fill->data_buffer + s_p.fill->num_bytes, data, n);
        s_p.fill->num_bytes += n;
        data += n;
        len -= n;
        if (s_p.fill->num_bytes == OUT_XFER_SIZE)
            ESP_RETURN_ON_ERROR(submit_fill(), TAG, "submit");
    }
    return ESP_OK;
}

esp_err_t usb_printer_flush(void)
{
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import)
        return ESP_OK;
#endif
    if (s_p.fill)
        ESP_RETURN_ON_ERROR(submit_fill(), TAG, "submit");
    TickType_t since = xTaskGetTickCount(), last_log = since;
    while (uxQueueMessagesWaiting(s_p.out_free) < OUT_XFER_COUNT) {
        ESP_RETURN_ON_ERROR(job_check(), TAG, "job aborted");
        vTaskDelay(pdMS_TO_TICKS(10));
        if (s_p.stall_limit && xTaskGetTickCount() - since >= s_p.stall_limit)
            return ESP_ERR_TIMEOUT;
        if (xTaskGetTickCount() - last_log > pdMS_TO_TICKS(15000)) {
            last_log = xTaskGetTickCount();
            log_stall(since);
        }
    }
    return job_check();
}

esp_err_t usb_printer_wait_response(const char *needle, uint32_t timeout_ms)
{
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import) {
        char acc[96] = {0};
        TickType_t start = xTaskGetTickCount();
        while (xTaskGetTickCount() - start < pdMS_TO_TICKS(timeout_ms)) {
            uint8_t buf[32];
            int n = usbip_printer_read(buf, sizeof buf, 50);
            if (n > 0) {
                size_t used = strlen(acc);
                size_t copy = (size_t)n < sizeof(acc) - 1 - used ? (size_t)n : sizeof(acc) - 1 - used;
                memcpy(acc + used, buf, copy);
                acc[used + copy] = 0;
                if (strstr(acc, needle))
                    return ESP_OK;
            }
        }
        return ESP_ERR_TIMEOUT;
    }
#endif
    if (!s_p.ep_in)
        return ESP_ERR_NOT_SUPPORTED;   // unidirectional printer: nothing to wait for
    TickType_t start = xTaskGetTickCount();
    do {
        xSemaphoreTake(s_p.lock, portMAX_DELAY);
        bool found = strstr(s_p.resp, needle) != NULL;
        xSemaphoreGive(s_p.lock);
        if (found)
            return ESP_OK;
        ESP_RETURN_ON_ERROR(job_check(), TAG, "job aborted");
        vTaskDelay(pdMS_TO_TICKS(50));
    } while (xTaskGetTickCount() - start < pdMS_TO_TICKS(timeout_ms));
    return ESP_ERR_TIMEOUT;
}

int usb_printer_read(uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import)
        return usbip_printer_read(buf, cap, timeout_ms);
#endif
    if (!buf || !cap)
        return 0;
    if (!s_p.ep_in || atomic_load(&s_p.in_stopped) || !s_p.in)
        return -1;
    if (job_check() != ESP_OK)
        return -1;
    if (usb_printer_flush() != ESP_OK)
        return -1;

    size_t queued = bin_rx_pop(buf, cap);
    if (queued > 0)
        return (int)queued;

    atomic_store(&s_p.bin_rx_active, true);
    for (int i = 0; i < 5 && atomic_load(&s_p.in_inflight); i++)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (atomic_load(&s_p.in_inflight) && !s_p.gone) {
        abort_endpoint(s_p.ep_in);
        for (int i = 0; i < 5 && atomic_load(&s_p.in_inflight); i++)
            vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (atomic_load(&s_p.in_inflight))
        return -1;

    queued = bin_rx_pop(buf, cap);
    if (queued > 0)
        return (int)queued;

    TickType_t start = xTaskGetTickCount();
    TickType_t budget = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        if (job_check() != ESP_OK || atomic_load(&s_p.in_stopped))
            return -1;
        bool retried = false;
        while (atomic_exchange(&s_p.in_inflight, true)) {
            if (retried) {
                ESP_LOGW(TAG, "IN transfer still in flight, cannot read");
                return -1;
            }
            retried = true;
            abort_endpoint(s_p.ep_in);
            if (xSemaphoreTake(s_p.bin_rx_sem, pdMS_TO_TICKS(50)) != pdTRUE &&
                atomic_load(&s_p.in_inflight)) {
                ESP_LOGW(TAG, "IN transfer stuck in flight");
                return -1;
            }
            if (job_check() != ESP_OK || atomic_load(&s_p.in_stopped))
                return -1;
        }
        xSemaphoreTake(s_p.bin_rx_sem, 0);
        s_p.in->num_bytes = IN_XFER_SIZE;
        if (usb_host_transfer_submit(s_p.in) != ESP_OK) {
            atomic_store(&s_p.in_inflight, false);
            return -1;
        }
        bool got_cb = false;
        while (xTaskGetTickCount() - start < budget) {
            if (xSemaphoreTake(s_p.bin_rx_sem, pdMS_TO_TICKS(50)) == pdTRUE) {
                got_cb = true;
                break;
            }
            if (job_check() != ESP_OK || s_p.in_stopped) {
                if (atomic_load(&s_p.in_inflight) && !s_p.gone) {
                    abort_endpoint(s_p.ep_in);
                    for (int i = 0; i < 5 && atomic_load(&s_p.in_inflight); i++)
                        vTaskDelay(pdMS_TO_TICKS(10));
                }
                return -1;
            }
        }
        if (!got_cb) {
            if (atomic_load(&s_p.in_inflight) && !s_p.gone) {
                abort_endpoint(s_p.ep_in);
                for (int i = 0; i < 5 && atomic_load(&s_p.in_inflight); i++)
                    vTaskDelay(pdMS_TO_TICKS(10));
            }
            queued = bin_rx_pop(buf, cap);
            if (queued > 0)
                return (int)queued;
            return (job_check() != ESP_OK || s_p.in_stopped) ? -1 : 0;
        }
        queued = bin_rx_pop(buf, cap);
        if (queued > 0)
            return (int)queued;
        if (job_check() != ESP_OK || s_p.in_stopped)
            return -1;
        if (xTaskGetTickCount() - start >= budget)
            return 0;
        vTaskDelay(pdMS_TO_TICKS(10)); // ZLP from printer: wait briefly before re-polling
    }
}

void usb_printer_job_end(bool reset)
{
    usb_printer_job_end_with_hook(reset, NULL);
}

void usb_printer_job_end_with_hook(bool reset, void (*before_release)(void))
{
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import)
        return;
#endif
    // the job's last bytes (end of page, end of job) are still in the
    // transfer being filled unless the driver synced at the end: send them.
    // Not after a cancel or a failed transfer (job_check stops the flush).
    if (s_p.fill && s_p.fill->num_bytes && job_check() == ESP_OK && usb_printer_flush() != ESP_OK)
        ESP_LOGW(TAG, "the end of the job did not reach the printer");
    if (s_p.fill) {
        usb_transfer_t *x = s_p.fill;
        s_p.fill = NULL;
        xQueueSend(s_p.out_free, &x, 0);
    }
    if (atomic_load(&s_p.bin_rx_active)) {
        if (atomic_load(&s_p.in_inflight) && !s_p.gone) {
            abort_endpoint(s_p.ep_in);
            for (int i = 0; i < 5 && atomic_load(&s_p.in_inflight); i++)
                vTaskDelay(pdMS_TO_TICKS(10));
        }
        atomic_store(&s_p.bin_rx_active, false);
    }
    // transfers still in flight after a cancel are reaped by abort_endpoint
    if (s_p.cancel && atomic_load(&s_p.out_inflight) > 0 && !s_p.gone)
        abort_endpoint(s_p.ep_out);
    // Keep ownership until after a failed IPP/test job resets the printer.
    if (reset && s_p.protocol != 4 && usb_printer_connected())
        usb_printer_soft_reset();
    if (before_release) before_release();
    release_claim();
}

void usb_printer_cancel(void)
{
    if (!s_p.job_active)
        return;
    ESP_LOGW(TAG, "cancelling job");
    s_p.cancel = true;
}

esp_err_t usb_printer_soft_reset(void)
{
    if (s_p.protocol == 4 || s_p.soft_reset_unsupported)
        return ESP_ERR_NOT_SUPPORTED;
    uint8_t req = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    esp_err_t err = ctrl_request(req, PRN_REQ_SOFT_RESET, 0, s_p.intf, 0, NULL, NULL);
    // ctrl_request returns ESP_FAIL only for a completed transfer with a
    // non-completed device status (e.g. STALL). Do not dereference s_p.ctrl
    // here without ctrl_mutex held; another task could already have reused it.
    if (err == ESP_FAIL)
        s_p.soft_reset_unsupported = true;
    return err;
}

esp_err_t usb_printer_refresh_device_id(void)
{
    if (!usb_printer_job_ready()) return ESP_ERR_INVALID_STATE;
    // The caller owns the current device and therefore pins its interface.
    uint8_t *data = malloc(PRN_ID_BUFFER_SIZE);
    if (!data) return ESP_ERR_NO_MEM;
    size_t got = 0;
    esp_err_t err = read_printer_id(data, &got);
    if (err == ESP_OK && printer_fw_coldboot_model(s_p.info.vid, s_p.info.pid))
        usb_diag_fw_id((int)got, got >= 2 ? (data[0] << 8) | data[1] : -1);
    char id[sizeof(s_p.info.device_id)];
    // No positive evidence from a short, malformed, embedded-NUL or truncated reply.
    if (err == ESP_OK && (!(printer_fw_coldboot_model(s_p.info.vid, s_p.info.pid)
          ? printer_fw_decode_hp_device_id(data, got, id, sizeof(id))
          : printer_fw_decode_device_id(data, got, id, sizeof(id))) || !id[0]))
        err = ESP_ERR_INVALID_SIZE;
    free(data);
    if (err != ESP_OK) return err;
    xSemaphoreTake(s_p.lock, portMAX_DELAY);
    bool present = usb_printer_connected() && !s_p.cancel;
    if (present) strcpy(s_p.info.device_id, id);
    xSemaphoreGive(s_p.lock);
    return present ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t usb_printer_port_status(uint8_t *status)
{
    if (!status) return ESP_ERR_INVALID_ARG;
#ifdef PRINTSERVER_USBIP_IMPORT
    if (s_import) {
        size_t got = 0;
        return usbip_printer_control(0xA1, 1, 0, 0, status, 1, &got) && got == 1 ? ESP_OK : ESP_FAIL;
    }
#endif
    if (s_p.port_status_unsupported)
        return ESP_ERR_NOT_SUPPORTED;
    uint8_t req = USB_BM_REQUEST_TYPE_DIR_IN | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    size_t got = 0;
    esp_err_t err = ctrl_request(req, PRN_REQ_GET_PORT_STATUS, 0, s_p.intf, 1, status, &got);
    if (err == ESP_FAIL)
        s_p.port_status_unsupported = true;
    if (err == ESP_OK && got == 1) {
        s_p.port_status = *status;
        s_p.port_status_valid = true;
    }
    return (err == ESP_OK && got != 1) ? ESP_FAIL : err;
}

// The USB/IP proxy serves the virtual printer's GET_PORT_STATUS from this
// cache, so it never issues a competing control transfer on the local device.
bool usb_printer_cached_port_status(uint8_t *status)
{
    if (!status || !s_p.connected || !s_p.port_status_valid) return false;
    *status = s_p.port_status;
    return true;
}

// ---------------------------------------------------------------------------
// scanner

static void scan_cb(usb_transfer_t *xfer)
{
    xSemaphoreGive((SemaphoreHandle_t)xfer->context);
}

bool usb_scanner_present(void)
{
#ifdef PRINTSERVER_QEMU_G3810
    return atomic_load(&s_g3810) != QEMU_G3810_UNPLUGGED; // transport provided by fake_scanner
#else
    return usb_printer_connected() && (s_p.scan_claimed || (s_share_owned && s_scan_capable)) && !s_p.scan_stuck;
#endif
}

unsigned usb_scanner_last_endpoint(void)
{
    return s_p.scan_last_ep;
}

bool usb_scanner_needs_reconnect(void)
{
    return usb_printer_connected() && s_p.scan_stuck;
}

bool usb_scanner_active(void)
{
    return s_p.scan_active;
}

static esp_err_t scan_begin(uint32_t wait_ms, usb_job_stop_fn stop, void *ctx)
{
    if (!usb_scanner_present())
        return ESP_ERR_NOT_FOUND;
    if (!claim_device(wait_ms, stop, ctx))
        return ESP_ERR_INVALID_STATE;
    // An aborted print can still be draining bulk OUT callbacks.
    for (unsigned i = 0; i < 100 && atomic_load(&s_p.out_inflight) && usb_scanner_present(); ++i)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (atomic_load(&s_p.out_inflight) || !usb_scanner_present() || (stop && stop(ctx))) {
        release_claim();
        return ESP_ERR_INVALID_STATE;
    }
    s_p.scan_last_ep = 0;
    s_p.scan_active = true;  // stop new printer status polling while allocating scanner URBs
    // Wait for or abort any background printer IN poll so the shared ASIC is quiescent before scan StartJob.
    for (int i = 0; i < 5 && atomic_load(&s_p.in_inflight); i++)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (atomic_load(&s_p.in_inflight) && !s_p.gone) {
        abort_endpoint(s_p.ep_in);
        for (int i = 0; i < 5 && atomic_load(&s_p.in_inflight); i++)
            vTaskDelay(pdMS_TO_TICKS(10));
    }
    esp_err_t err = usb_host_transfer_alloc(SCAN_OUT_SIZE, 0, &s_p.scan_out);
    if (err == ESP_OK)
        err = usb_host_transfer_alloc(SCAN_IN_SIZE, 0, &s_p.scan_in);
    if (err != ESP_OK) {
        free_scan_transfers();
        s_p.scan_active = false;
        release_claim();
        return err;
    }
    s_p.scan_out->device_handle = s_p.scan_in->device_handle = s_p.dev;
    s_p.scan_out->bEndpointAddress = s_p.scan_ep_out;
    s_p.scan_in->bEndpointAddress = s_p.scan_ep_in;
    s_p.scan_out->callback = s_p.scan_in->callback = scan_cb;
    s_p.scan_out->context = s_p.scan_out_sem;
    s_p.scan_in->context = s_p.scan_in_sem;
    if (s_p.scan_ep_intr && !s_p.scan_intr) {
        if (usb_host_transfer_alloc(s_p.scan_intr_mps, 0, &s_p.scan_intr) == ESP_OK) {
            s_p.scan_intr->device_handle = s_p.dev;
            s_p.scan_intr->bEndpointAddress = s_p.scan_ep_intr;
            s_p.scan_intr->num_bytes = s_p.scan_intr_mps;
            s_p.scan_intr->callback = scan_cb;
            s_p.scan_intr->context = s_p.scan_intr_sem;
        } else {
            ESP_LOGW(TAG, "no scanner interrupt transfer buffer, using bulk status polling");
        }
    }
    return ESP_OK;
}

esp_err_t usb_scanner_begin(void) { return scan_begin(0, NULL, NULL); }
esp_err_t usb_scanner_begin_wait(usb_job_stop_fn stop, void *ctx) { return scan_begin(USB_JOB_WAIT_MS, stop, ctx); }

// The host flushes an errored pipe before running the callback, but leaves
// it halted. Reopen it for the next request, without resending this packet
// (a bulk OUT error doesn't tell us how much the printer already accepted).
static void scan_reopen_failed_pipe(const usb_transfer_t *x)
{
    if (x->status != USB_TRANSFER_STATUS_ERROR || s_p.gone)
        return;
    esp_err_t err = usb_host_endpoint_clear(x->device_handle, x->bEndpointAddress);
    if (err == ESP_OK)
        ESP_LOGI(TAG, "scanner USB pipe 0x%02x reopened after transfer error", x->bEndpointAddress);
    else
        ESP_LOGW(TAG, "cannot reopen scanner pipe 0x%02x: %s", x->bEndpointAddress, esp_err_to_name(err));
}

// Runs one transfer; bytes transferred or USB_SCAN_TIMEOUT / USB_SCAN_ERROR.
static int scan_xfer(usb_transfer_t *x, size_t num_bytes, size_t requested, uint32_t timeout_ms)
{
    if (!s_p.scan_active || s_p.gone || s_p.scan_stuck)
        return USB_SCAN_ERROR;
    SemaphoreHandle_t sem = x->context;
    scan_wait_action_t action = scan_wait_next(&s_p.scan_wait, x->bEndpointAddress, requested);
    if (action == SCAN_WAIT_CONFLICT) {
        s_p.scan_stuck = true;
        return USB_SCAN_ERROR;
    }
    if (action == SCAN_WAIT_SUBMIT) {
        s_p.scan_last_ep = x->bEndpointAddress;
        xSemaphoreTake(sem, 0);
        x->num_bytes = (int)num_bytes;
        esp_err_t err = usb_host_transfer_submit(x);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "scanner submit on 0x%02x: %s", x->bEndpointAddress, esp_err_to_name(err));
            return USB_SCAN_ERROR;
        }
        scan_wait_submitted(&s_p.scan_wait, x->bEndpointAddress, requested);
    }
    if (xSemaphoreTake(sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        // Leave the DMA buffer with the host. A read retry waits for this
        // exact URB; an OUT cannot be replayed. Never halt a live pipe here.
        if (!(x->bEndpointAddress & 0x80))
            s_p.scan_stuck = true;
        if (action == SCAN_WAIT_SUBMIT) {
            usb_diag_event(UD_TIMEOUT, x->bEndpointAddress, 0);
            ESP_LOGW(TAG, "scanner USB 0x%02x deadline, transfer still pending", x->bEndpointAddress);
        }
        return USB_SCAN_TIMEOUT;
    }
    scan_wait_complete(&s_p.scan_wait);
    if (x->status == USB_TRANSFER_STATUS_COMPLETED)
        return x->actual_num_bytes;
    usb_diag_event(UD_TRANSFER, x->bEndpointAddress, x->status);
    ESP_LOGW(TAG, "scanner transfer on 0x%02x failed, status %d, requested %u bytes", x->bEndpointAddress,
             x->status, (unsigned)num_bytes);
    scan_reopen_failed_pipe(x);
    return USB_SCAN_ERROR;
}

int usb_scanner_write(const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    // Never overwrite an OUT buffer still owned by the controller.
    if (s_p.scan_stuck || s_p.gone || len > SCAN_OUT_SIZE || !s_p.scan_out)
        return USB_SCAN_ERROR;
    memcpy(s_p.scan_out->data_buffer, data, len);
    return scan_xfer(s_p.scan_out, len, len, timeout_ms);
}

int usb_scanner_read(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    if (!s_p.scan_in)
        return USB_SCAN_ERROR;
    if (len > SCAN_IN_SIZE)
        len = SCAN_IN_SIZE;
    // IN transfers must be a multiple of the max packet size
    size_t n = (len + s_p.scan_mps - 1) / s_p.scan_mps * s_p.scan_mps;
    if (n > SCAN_IN_SIZE)
        n = SCAN_IN_SIZE / s_p.scan_mps * s_p.scan_mps;
    if (!n || n / s_p.scan_mps > SCAN_MAX_BULK_PACKETS) {
        ESP_LOGW(TAG, "scanner IN transfer too large: %u bytes with MPS %u", (unsigned)n, s_p.scan_mps);
        return USB_SCAN_ERROR;
    }
    int r = scan_xfer(s_p.scan_in, n, len, timeout_ms);
    if (r > (int)len) {
        ESP_LOGW(TAG, "scanner sent %d bytes, %u expected: rest dropped", r, (unsigned)len);
        r = (int)len;
    }
    if (r > 0)
        memcpy(buf, s_p.scan_in->data_buffer, (size_t)r);
    return r;
}

bool usb_scanner_has_interrupt(void)
{
    return s_p.scan_active && s_p.scan_intr != NULL;
}

int usb_scanner_read_interrupt(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    usb_transfer_t *x = s_p.scan_intr;
    if (!s_p.scan_active || !x || s_p.gone || s_p.scan_stuck)
        return USB_SCAN_ERROR;
    if (s_p.scan_wait.ep) {
        s_p.scan_stuck = true;
        return USB_SCAN_ERROR;
    }
    s_p.scan_last_ep = x->bEndpointAddress;
    if (!s_p.scan_intr_pending) {
        esp_err_t err = usb_host_transfer_submit(x);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "scanner interrupt submit: %s", esp_err_to_name(err));
            return USB_SCAN_ERROR;
        }
        s_p.scan_intr_pending = true;
    }
    if (xSemaphoreTake(s_p.scan_intr_sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE)
        return USB_SCAN_TIMEOUT;    // Leave it queued for the next poll.
    s_p.scan_intr_pending = false;
    if (x->status != USB_TRANSFER_STATUS_COMPLETED || (size_t)x->actual_num_bytes > len) {
        ESP_LOGW(TAG, "scanner interrupt on 0x%02x failed: status %d, length %d",
                 x->bEndpointAddress, x->status, x->actual_num_bytes);
        scan_reopen_failed_pipe(x);
        return USB_SCAN_ERROR;
    }
    memcpy(buf, x->data_buffer, (size_t)x->actual_num_bytes);
    return x->actual_num_bytes;
}

bool usb_scanner_is_hp_escl(void)
{
    return s_p.scan_hp_escl && (s_p.scan_active || usb_scanner_present());
}

bool usb_scanner_is_brother(void)
{
    return usb_scanner_present() && s_p.scan_brother;
}

int usb_scanner_brother_session(uint8_t request, uint8_t reply[5])
{
    if (s_p.scan_wait.ep)
        s_p.scan_stuck = true;  // no new control command over a pending bulk request
    if (!s_p.scan_active || !usb_scanner_is_brother() || (request != 1 && request != 2))
        return USB_SCAN_ERROR;
    size_t got = 0;
    s_p.scan_last_ep = 0; // session requests use the control endpoint, not the last bulk endpoint
    esp_err_t r = ctrl_request(0xc0, request, 2, 0, 5, reply, &got);
    return r == ESP_OK ? (int)got : r == ESP_ERR_TIMEOUT ? USB_SCAN_TIMEOUT : USB_SCAN_ERROR;
}

esp_err_t usb_printer_scanner_control(uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue,
                                      uint16_t wIndex, uint8_t *data, uint16_t len, size_t *actual)
{
    if (!s_p.scan_active || s_p.gone)
        return ESP_ERR_INVALID_STATE;
    size_t got = 0;
    esp_err_t err = ctrl_request(bmRequestType, bRequest, wValue, wIndex, len, data, &got);
    if (actual) *actual = got;
    return err;
}

void usb_printer_proxy_endpoints(uint8_t *printer_out, uint8_t *printer_in,
                                 uint8_t *scanner_out, uint8_t *scanner_in, uint8_t *scanner_intr,
                                 uint8_t *printer_intr)
{
    if (printer_out) *printer_out = s_p.ep_out;
    if (printer_in) *printer_in = s_p.ep_in;
    if (scanner_out) *scanner_out = s_p.scan_ep_out;
    if (scanner_in) *scanner_in = s_p.scan_ep_in;
    if (scanner_intr) *scanner_intr = s_p.scan_ep_intr;
    if (printer_intr) *printer_intr = s_p.p_intr;
}

static void printer_intr_cb(usb_transfer_t *x)
{
    if (x && x->context) xSemaphoreGive((SemaphoreHandle_t)x->context);
}

// One synchronous read of the printer-class interrupt IN (0x81). The virtual
// USB/IP printer interface exposes this endpoint and the Brother WIA driver
// polls it; without it the scan item never initialises. Uses one persistent
// MPS-aligned URB (like scan_intr) so a polling timeout never frees an in-flight
// transfer owned by DWC_OTG HCD.
int usb_printer_read_interrupt(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    usb_transfer_t *x = s_p.p_intr_xfer;
    if (!buf || !len || !x || !s_p.p_intr || !s_p.dev || s_p.gone)
        return USB_SCAN_ERROR;
    if (!s_p.p_intr_pending) {
        x->num_bytes = s_p.p_intr_mps;
        esp_err_t err = usb_host_transfer_submit(x);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "printer interrupt submit: %s", esp_err_to_name(err));
            return USB_SCAN_ERROR;
        }
        s_p.p_intr_pending = true;
    }
    if (xSemaphoreTake(s_p.p_intr_sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE)
        return USB_SCAN_TIMEOUT; // Leave queued for next poll; never free in-flight URB.
    s_p.p_intr_pending = false;
    if (x->status != USB_TRANSFER_STATUS_COMPLETED) {
        scan_reopen_failed_pipe(x);
        return USB_SCAN_ERROR;
    }
    size_t n = (size_t)x->actual_num_bytes;
    if (n > len) n = len;
    if (n > 0) memcpy(buf, x->data_buffer, n);
    return (int)n;
}

esp_err_t usb_printer_get_string(uint8_t index, uint16_t langid, uint8_t *out, size_t cap, size_t *len)
{
    if (!out || cap < 4) return ESP_ERR_INVALID_ARG;
    size_t got = 0;
    uint16_t want = cap < 255 ? (uint16_t)cap : 255;
    esp_err_t err = ctrl_request(0x80, 6, (uint16_t)(0x0300 | index), langid, want, out, &got);
    if (len) *len = got;
    return err;
}

void usb_scanner_mark_unsynced(void)
{
    if (!s_p.scan_active || s_p.gone)
        return;
    s_p.scan_stuck = true;
    // With a pending transfer, usb_scanner_end reports its endpoint.
    if (!s_p.scan_wait.ep)
        usb_diag_event(UD_RECONNECT, s_p.scan_last_ep, 0);
}

void usb_scanner_end(void)
{
    if (!s_p.scan_active)
        return;
    if (s_p.scan_wait.ep) {
        s_p.scan_stuck = true;
        usb_diag_event(UD_RECONNECT, s_p.scan_wait.ep, 0);
        ESP_LOGW(TAG, "unresolved scanner USB 0x%02x: reconnect printer USB", s_p.scan_wait.ep);
    } else {
        free_scan_transfers();
    }
    s_p.scan_active = false;
    s_p.in_last = xTaskGetTickCount();     // resume the printer's status polling later
    release_claim();
}

#endif // ONEPRINT_USB_SHARE_TEST
