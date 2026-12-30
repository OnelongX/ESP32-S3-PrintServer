// Zero-USB hardware stub for targets without native USB OTG (e.g. ESP32-WROOM-32).
// Keeps AirPrint, Web Workbench, LAN TCP 9100 printer target, LAN eSCL scan target,
// Cloud Control, and Signed Web OTA operational in pure network print gateway mode.
#include "usb_printer.h"
#include "usb_ipp_transport.h"
#include "usbip_server.h"
#include "usbip_wire.h"
#include "printer_fw_store.h"
#include "printer_fw_policy.h"
#include "printer_target.h"
#include "usb_diag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

static const char JSON_HDRS[] = "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n";

// --- usb_printer.h ---------------------------------------------------------

esp_err_t usb_printer_start(usb_printer_conn_cb_t cb)
{
    (void)cb;
#ifdef ESP_PLATFORM
    ESP_LOGI("usb_stub", "no native USB OTG on this target; running as network print gateway");
#endif
    return ESP_OK;
}

bool usb_printer_connected(void) { return false; }
bool usb_printer_share_begin(usb_job_stop_fn stop, void *ctx) { (void)stop; (void)ctx; return false; }
void usb_printer_share_end(void) {}
void usb_printer_share_detached(void) {}
bool usb_printer_share_active(void) { return false; }
void usb_printer_local_want(bool on) { (void)on; }
bool usb_printer_wait_connected(uint32_t ms) { (void)ms; return false; }
bool usb_printer_local_waiting(void) { return false; }
bool usb_printer_get_info(usb_printer_info_t *out)
{
    if (out) memset(out, 0, sizeof(*out));
    return false;
}
uint32_t usb_printer_generation(void) { return 0; }
bool usb_printer_get_status(usb_printer_status_t *out)
{
    if (out) memset(out, 0, sizeof(*out));
    return false;
}
bool usb_printer_job_active(void) { return false; }
bool usb_printer_maintenance_begin(void) { return true; }
void usb_printer_maintenance_end(void) {}

esp_err_t usb_printer_job_begin(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t usb_printer_job_begin_wait(usb_job_stop_fn stop, void *ctx)
{
    (void)stop;
    (void)ctx;
    return ESP_ERR_NOT_SUPPORTED;
}
unsigned usb_printer_fw_bytes(void) { return 0; }
esp_err_t usb_printer_firmware_begin(uint32_t stall_ms) { (void)stall_ms; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t usb_printer_refresh_device_id(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t usb_printer_raw_job_begin_wait(uint32_t stall_ms) { (void)stall_ms; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t usb_printer_raw_job_begin_interruptible(uint32_t stall_ms, usb_job_stop_fn stop, void *ctx)
{
    (void)stall_ms;
    (void)stop;
    (void)ctx;
    return ESP_ERR_NOT_SUPPORTED;
}
bool usb_printer_job_ready(void) { return false; }
bool usb_printer_raw_capt(void) { return false; }
bool usb_printer_out_recoverable(void) { return false; }
esp_err_t usb_printer_recover_out_stall(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t usb_printer_write(const uint8_t *data, size_t len) { (void)data; (void)len; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t usb_printer_flush(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t usb_printer_wait_response(const char *needle, uint32_t timeout_ms)
{
    (void)needle;
    (void)timeout_ms;
    return ESP_ERR_NOT_SUPPORTED;
}
int usb_printer_read(uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)buf;
    (void)cap;
    (void)timeout_ms;
    return -1;
}
void usb_printer_job_end(bool reset) { (void)reset; }
void usb_printer_job_end_with_hook(bool reset, void (*before_release)(void))
{
    (void)reset;
    if (before_release) before_release();
}
void usb_printer_cancel(void) {}
esp_err_t usb_printer_soft_reset(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t usb_printer_port_status(uint8_t *status) { if (status) *status = 0; return ESP_ERR_NOT_SUPPORTED; }
bool usb_printer_cached_port_status(uint8_t *status) { if (status) *status = 0; return false; }
size_t usb_printer_usbip_rx_take(uint8_t *dst, size_t cap) { (void)dst; (void)cap; return 0; }

bool usb_scanner_present(void) { return false; }
bool usb_scanner_active(void) { return false; }
unsigned usb_scanner_last_endpoint(void) { return 0; }
bool usb_scanner_needs_reconnect(void) { return false; }
esp_err_t usb_scanner_begin(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t usb_scanner_begin_wait(usb_job_stop_fn stop, void *ctx) { (void)stop; (void)ctx; return ESP_ERR_NOT_SUPPORTED; }
int usb_scanner_write(const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    (void)data; (void)len; (void)timeout_ms;
    return USB_SCAN_ERROR;
}
int usb_scanner_read(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    (void)buf; (void)len; (void)timeout_ms;
    return USB_SCAN_ERROR;
}
bool usb_scanner_has_interrupt(void) { return false; }
int usb_scanner_read_interrupt(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    (void)buf; (void)len; (void)timeout_ms;
    return USB_SCAN_ERROR;
}
bool usb_scanner_is_hp_escl(void) { return false; }
bool usb_scanner_is_brother(void) { return false; }
int usb_scanner_brother_session(uint8_t request, uint8_t reply[5])
{
    (void)request;
    if (reply) memset(reply, 0, 5);
    return USB_SCAN_ERROR;
}
esp_err_t usb_printer_scanner_control(uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue,
                                      uint16_t wIndex, uint8_t *data, uint16_t len, size_t *actual)
{
    (void)bmRequestType; (void)bRequest; (void)wValue; (void)wIndex; (void)data; (void)len;
    if (actual) *actual = 0;
    return ESP_ERR_NOT_SUPPORTED;
}
void usb_printer_proxy_endpoints(uint8_t *printer_out, uint8_t *printer_in,
                                 uint8_t *scanner_out, uint8_t *scanner_in, uint8_t *scanner_intr,
                                 uint8_t *printer_intr)
{
    if (printer_out) *printer_out = 0;
    if (printer_in) *printer_in = 0;
    if (scanner_out) *scanner_out = 0;
    if (scanner_in) *scanner_in = 0;
    if (scanner_intr) *scanner_intr = 0;
    if (printer_intr) *printer_intr = 0;
}
int usb_printer_read_interrupt(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    (void)buf; (void)len; (void)timeout_ms;
    return USB_SCAN_ERROR;
}
esp_err_t usb_printer_get_string(uint8_t index, uint16_t langid, uint8_t *out, size_t cap, size_t *len)
{
    (void)index; (void)langid; (void)out; (void)cap;
    if (len) *len = 0;
    return ESP_ERR_NOT_SUPPORTED;
}
void usb_scanner_mark_unsynced(void) {}
void usb_scanner_end(void) {}

// --- usb_ipp_transport.h ---------------------------------------------------

int usb_ipp_open(unsigned vid, unsigned pid, int bus, int address, bool standard)
{
    (void)vid; (void)pid; (void)bus; (void)address; (void)standard;
    return -1;
}
int usb_ipp_open_wait(unsigned vid, unsigned pid, int bus, int address, bool standard,
                      bool (*stop)(void *), void *stop_ctx)
{
    (void)vid; (void)pid; (void)bus; (void)address; (void)standard; (void)stop; (void)stop_ctx;
    return -1;
}
int usb_ipp_port_status(unsigned vid, unsigned pid, unsigned *port)
{
    (void)vid; (void)pid;
    if (port) *port = 0;
    return -1;
}
void usb_ipp_request_cancel(void) {}
int usb_ipp_write(const uint8_t *data, size_t len) { (void)data; (void)len; return -1; }
int usb_ipp_read(uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)buf; (void)cap; (void)timeout_ms;
    return -1;
}
int usb_ipp_sync(void) { return -1; }
void usb_ipp_close(void) {}
bool usb_ipp_active(void) { return false; }
bool usb_ipp_wrote(void) { return false; }

// --- usbip_server.h --------------------------------------------------------

void usbip_preferences_init(void) {}
bool usbip_enabled(void) { return false; }
esp_err_t usbip_set_enabled(bool enabled) { return enabled ? ESP_ERR_NOT_SUPPORTED : ESP_OK; }
esp_err_t usbip_start(void) { return ESP_OK; }
bool usbip_listening(void) { return false; }
void usbip_discovery_registered(bool ok) { (void)ok; }
int usbip_status_json(void *ctx, char *buf, size_t n)
{
    (void)ctx;
    int w = snprintf(buf, n,
                     "{\"supported\":false,\"state\":\"disabled\",\"listening\":false,"
                     "\"port\":3240,\"busid\":\"1-1\",\"enabled\":false,\"automatic\":false,"
                     "\"discovery\":false,\"lastError\":\"none\",\"lastDenied\":\"none\","
                     "\"proxyBytes\":0,\"proxyUrbs\":0}");
    return (w > 0 && (size_t)w < n) ? w : -1;
}
bool usbip_attached(void) { return false; }
bool usbip_active(void) { return false; }
bool usbip_exported(void) { return false; }
void usbip_cancel(void) {}
bool usbip_maintenance_begin(void) { return true; }
void usbip_maintenance_end(void) {}
void usbip_scanner_export_enable(bool on) { (void)on; }

// --- printer_fw_store.h & printer_fw_policy.h ------------------------------

bool printer_fw_coldboot_model(uint16_t vid, uint16_t pid) { (void)vid; (void)pid; return false; }
bool printer_fw_needs_upload(uint16_t vid, uint16_t pid, const char *device_id)
{
    (void)vid; (void)pid; (void)device_id;
    return false;
}
const printer_fw_profile_t *printer_fw_profile(uint16_t vid, uint16_t pid) { (void)vid; (void)pid; return NULL; }
const printer_fw_profile_t *printer_fw_profile_by_sha(const uint8_t sha[32]) { (void)sha; return NULL; }
bool printer_fw_decode_device_id(const uint8_t *data, size_t got, char *out, size_t cap)
{
    (void)data; (void)got;
    if (out && cap) out[0] = 0;
    return false;
}
bool printer_fw_decode_hp_device_id(const uint8_t *data, size_t got, char *out, size_t cap)
{
    (void)data; (void)got;
    if (out && cap) out[0] = 0;
    return false;
}
int printer_fw_query(const char *path, const char *key, char *out, size_t cap)
{
    (void)path; (void)key;
    if (out && cap) out[0] = 0;
    return 0;
}
bool printer_fw_parse_pid(const char *path, uint16_t *pid)
{
    (void)path;
    if (pid) *pid = 0;
    return false;
}
const char *printer_fw_payload_error(uint16_t vid, uint16_t pid, size_t length, const uint8_t digest[32])
{
    (void)vid; (void)pid; (void)length; (void)digest;
    return "usb_not_supported";
}
int printer_fw_device_fwver(const char *device_id, char *out, size_t cap)
{
    (void)device_id;
    if (out && cap) out[0] = 0;
    return 0;
}
bool printer_fw_fwver_ok(uint16_t vid, uint16_t pid, const char *device_id)
{
    (void)vid; (void)pid; (void)device_id;
    return false;
}
bool printer_fw_conflicting_model(uint16_t vid, uint16_t pid, const char *product)
{
    (void)vid; (void)pid; (void)product;
    return false;
}
bool printer_fw_store_payload(uint16_t pid, uint8_t *data, size_t length)
{
    (void)pid; (void)data; (void)length;
    return false;
}
bool printer_fw_store_named(uint16_t pid, uint8_t *data, size_t length, const char *name)
{
    (void)pid; (void)data; (void)length; (void)name;
    return false;
}
void printer_fw_note_error(const char *message) { (void)message; }
void printer_fw_on_disconnect(void) {}
void printer_fw_start(void) {}
void printer_fw_online_init(void) {}
void printer_fw_poll(void) {}
bool printer_fw_ready_for_jobs(void) { return true; }
void printer_fw_cloud_json(const usb_printer_info_t *info, char *out, size_t cap)
{
    (void)info;
    if (out && cap) out[0] = 0;
}
bool printer_fw_http(airprint_http_t *h, const char *method, const char *path)
{
    size_t n = strcspn(path, "?#");
    if (n < 15 || memcmp(path, "/api/printer-fw", 15) || (n > 15 && path[15] != '/'))
        return false;
    if (!strcmp(method, "GET")) {
        static const char body[] = "{\"supported\":false,\"cached\":false,\"eligible\":false,\"ready\":true,\"onlineConsent\":false}";
        airprint_http_send_ex(h, "200 OK", "application/json", JSON_HDRS, body, sizeof(body) - 1);
        return true;
    }
    static const char err[] = "{\"error\":\"usb_not_supported\"}";
    airprint_http_close_after_response(h);
    airprint_http_send_ex(h, "501 Not Implemented", "application/json", JSON_HDRS, err, sizeof(err) - 1);
    return true;
}

// --- usb_diag.h ------------------------------------------------------------

void usb_diag_event(usb_diag_kind_t kind, int a, int b) { (void)kind; (void)a; (void)b; }
void usb_diag_control_failed(unsigned bmRequestType, unsigned bRequest, int status)
{
    (void)bmRequestType; (void)bRequest; (void)status;
}
void usb_diag_fw_delivery(bool fallback, bool descriptor, unsigned bytes, int result)
{
    (void)fallback; (void)descriptor; (void)bytes; (void)result;
}
void usb_diag_fw_probe(unsigned attempt, int error) { (void)attempt; (void)error; }
void usb_diag_fw_id(int actual, int declared) { (void)actual; (void)declared; }
void usb_diag_driver(uint16_t vid, uint16_t pid, const printer_driver_t *driver)
{
    (void)vid; (void)pid; (void)driver;
}
void usb_diag_scan_failed(const char *phase, int error, unsigned ep) { (void)phase; (void)error; (void)ep; }
void usb_diag_brother_wait(const brother_wait_t *detail) { (void)detail; }
void usb_diag_brother_rejected(const brother_rejection_t *detail) { (void)detail; }

bool usb_diag_http(airprint_http_t *h, const char *method, const char *path)
{
    size_t n = strcspn(path, "?#");
    if (n != 20 || memcmp(path, "/api/usb-diagnostics", 20))
        return false;
    if (strcmp(method, "GET")) {
        airprint_http_close_after_response(h);
        airprint_http_send_ex(h, "405 Method Not Allowed", "text/plain", "Allow: GET\r\n", "", 0);
        return true;
    }
    char *buf = usb_diag_json();
    if (buf) {
        airprint_http_send_ex(h, "200 OK", "application/json", JSON_HDRS, buf, strlen(buf));
        free(buf);
    } else {
        airprint_http_send(h, "503 Service Unavailable", "text/plain", "", 0);
    }
    return true;
}

char *usb_diag_json(void)
{
    // Must emit the exact 7-key object expected by oneprint-control validReport()
    // and match cloud_printer_snapshot() when a LAN TCP 9100 target is configured.
    const printer_driver_t *drv = net_printer_configured() ? printer_target_driver() : NULL;
    printer_target_config_t cfg;
    printer_target_get(&cfg);
    bool claimed = drv != NULL && cfg.mode == PRINTER_TARGET_NET && cfg.host[0] && cfg.port > 0;
    unsigned vid = claimed ? 0xfffeu : 0u;
    unsigned pid = claimed ? (unsigned)cfg.port : 0u;
    const char *driver = (claimed && drv->id) ? drv->id : "";
    const size_t cap = 192;
    char *s = malloc(cap);
    if (!s)
        return NULL;
    int n = snprintf(s, cap,
                     "{\"capacity\":0,\"overwritten\":0,\"claimed\":%s,"
                     "\"vid\":%u,\"pid\":%u,\"driver\":\"%s\",\"events\":[]}",
                     claimed ? "true" : "false", vid, pid, driver);
    if (n <= 0 || (size_t)n >= cap) {
        free(s);
        return NULL;
    }
    return s;
}
