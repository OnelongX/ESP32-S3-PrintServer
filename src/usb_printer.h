// USB host driver for a single USB printer-class device (interface class 7)
// on the ESP32-S3 OTG port, plus the scanner function of the same device.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "usb_job_gate.h"
#include "freertos/FreeRTOS.h"

#define CANON_VID 0x04a9

typedef struct {
    uint16_t vid, pid;
    char manufacturer[48];
    char product[48];
    char serial[48];
    char device_id[384];        // IEEE 1284 Device ID, e.g. "MFG:Canon;CMD:...;MDL:MG2500 series;..."
    bool id_transport_failed;   // Initial GET_DEVICE_ID failed before a reply (not malformed data).
    bool bidirectional;         // has a bulk IN endpoint
    bool raw_stream;            // USB printer-class protocol 1 or 2
    bool ipp_usb;               // USB class 7/1/4 (IPP-over-USB)
    bool ipp_usb_vendor;        // the claimed IPP-over-USB interface is vendor-specific, not class 7/1/4
} usb_printer_info_t;

// Last status the printer reported on the back channel (IVEC GetStatusResponse)
typedef struct {
    bool valid;
    char state[24];             // "idle", "processing", ...
    char detail[48];            // e.g. "MarkerSupplyAttention"
    char data[240];             // Canon status fields, e.g. "BST:04;...;CIR:CL=000,BK=UK;..."
} usb_printer_status_t;

// Called from the USB client task on attach/detach of a printer-class device.
typedef void (*usb_printer_conn_cb_t)(bool connected, const usb_printer_info_t *info);

esp_err_t usb_printer_start(usb_printer_conn_cb_t cb);
bool usb_printer_connected(void);
// USB/IP joins the same FIFO as print/scan. The local client task drains and
// releases interfaces before acknowledging the handoff, and restores them
// before releasing the FIFO after the imported session ends.
bool usb_printer_share_begin(usb_job_stop_fn stop, void *ctx);
void usb_printer_share_end(void);
void usb_printer_share_detached(void);
bool usb_printer_share_active(void);
// A local 9100/631 job is waiting for the USB/IP session to hand USB back.
// Overrides the idle timer so the handback can start immediately.
void usb_printer_local_want(bool on);
bool usb_printer_wait_connected(uint32_t ms);
// True while at least one local print/scan request is queued behind USB
// ownership. Used by USB/IP to return an idle mounted device to local work.
bool usb_printer_local_waiting(void);
bool usb_printer_get_info(usb_printer_info_t *out);
uint32_t usb_printer_generation(void);
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
typedef enum { QEMU_CUPS_SAMSUNG, QEMU_CUPS_CANON, QEMU_CUPS_MISMATCH } qemu_cups_usb_t;
void usb_printer_qemu_cups_fixture(qemu_cups_usb_t mode);
bool usb_printer_qemu_cups_mismatch(void);
#endif
#ifdef PRINTSERVER_QEMU_G3810
// Synthetic enumeration state; QEMU lacks an OTG host controller.
typedef enum {
    QEMU_G3810_UNPLUGGED, QEMU_G3810_IVEC, QEMU_G3810_CONFLICT,
} qemu_g3810_usb_t;
void usb_printer_qemu_g3810_set(qemu_g3810_usb_t state);
#endif
bool usb_printer_get_status(usb_printer_status_t *out);
bool usb_printer_job_active(void); // A print job (including RAW) or scan owns the device.
// Prevent new print/scan jobs and succeed only while USB is idle (or disconnected).
bool usb_printer_maintenance_begin(void);
void usb_printer_maintenance_end(void);

// --- job I/O, one job at a time, from a single task -------------------------
esp_err_t usb_printer_job_begin(void);
// Bounded wait, preserving FIFO order against RAW and scan submissions.
esp_err_t usb_printer_job_begin_wait(usb_job_stop_fn stop, void *ctx);
// Raw writes are only valid on USB printer-class protocol 1 or 2.
// Initializer only: queues for USB but bypasses the firmware readiness gate.
unsigned usb_printer_fw_bytes(void);
esp_err_t usb_printer_firmware_begin(uint32_t stall_ms);
// Call while holding the USB job. Refreshes the IEEE 1284 ID on a complete reply.
esp_err_t usb_printer_refresh_device_id(void);
esp_err_t usb_printer_raw_job_begin_wait(uint32_t stall_ms);
esp_err_t usb_printer_raw_job_begin_interruptible(uint32_t stall_ms, usb_job_stop_fn stop, void *ctx);
bool usb_printer_job_ready(void);
// Only valid while holding a RAW job, after any wait for a previous owner.
bool usb_printer_raw_capt(void);
bool usb_printer_raw_hp_bidi(void);
// Buffered write; blocks while the printer is busy (it NAKs until it has room).
// Fails if the device disappears or the job is cancelled.
// Cold-boot firmware delivery only: true when the last bulk OUT failure can still
// be recovered on this attachment (device present, job not cancelled).
bool usb_printer_out_recoverable(void);
// Clear a stalled OUT endpoint and drop bytes that were never submitted, so the
// caller can resume from usb_printer_fw_bytes() without resending that prefix.
// Refuses when the state is ambiguous; print data is never recovered this way.
esp_err_t usb_printer_recover_out_stall(void);
esp_err_t usb_printer_write(const uint8_t *data, size_t len);
// Sends any buffered data and waits until the printer has accepted it.
esp_err_t usb_printer_flush(void);
// Waits until the back channel has delivered text containing `needle`.
// ESP_OK = found, ESP_ERR_TIMEOUT = not seen in time, ESP_ERR_NOT_SUPPORTED =
// the printer has no bulk IN endpoint.
esp_err_t usb_printer_wait_response(const char *needle, uint32_t timeout_ms);
// Flushes buffered OUT data, then reads up to `cap` raw binary bytes from
// the printer's bulk IN endpoint within `timeout_ms`.
// Returns >0 bytes read, 0 on timeout, <0 on error/cancel/unsupported.
int usb_printer_read(uint8_t *buf, size_t cap, uint32_t timeout_ms);
void usb_printer_job_end(bool reset);
// Run a short finalizer after I/O has ended, but before the next job can open.
void usb_printer_job_end_with_hook(bool reset, void (*before_release)(void));

// Abort a running job from any task: stops pending transfers and makes the
// job's write/flush calls fail with ESP_ERR_INVALID_STATE.
void usb_printer_cancel(void);
// Printer class SOFT_RESET request (what Canon's driver sends on cancel).
esp_err_t usb_printer_soft_reset(void);
// Printer class GET_PORT_STATUS: bit 5 paper empty, bit 4 selected, bit 3 no error.
esp_err_t usb_printer_port_status(uint8_t *status);
// Cached status from the last successful local GET_PORT_STATUS; the USB/IP
// proxy serves the virtual printer's status byte from this without issuing a
// competing control transfer. False until the local driver has read one.
bool usb_printer_cached_port_status(uint8_t *status);
// Pop reverse-channel bytes the local driver queued for a USB/IP client; 0
// when nothing is pending. The local driver keeps its own copy.
size_t usb_printer_usbip_rx_take(uint8_t *dst, size_t cap);

// --- scanner: the device's vendor-specific interface (interface 0 on the
// MG2500, interface 1 on supported Brother models). A scan holds the
// device like a print job: one or the other.
#define USB_SCAN_ERROR (-1)
#define USB_SCAN_TIMEOUT (-2)
#define USB_SCAN_MAX_READ (127 * 64)    // 127 full-speed packets, = PIXMA_READ_CHUNK

bool usb_scanner_present(void);
bool usb_scanner_active(void);
unsigned usb_scanner_last_endpoint(void);
bool usb_scanner_needs_reconnect(void);
esp_err_t usb_scanner_begin(void);
esp_err_t usb_scanner_begin_wait(usb_job_stop_fn stop, void *ctx);
// Synchronous bulk transfers: bytes transferred (0 = zero-length packet),
// USB_SCAN_TIMEOUT or USB_SCAN_ERROR. A read returns one USB transfer of up
// to len (<= USB_SCAN_MAX_READ) bytes.
int usb_scanner_write(const uint8_t *data, size_t len, uint32_t timeout_ms);
int usb_scanner_read(uint8_t *buf, size_t len, uint32_t timeout_ms);
// Optional Canon interrupt IN; the transfer stays queued if no event arrives.
bool usb_scanner_has_interrupt(void);
int usb_scanner_read_interrupt(uint8_t *buf, size_t len, uint32_t timeout_ms);
bool usb_scanner_is_hp_escl(void);
// Only the supported Brother interface can issue scanner session controls.
bool usb_scanner_is_brother(void);
int usb_scanner_brother_session(uint8_t request, uint8_t reply[5]);
// Raw scanner control/endpoints for the USB/IP passthrough. The control call
// is only valid while a scan session is open (usb_scanner_begin* succeeded);
// the endpoint getters return 0 for absent endpoints.
esp_err_t usb_printer_scanner_control(uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue,
                                      uint16_t wIndex, uint8_t *data, uint16_t len, size_t *actual);
void usb_printer_proxy_endpoints(uint8_t *printer_out, uint8_t *printer_in,
                                 uint8_t *scanner_out, uint8_t *scanner_in, uint8_t *scanner_intr,
                                 uint8_t *printer_intr);
int usb_printer_read_interrupt(uint8_t *buf, size_t len, uint32_t timeout_ms);
// Read a physical string descriptor (GET_DESCRIPTOR type 3) for the virtual
// device's cached descriptor indices. No scan session is required.
esp_err_t usb_printer_get_string(uint8_t index, uint16_t langid, uint8_t *out, size_t cap, size_t *len);
// Quarantine an open scanner session whose bulk response boundary is unknown.
void usb_scanner_mark_unsynced(void);
void usb_scanner_end(void);
