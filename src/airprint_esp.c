#include "airprint_esp.h"
#include "cloud_control.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "airprint.h"
#include "access_control.h"
#include "wifi_portal.h"
#include "canon_bjl.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_pthread.h"
#include "esp_timer.h"
#include "esp_system.h"
#ifndef PRINTSERVER_NO_USB
#include "brother_scan.h"
#include "fake_scanner.h"
#endif
#include "events.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "admin_auth.h"
#include "local_config.h"
#include "mdns.h"
#include "management.h"
#include "print_job.h"
#include "printer_fw_store.h"
#include "printer_driver.h"
#include "printer_queues.h"
#include "printer_target.h"
#include "printer_target_store.h"
#include "scan_service.h"
#include "scan_target.h"
#include "scan_target_store.h"
#include "shared_buf.h"
#include "status_led.h"
#include "usb_ipp_transport.h"
#ifndef PRINTSERVER_NO_USB
#include "hp_usb_escl.h"
#endif
#include "usb_printer.h"
#include "usbip_server.h"
#include "usbip_wire.h"
#include "webui.h"
#include "usb_diag.h"
#include "web_ota.h"
#include "wifi.h"

static const char *TAG = "airprint_esp";
#ifndef PRINTSERVER_NO_USB
_Static_assert(PIXMA_READ_CHUNK == USB_SCAN_MAX_READ, "PIXMA image reads must fit one USB transfer");
#endif

#define IPP_PORT 631
#define WEB_PORT 80             // the web UI for browsers (also on 631)
#define CANCEL_FORCE_MS 8000    // graceful cancel didn't finish: abort the USB transfer

static airprint_config_t s_cfg;
static char s_uuid[40];
static char s_hostname[64];
static atomic_bool s_identity_ready;
static SemaphoreHandle_t s_identity_lock;   // the announced model (airprint_esp_driver_changed)
static char s_usb_mfg[2][48];
static char s_usb_mdl[2][64];
// Keep the current and previous identity alive for concurrent readers.
static char s_make_model[2][sizeof s_usb_mfg[0] + sizeof s_usb_mdl[0]];
static char s_device_id[2][sizeof s_make_model[0] + sizeof "MFG:;MDL:;CMD:URF,PWG;CLS:PRINTER;"];
static int s_device_id_cur;
static void (*s_on_job_state)(bool);
static esp_timer_handle_t s_cancel_timer;
static SemaphoreHandle_t s_cancel_lock;
static int64_t s_cancel_deadline;           // protected by s_cancel_lock; zero means disarmed
static atomic_bool s_job_running;
static atomic_bool s_job_is_net;
static atomic_bool s_job_is_ipp;
static atomic_bool s_job_ipp_dirty;
static atomic_bool s_scan_is_net;
// The shared buffer takes all the PSRAM but this much, left for everything
// else (encoder strips, raster buffers, ...)
#define PSRAM_RESERVE (768 * 1024)
#define SHARED_BUF_MIN (1024 * 1024)
// A PDF print holds three things in PSRAM at once: the document itself, the
// parsed objects (pdf_memory_bytes) and the display list of the page being
// rendered. Anything beyond that is refused, never printed in part.
#define PDF_SPOOL_BYTES (3 * 1024 * 1024)
#define PDF_MEMORY_BYTES (5 * 1024 * 1024)

// MODE=dev: no printer; jobs are converted, checksummed and kept in the
// shared buffer. Scans come from the emulated scanner.
#define DEV_SCANNER_RATE (800 * 1024)   // about what full-speed USB gives
static uint8_t *s_cap;
static size_t s_cap_size, s_cap_len;
static bool s_cap_truncated;
static volatile bool s_dev_scanning;
#ifndef PRINTSERVER_NO_USB
static fake_scanner_t s_fake_scanner;
#endif
static scan_config_t s_scan_cfg;
static uint32_t s_dev_crc;
static int64_t s_dev_t0;

// ---------------------------------------------------------------------------
// printer status

static void add_reason(airprint_status_t *st, const char *reason)
{
    if (st->nreasons < (int)(sizeof(st->reasons) / sizeof(st->reasons[0])))
        st->reasons[st->nreasons++] = reason;
}

static void usb_status(void *ctx, airprint_status_t *st);

static void get_status(void *ctx, airprint_status_t *st)
{
    if (printer_target_is_net()) {
        const printer_driver_t *drv = print_job_active_driver();
        st->connected = drv && drv == s_cfg.driver;
        st->busy = net_printer_job_active() && !s_job_running;
        return;
    }
    usb_status(ctx, st);
    if (print_job_usb_driver() != s_cfg.driver) st->connected = false;
    if (cloud_system_active() && !usb_scanner_needs_reconnect()) st->connected = true;
}

static void usb_status(void *ctx, airprint_status_t *st)
{
    const printer_driver_t *drv = print_job_usb_driver();
    st->connected = drv != NULL;
    if (!st->connected)
        return;
    if (usb_scanner_needs_reconnect()) {
        // Still physically attached, but do not issue class/control status
        // requests or accept a print job over an unresolved scan session.
        st->busy = true;
        snprintf(st->message, sizeof(st->message), "Reconnect printer USB after scan timeout");
        return;
    }
    st->busy = usb_printer_job_active() && !s_job_running;     // local test page or scan
    if (!printer_fw_ready_for_jobs()) {
        // Do not advertise Ready, but leave queued submission available. The
        // reason belongs in printer-state-reasons too: without it the printer
        // claims 'none' while its firmware, the resource that renders a job,
        // is not there yet (RFC 8011 5.4.12 interpreter-resource-unavailable).
        snprintf(st->message, sizeof(st->message), "Printer firmware initialization pending");
        add_reason(st, "interpreter-resource-unavailable");
        return;
    }
    bool scanning = usb_scanner_active();
    if (scanning)
        snprintf(st->message, sizeof(st->message), "Scanning");

    // the printer's own status (reasons, message, ink) as its driver reads it
    usb_printer_status_t cs;
    bool have = usb_printer_get_status(&cs);
    if (drv->status)
        drv->status(have ? cs.state : NULL, have ? cs.detail : NULL, have ? cs.data : NULL, st);
    const char *d = have ? cs.detail : "";
    // USB printer class port status: paper empty (not defined for 7/1/4 IPP-over-USB)
    usb_printer_info_t uinfo;
    bool is_ipp_usb = usb_printer_get_info(&uinfo) && uinfo.ipp_usb;
    uint8_t port = 0;
    if (!is_ipp_usb && !usb_printer_job_active() && usb_printer_port_status(&port) == ESP_OK && (port & 0x20) &&
        !strstr(d, "MediaEmpty")) {
        add_reason(st, "media-empty-error");
        snprintf(st->message, sizeof(st->message), "Out of paper");
    }
}

// ---------------------------------------------------------------------------
// job hooks

static int usb_job_open(const printer_driver_t *expected, airprint_stop_fn stop, void *stop_ctx);

static bool internal_heap_ready(size_t min_free, size_t min_largest)
{
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM))
        return true;
    size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (free_int < min_free || largest_int < min_largest) {
        ESP_LOGW(TAG, "low internal RAM (free %u, largest %u; need %u/%u)",
                 (unsigned)free_int, (unsigned)largest_int, (unsigned)min_free, (unsigned)min_largest);
        return false;
    }
    return true;
}

static int job_open(void *ctx)
{
    if (printer_target_is_net()) {
        if (!internal_heap_ready(40 * 1024, 16 * 1024))
            return -1;
        if (web_ota_busy() || net_printer_job_begin() != 0) {
            ESP_LOGW(TAG, "network printer not reachable");
            return -1;
        }
        const printer_driver_t *drv = print_job_active_driver();
        if (!drv || drv != s_cfg.driver) {
            net_printer_job_end(false);
            return -1;
        }
        s_job_is_net = true;
        s_job_running = true;
        return 0;
    }
    return usb_job_open(s_cfg.driver, NULL, NULL);
}

static int usb_job_open(const printer_driver_t *expected, airprint_stop_fn stop, void *stop_ctx)
{
    if (management_restarting() || web_ota_busy()) return -1;
    const printer_driver_t *before = print_job_usb_driver();
    bool use_ipp = before && before->usb_ipp;
    if (use_ipp) {
        usb_printer_info_t info;
        if (!usb_printer_get_info(&info) ||
            usb_ipp_open_wait(info.vid, info.pid, 0, 0, !info.ipp_usb_vendor, stop, stop_ctx) != 0) {
            ESP_LOGW(TAG, "printer not available: IPP-over-USB open failed");
            return -1;
        }
    } else {
        esp_err_t err = stop ? usb_printer_job_begin_wait(stop, stop_ctx) : usb_printer_job_begin();
        if (err != ESP_OK) {
            if (err == ESP_ERR_TIMEOUT && stop) {
                ESP_LOGW(TAG, "timed out waiting for HP firmware initialization");
                return AIRPRINT_OPEN_FW_TIMEOUT;
            }
            ESP_LOGW(TAG, "printer not available: %s", esp_err_to_name(err));
            return -1;
        }
    }
    const printer_driver_t *drv = print_job_usb_driver();
    if (!drv || drv != expected || drv->usb_ipp != use_ipp) {
        if (use_ipp)
            usb_ipp_close();
        else
            usb_printer_job_end(false);
        return -1;
    }
    print_job_reset_sync();
    s_job_is_net = false;
    s_job_is_ipp = use_ipp;
    atomic_store(&s_job_ipp_dirty, false);
    s_job_running = true;
    return 0;
}

static int default_wait_open(void *ctx, const printer_driver_t *expected, airprint_stop_fn stop, void *stop_ctx)
{
    if (stop && stop(stop_ctx)) return -1;
    if (printer_target_is_net()) return expected == s_cfg.driver ? job_open(ctx) : -1;
    return usb_job_open(expected, stop, stop_ctx);
}

static int usb_wait_open(void *ctx, const printer_driver_t *expected, airprint_stop_fn stop, void *stop_ctx)
{
    return usb_job_open(expected, stop, stop_ctx);
}

static int job_write(void *ctx, const uint8_t *data, size_t len)
{
    if (s_job_is_net)
        return net_printer_write(data, len) == 0 ? 0 : -1;
    if (s_job_is_ipp) {
        if (usb_ipp_write(data, len) != 0)
            return -1;
        if (len)
            atomic_store(&s_job_ipp_dirty, true);
        return 0;
    }
    return usb_printer_write(data, len) == ESP_OK ? 0 : -1;
}

static int job_sync(void *ctx, const char *what)
{
    if (s_job_is_net)
        return net_printer_flush() == 0 ? 0 : -1;
    if (s_job_is_ipp) {
        // The driver's job_end may sync and then AirPrint syncs once more with
        // what == NULL; an empty request spool is a successful flush.
        bool pending = atomic_load(&s_job_ipp_dirty);
        atomic_store(&s_job_ipp_dirty, false);
        if (!pending)
            return 0;
        return usb_ipp_sync() == 0 ? 0 : -1;
    }
    return print_job_sync(what);
}

static int job_read(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    if (s_job_is_net)
        return -1;
    return s_job_is_ipp ? usb_ipp_read(buf, cap, timeout_ms)
                        : usb_printer_read(buf, cap, timeout_ms);
}

static void disarm_job_cancel(void)
{
    // Wait out any callback dispatch before relinquishing the backend. A
    // callback dispatched but not yet inside the lock sees no old deadline.
    xSemaphoreTake(s_cancel_lock, portMAX_DELAY);
    s_cancel_deadline = 0;
    esp_timer_stop(s_cancel_timer);
    xSemaphoreGive(s_cancel_lock);
}

static void job_close(void *ctx, bool ok)
{
    if (s_job_is_net) {
        net_printer_job_end_with_hook(!ok, disarm_job_cancel);
    } else if (s_job_is_ipp) {
        // Protocol 4 has no SOFT_RESET: release the transport and job gate.
        disarm_job_cancel();
        usb_ipp_close();
    } else {
        if (!ok && usb_printer_connected())
            ESP_LOGW(TAG, "job failed, resetting printer");
        // Keep the timer armed until the last write/reset finishes, but
        // never let it target the next owner of the device.
        usb_printer_job_end_with_hook(!ok, disarm_job_cancel);
    }
    s_job_running = false;
    s_job_is_net = false;
    s_job_is_ipp = false;
    atomic_store(&s_job_ipp_dirty, false);
}

static void cancel_timeout(void *arg)
{
    xSemaphoreTake(s_cancel_lock, portMAX_DELAY);
    if (s_cancel_deadline && esp_timer_get_time() >= s_cancel_deadline) {
        s_cancel_deadline = 0;
        ESP_LOGW(TAG, "job did not stop, aborting the transfer");
        if (s_job_is_net)
            net_printer_cancel();
        else if (s_job_is_ipp)
            usb_ipp_request_cancel();
        else
            usb_printer_cancel();
    }
    xSemaphoreGive(s_cancel_lock);
}

// The pipeline stops at the next raster line and ejects the sheet. If the
// printer is stuck (no paper), writes block: force-abort after a while.
static void job_cancel(void *ctx)
{
    if (s_job_is_ipp) {
        // Release a blocked HTTP response wait promptly; the transport also
        // cancels the active USB job through usb_printer_cancel().
        usb_ipp_request_cancel();
        return;
    }
    xSemaphoreTake(s_cancel_lock, portMAX_DELAY);
    esp_timer_stop(s_cancel_timer);
    s_cancel_deadline = esp_timer_get_time() + CANCEL_FORCE_MS * 1000LL;
    if (esp_timer_start_once(s_cancel_timer, CANCEL_FORCE_MS * 1000ULL) != ESP_OK)
        s_cancel_deadline = 0;
    xSemaphoreGive(s_cancel_lock);
}

static void job_state(void *ctx, bool printing)
{
    if (s_on_job_state)
        s_on_job_state(printing);
}

static int queue_open(void *ctx, uint32_t id, const printer_driver_t *driver)
{
    return id == PRINTER_QUEUE_USB ? usb_job_open(driver, NULL, NULL) : printer_queues_open(id, driver);
}

static bool release_kept_memory(void *ctx);

static bool queue_get(void *ctx, uint32_t id, airprint_queue_t *out)
{
    if (!printer_queues_get(id, out)) return false;
    out->cfg.port = s_cfg.port;
    out->cfg.web_port = s_cfg.web_port;
    out->cfg.queue_open = queue_open;
    out->cfg.job_state = job_state;
    out->cfg.pdf_spool_bytes = s_cfg.pdf_spool_bytes;
    out->cfg.pdf_memory_bytes = s_cfg.pdf_memory_bytes;
    out->cfg.free_memory = release_kept_memory;
    if (id == PRINTER_QUEUE_USB) {
        out->cfg.get_status = usb_status;
        out->cfg.job_wait_open = usb_wait_open;
        out->cfg.job_write = job_write;
        out->cfg.job_sync = job_sync;
        out->cfg.job_read = job_read;
        out->cfg.job_close = job_close;
        out->cfg.job_cancel = job_cancel;
    }
    return true;
}

static void identify(void *ctx)
{
    ESP_LOGI(TAG, "Identify-Printer");
    status_led_identify();
}

// ---------------------------------------------------------------------------
// MODE=dev backend: a printer that accepts everything and prints nothing

static void dev_get_status(void *ctx, airprint_status_t *st)
{
    st->connected = true;
    snprintf(st->message, sizeof(st->message), "Dev mode: jobs are not printed");
    st->nsupplies = 2;
    st->supply[0].name = "Black";
    st->supply[0].color = "#000000";
    st->supply[0].level = 80;
    st->supply[1].name = "Color";
    st->supply[1].color = "#00FFFF#FF00FF#FFFF00";
    st->supply[1].level = 30;
}

static int dev_job_open(void *ctx)
{
    if (management_restarting() || s_job_running || s_dev_scanning)
        return -1;
    s_cap = sbuf_acquire(SBUF_PRINT, &s_cap_size);     // NULL: CRC only
    s_cap_len = 0;
    s_cap_truncated = false;
    s_dev_crc = 0;
    s_dev_t0 = esp_timer_get_time();
    s_job_running = true;
    if (s_cap)
        ESP_LOGI(TAG, "dev job started (capture buffer %u KB)", (unsigned)(s_cap_size / 1024));
    else
        ESP_LOGI(TAG, "dev job started (capture buffer in use or missing: CRC only)");
    return 0;
}

static int dev_job_write(void *ctx, const uint8_t *data, size_t len)
{
    s_dev_crc = bjl_crc32(s_dev_crc, data, len);
    if (s_cap && s_cap_len + len <= s_cap_size) {
        memcpy(s_cap + s_cap_len, data, len);
        s_cap_len += len;
    } else {
        s_cap_truncated = true;
        s_cap_len += s_cap ? 0 : len;
    }
    return 0;
}

static int dev_job_sync(void *ctx, const char *what)
{
    ESP_LOGI(TAG, "dev: %s", what ? what : "flush printer stream");
    return 0;
}

static void dev_job_close(void *ctx, bool ok)
{
    if (s_cap)
        sbuf_release(SBUF_PRINT, s_cap_truncated ? 0 : s_cap_len);
    s_job_running = false;
    ESP_LOGI(TAG, "DEV job done: %u bytes of printer data, crc32 %08lx, %lld ms%s%s", (unsigned)s_cap_len,
             (unsigned long)s_dev_crc, (long long)((esp_timer_get_time() - s_dev_t0) / 1000),
             s_cap_truncated ? ", capture truncated" : "", ok ? "" : ", job failed");
    if (s_cap && !s_cap_truncated)
        ESP_LOGI(TAG, "download: curl -o last-job.prn http://<this IP>/dev/last-job.prn");
    ESP_LOGI(TAG, "internal RAM free %u (min %u), PSRAM free %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

#ifndef LAN_TOKEN
#define LAN_TOKEN ""
#endif

static bool scan_last_jpg_has_id(const char *path)
{
    const char *q = strchr(path, '?');
    if (!q)
        return false;
    for (const char *p = q + 1; *p && *p != '#';) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strcspn(p, "#");
        if (len > 3 && !memcmp(p, "id=", 3) && p[3] != '&' && p[3] != '#')
            return true;
        if (!amp)
            break;
        p = amp + 1;
    }
    return false;
}

static bool protected_scan_route(const char *method, const char *path)
{
    if (!LAN_TOKEN[0])
        return false;
    size_t n = strcspn(path, "?#");
    if (!strcmp(method, "POST") &&
        ((n == 10 && !memcmp(path, "/scan/last", 10)) || (n == 12 && !memcmp(path, "/scan/cancel", 12))))
        return true;
    if ((!strcmp(method, "GET") || !strcmp(method, "HEAD")) &&
        n == 16 && !memcmp(path, "/scan/stream.jpg", 16))
        return true;
    return false;
}

static bool scan_last_jpg_requires_token(airprint_http_t *h, const char *method, const char *path)
{
    if (!LAN_TOKEN[0])
        return false;
    size_t n = strcspn(path, "?#");
    if ((strcmp(method, "GET") && strcmp(method, "HEAD")) || n != 14 || memcmp(path, "/scan/last.jpg", 14))
        return false;
    if (admin_session_valid(airprint_http_admin_session(h)) || scan_last_jpg_has_id(path))
        return false;
    return true;
}

static void url_decode_field(const char *src, char *dst, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; src[i] && o + 1 < cap; ++i) {
        if (src[i] == '+') {
            dst[o++] = ' ';
        } else if (src[i] == '%' && isxdigit((unsigned char)src[i + 1]) && isxdigit((unsigned char)src[i + 2])) {
            char hex[3] = {src[i + 1], src[i + 2], 0};
            dst[o++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else {
            dst[o++] = src[i];
        }
    }
    dst[o] = 0;
}

// Setup page on the main web (both the AP and, once provisioned, the LAN),
// reusing the portal's own page chrome and CSS.
static void setup_reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
}

bool airprint_enter_setup(void)
{
    static atomic_bool requested;
    if (management_restarting() || web_ota_busy() || s_job_running || s_dev_scanning ||
        usb_printer_job_active() || net_printer_job_active() || scan_service_active() ||
        atomic_exchange(&requested, true)) return false;
    if (wifi_request_setup() == ESP_OK &&
        xTaskCreate(setup_reboot_task, "setup_reboot", 2048, NULL, 5, NULL) == pdPASS) return true;
    atomic_store(&requested, false);
    return false;
}

static void setup_stream(airprint_http_t *h, const char *const *fragments, size_t count)
{
    if (airprint_http_stream_begin(h, "text/html; charset=utf-8", "Cache-Control: no-store\r\n") < 0) return;
    for (size_t i = 0; i < count; ++i) {
        if (*fragments[i] && airprint_http_stream_write(h, fragments[i], strlen(fragments[i])) < 0) {
            airprint_http_stream_abort(h);
            return;
        }
    }
    airprint_http_stream_end(h);
}

static void setup_page(airprint_http_t *h)
{
    // Stream immutable fragments. The SSID list is fetched only on demand.
    // Use field name "csrf" (not "token") so wifi_picker.html keeps /setup/scan.
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1], csrf_field[96];
    management_copy_csrf(csrf);
    snprintf(csrf_field, sizeof csrf_field, "<input type=hidden name=csrf value=%s>", csrf);
    if (!wifi_setup_active()) {
        const char *lan_parts[] = {
            wifi_portal_page_head(), wifi_portal_page_shell(),
            "<h1>切换无线网络</h1><p>设备当前已连接局域网。点击下方按钮将重启并开启 OnePrint 配网热点，连接热点后再选择新的 2.4 GHz Wi-Fi 并输入密码。</p>"
            "<form action=/setup/connect method=post autocomplete=off>",
            csrf_field,
            "<input type=hidden name=enter value=1><button>重启进入配网模式</button></form>"
            "<hr><a href=\"" WIFI_WORKBENCH_PATH "\">返回工作台</a>",
            wifi_portal_page_foot()
        };
        setup_stream(h, lan_parts, sizeof lan_parts / sizeof lan_parts[0]);
        wifi_setup_clear(csrf, sizeof csrf);
        wifi_setup_clear(csrf_field, sizeof csrf_field);
        return;
    }
    const char *parts[] = {
        wifi_portal_page_head(), wifi_portal_page_shell(),
        "<h1>连接无线网络</h1><p>选择设备要加入的 2.4 GHz Wi-Fi。</p>"
        "<form action=/setup/connect method=post autocomplete=off>",
        csrf_field,
        wifi_picker_html,
        "<label for=pw>Wi-Fi 密码</label><input id=pw name=password type=password maxlength=64 aria-describedby=hint>"
        "<small id=hint>开放网络无需密码。</small><button>连接并保存</button></form>"
        "<hr><a href=\"" WIFI_WORKBENCH_PATH "\">进入工作台</a>",
        wifi_portal_page_foot()
    };
    setup_stream(h, parts, sizeof parts / sizeof parts[0]);
    wifi_setup_clear(csrf, sizeof csrf);
    wifi_setup_clear(csrf_field, sizeof csrf_field);
}

// A separate GET survives reloads without resubmitting credentials. HEAD
// polls just the state while APSTA may briefly change radio channels.
static const char setup_wait[] =
    "<h1>正在连接 Wi-Fi</h1><p id=progress role=status>正在获取内网 IP，请保持连接 OnePrint 热点。</p>"
    "<a href=/setup/result>查看连接结果</a>"
    "<script>(function(){var end=Date.now()+45000;"
    "function check(){if(Date.now()>end){document.getElementById('progress').textContent="
    "'暂时无法读取结果。请确认仍连接 OnePrint 热点，再查看连接结果。';return;}"
    "var x=new XMLHttpRequest();x.open('HEAD','/setup/result');x.timeout=3500;"
    "x.onloadend=function(){if(x.status===200)location.replace('/setup/result');else setTimeout(check,900)};"
    "x.send()}setTimeout(check,1000)})()</script>";

static void setup_result_page(airprint_http_t *h, bool probe)
{
    bool pending = wifi_portal_connecting();
    if (probe) {
        airprint_http_send_ex(h, pending ? "202 Accepted" : "200 OK", "text/plain",
                              "Cache-Control: no-store\r\n", "", 0);
        return;
    }
    const char *ip = wifi_portal_saved_ip();
    char meta[112] = "", success[WIFI_SUCCESS_HTML_CAP];
    const char *content;
    if (ip) {
        snprintf(meta, sizeof meta, "<noscript><meta http-equiv=refresh content='2;url=http://%s/'></noscript>", ip);
        wifi_portal_success_html(success, sizeof success, ip);
        content = success;
    } else if (pending) {
        snprintf(meta, sizeof meta, "<noscript><meta http-equiv=refresh content=2></noscript>");
        content = setup_wait;
    } else {
        content = "<h1>未完成配网</h1><p role=alert>未能确认连接。请检查 Wi-Fi 密码、信号和路由器地址分配。</p>"
                  "<a href=/setup>返回配网重试</a>";
    }
    const char *fragments[] = {wifi_portal_page_head(), meta, wifi_portal_page_shell(), content, wifi_portal_page_foot()};
    setup_stream(h, fragments, sizeof fragments / sizeof fragments[0]);
}

static void setup_send_html(airprint_http_t *h, const char *status, const char *msg)
{
    const char *head = wifi_portal_page_head(), *shell = wifi_portal_page_shell(), *foot = wifi_portal_page_foot();
    size_t need = strlen(head) + strlen(shell) + strlen(msg) + strlen(foot) + 1;
    char *body = malloc(need);
    if (body) {
        int written = snprintf(body, need, "%s%s%s%s", head, shell, msg, foot);
        airprint_http_send_ex(h, status, "text/html; charset=utf-8",
                              "Cache-Control: no-store\r\n", body, written > 0 ? (size_t)written : 0);
        free(body);
    } else {
        airprint_http_send_ex(h, status, "text/html; charset=utf-8",
                              "Cache-Control: no-store\r\n", msg, strlen(msg));
    }
}

static bool setup_http(airprint_http_t *h, const char *method, const char *path)
{
    // The AP remains up after joining a router. Stop redirecting as soon
    // as the trial has been saved, including the success-page grace period.
    bool active = wifi_setup_active();
    bool saved = active && wifi_portal_saved_ip() != NULL;
    const char *landing = wifi_setup_home_redirect(method, path, active, saved,
                                                  active && wifi_portal_connecting());
    if (landing) {
        char headers[112];
        snprintf(headers, sizeof headers, "Location: http://" WIFI_SETUP_IP "%s\r\nCache-Control: no-store\r\n", landing);
        airprint_http_send_ex(h, "302 Found", "text/plain", headers, "", 0);
        return true;
    }
    size_t plen = strcspn(path, "?#");
    bool is_setup = plen == 6 && !memcmp(path, "/setup", 6);
    bool is_result = plen == 13 && !memcmp(path, "/setup/result", 13);
    bool is_scan = plen == 11 && !memcmp(path, "/setup/scan", 11);
    bool is_scan_status = plen == 18 && !memcmp(path, "/setup/scan-status", 18);
    bool is_connect = plen == 14 && !memcmp(path, "/setup/connect", 14);
    if (!is_setup && !is_result && !is_scan && !is_scan_status && !is_connect)
        return false;

    bool json_route = is_scan || is_scan_status;
    if (!management_local_authority(h) || (!strcmp(method, "POST") && airprint_http_cross_site(h))) {
        airprint_http_close_after_response(h);
        if (json_route) {
            static const char bad[] = "{\"error\":\"invalid_host\"}";
            airprint_http_send_ex(h, "403 Forbidden", "application/json", "Cache-Control: no-store\r\n", bad, sizeof(bad) - 1);
        } else {
            setup_send_html(h, "403 Forbidden", "<h1>请求被拒绝</h1><p role=alert>请直接通过设备局域网 IP 或本机配网地址访问。</p>");
        }
        return true;
    }
    if (!active && admin_state() != ADMIN_OPEN && !admin_session_valid(airprint_http_admin_session(h))) {
        airprint_http_close_after_response(h);
        if (json_route) {
            static const char req[] = "{\"error\":\"admin_required\"}";
            airprint_http_send_ex(h, "401 Unauthorized", "application/json", "Cache-Control: no-store\r\n", req, sizeof(req) - 1);
        } else {
            setup_send_html(h, "401 Unauthorized",
                            "<h1>需要管理员登录</h1><p role=alert>设备已启用管理员保护，请先进入工作台登录后再切换 Wi-Fi。</p>"
                            "<a href=\"" WIFI_WORKBENCH_PATH "\">前往工作台登录</a>");
        }
        return true;
    }

    if ((!strcmp(method, "GET") || !strcmp(method, "HEAD")) && is_result) {
        setup_result_page(h, !strcmp(method, "HEAD"));
        return true;
    }
    if ((!strcmp(method, "GET") || !strcmp(method, "HEAD")) && is_setup) {
        if (!strcmp(method, "HEAD"))
            airprint_http_send_ex(h, "200 OK", "text/html; charset=utf-8", "Cache-Control: no-store\r\n", "", 0);
        else
            setup_page(h);
        return true;
    }
    if (!strcmp(method, "POST") && is_scan) {
        esp_err_t err = wifi_portal_request_scan(!wifi_setup_active());
        const char *status = err == ESP_OK ? "202 Accepted" :
                             err == ESP_ERR_TIMEOUT ? "429 Too Many Requests" : "503 Service Unavailable";
        const char *response = err == ESP_OK ? "{\"state\":\"pending\"}" : "{\"state\":\"error\"}";
        airprint_http_send(h, status, "application/json", response, strlen(response));
        return true;
    }
    if (!strcmp(method, "GET") && is_scan_status) {
        char json[WIFI_SCAN_JSON_CAP];
        size_t len = wifi_portal_scan_json(json, sizeof json);
        airprint_http_send_ex(h, len ? "200 OK" : "500 Internal Server Error",
                              "application/json; charset=utf-8", "Cache-Control: no-store\r\n", json, len);
        return true;
    }
    if (!strcmp(method, "POST") && is_connect) {
        char raw[768] = {0};
        int n = airprint_http_read_body(h, raw, sizeof raw - 1);
        if (n < 0) n = 0;
        raw[n] = 0;
        wifi_setup_credentials_t credentials = {0};
        char supplied_csrf[WIFI_SETUP_TOKEN_BYTES + 4] = {0};
        bool enter_only = false;
        for (char *p = raw; p && *p;) {
            char *amp = strchr(p, '&');
            if (amp) *amp = 0;
            char *eq = strchr(p, '=');
            if (eq) {
                *eq = 0;
                if (!strcmp(p, "ssid") && eq[1])
                    url_decode_field(eq + 1, credentials.ssid, sizeof credentials.ssid);
                else if (!strcmp(p, "password"))
                    url_decode_field(eq + 1, credentials.password, sizeof credentials.password);
                else if (!strcmp(p, "csrf") && eq[1])
                    url_decode_field(eq + 1, supplied_csrf, sizeof supplied_csrf);
                else if (!strcmp(p, "enter") && eq[1])
                    enter_only = !strcmp(eq + 1, "1");
            }
            p = amp ? amp + 1 : NULL;
        }
        char expected_csrf[WIFI_SETUP_TOKEN_BYTES + 1];
        management_copy_csrf(expected_csrf);
        bool csrf_ok = supplied_csrf[0] != 0 && airprint_token_matches(expected_csrf, supplied_csrf);
        wifi_setup_clear(supplied_csrf, sizeof supplied_csrf);
        wifi_setup_clear(expected_csrf, sizeof expected_csrf);
        if (!csrf_ok) {
            wifi_setup_clear(&credentials, sizeof credentials);
            wifi_setup_clear(raw, sizeof raw);
            airprint_http_close_after_response(h);
            setup_send_html(h, "403 Forbidden", "<p role=alert>表单校验已失效，请重新打开配网页面提交。</p><a href=/setup>返回配网</a>");
            return true;
        }
        bool ok = wifi_setup_valid(&credentials);
        bool accepted = active && ok && wifi_portal_submit_manual(&credentials);
        wifi_setup_clear(&credentials, sizeof credentials);
        wifi_setup_clear(raw, sizeof raw);
        if (accepted || (active && ok && (wifi_portal_connecting() || wifi_portal_saved_ip()))) {
            airprint_http_send_ex(h, "303 See Other", "text/plain",
                                  "Location: /setup/result\r\nCache-Control: no-store\r\n", "", 0);
            return true;
        }
        const char *msg;
        if (!active && (enter_only || ok)) {
            // Normal mode requires the existing setup boot to start the provisioning loop.
            ok = airprint_enter_setup();
            msg = ok ? "<h1>正在进入配网模式</h1><p>请连接 OnePrint 热点，打开 <a href='http://" WIFI_SETUP_IP "/setup'>" WIFI_SETUP_IP "</a> 后重新选择 Wi-Fi。</p>"
                     : "<p>无法进入配网模式。</p><a href=/setup>返回重试</a>";
        } else {
            msg = "<p>请检查网络名称和密码。开放网络请留空密码。</p><a href=/setup>返回重试</a>";
        }
        setup_send_html(h, ok ? "202 Accepted" : "400 Bad Request", msg);
        return true;
    }
    airprint_http_send_ex(h, "405 Method Not Allowed", "text/plain", "Cache-Control: no-store\r\n", "", 0);
    return true;
}
static bool web_dispatch(airprint_http_t *h, const char *method, const char *path)
{
    return setup_http(h, method, path) ||
           management_http(h, method, path) || printer_target_http(h, method, path) || scan_target_http(h, method, path) ||
           printer_fw_http(h, method, path) || usb_diag_http(h, method, path) ||
           print_job_usb_status_http(h, method, path) ||
           web_ota_http(h, method, path) || scan_service_http(h, method, path) ||
           events_http(h, method, path) || webui_http(h, method, path);
}

// Which HTTP paths may write NVS or flash? They must not run on a PSRAM
// connection stack: the ESP-IDF cache-disable assert requires an internal
// stack for the duration of the flash operation.
static bool http_touches_flash(const char *path)
{
    size_t n = strcspn(path, "?#");
    return (n == 14 && !memcmp(path, "/setup/connect", 14)) ||
           !strncmp(path, "/api/settings/", 14) ||
           (n >= 19 && !memcmp(path, "/api/printer-target", 19) && (n == 19 || path[19] == '/')) ||
           (n >= 16 && !memcmp(path, "/api/scan-target", 16) && (n == 16 || path[16] == '/')) ||
           (n >= 15 && !memcmp(path, "/api/printer-fw", 15) && (n == 15 || path[15] == '/')) ||
           (n == 15 && !memcmp(path, "/api/cups-print", 15));
}

typedef struct {
    airprint_http_t *h;
    const char *method;
    const char *path;
    bool handled;
} internal_http_t;

static void *internal_http_thread(void *arg)
{
    internal_http_t *job = arg;
    job->handled = web_dispatch(job->h, job->method, job->path);
    return NULL;
}

static bool web_http(airprint_http_t *h, const char *method, const char *path)
{
    if ((protected_scan_route(method, path) || scan_last_jpg_requires_token(h, method, path)) &&
        !airprint_token_matches(LAN_TOKEN, airprint_http_auth_token(h))) {
        airprint_http_send_ex(h, "401 Unauthorized", "text/plain; charset=utf-8",
                              "WWW-Authenticate: Bearer realm=\"ESPPrint\"\r\nCache-Control: no-store\r\n",
                              "Unauthorized", 12);
        return true;
    }
    // Raw flash/partition reads (/api/printer-fw reads the prn_fw partition)
    // and every flash write must run on an internal stack. NVS-only reads are
    // safe on the PSRAM connection stack and must not compete for internal RAM.
    size_t plen = strcspn(path, "?#");
    bool internal = plen >= 15 && !memcmp(path, "/api/printer-fw", 15) && (plen == 15 || path[15] == '/');
    if (!internal) {
        bool write = strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0;
        internal = write && http_touches_flash(path);
        if (internal && plen == 15 && !memcmp(path, "/api/cups-print", 15)) {
            const char *ct = airprint_http_content_type(h);
            if (ct && !strcmp(ct, "application/x-oneprint-cups-pdf"))
                internal = false; // PDF upload reads NVS readonly and runs TLS (needs 16 KB stack)
        }
    }
    if (!internal || !heap_caps_get_total_size(MALLOC_CAP_SPIRAM))
        return web_dispatch(h, method, path);
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.stack_alloc_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    internal_http_t job = {.h = h, .method = method, .path = path, .handled = false};
    pthread_t th;
    pthread_attr_t attr;
    bool created = false;
    bool settings = !strncmp(path, "/api/settings/", 14);
    if (esp_pthread_set_cfg(&cfg) == ESP_OK && pthread_attr_init(&attr) == 0) {
        if (pthread_attr_setstacksize(&attr, 12 * 1024) == 0) {
            // Wait only for a worker slot, never replay a settings write.
            for (unsigned n = 0; ; ++n) {
                int err = pthread_create(&th, &attr, internal_http_thread, &job);
                if (!err) { created = true; break; }
                if (!settings || n == 8 || (err != ENOMEM && err != EAGAIN)) break;
                vTaskDelay(pdMS_TO_TICKS(200));
                if (airprint_http_peer_closed(h)) break;
            }
        }
        pthread_attr_destroy(&attr);
    }
    if (!created) {
        ESP_LOGW(TAG, "internal HTTP worker unavailable, largest internal block %u, path %s",
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), path);
        if (settings) management_note_worker_failure();
        static const char busy[] = "{\"error\":\"busy\"}";
        airprint_http_send_ex(h, "503 Service Unavailable", "application/json",
                              "Cache-Control: no-store\r\n", busy, sizeof(busy) - 1);
        return true;
    }
    pthread_join(th, NULL);
    return job.handled;
}

static bool dev_http(void *ctx, airprint_http_t *h, const char *method, const char *path)
{
    if (strcmp(path, "/dev/last-job.prn") != 0)
        return web_http(h, method, path);
    size_t len;
    const uint8_t *data = sbuf_read_begin(SBUF_PRINT, &len);
    if (!data)
        return false;
    airprint_http_send(h, "200 OK", "application/octet-stream", data, len);
    sbuf_read_end();
    return true;
}

#ifndef PRINTSERVER_NO_USB
static bool dev_scan_available(void *ctx)
{
    return true;
}

static int dev_scan_open(void *ctx)
{
    if (management_restarting() || s_job_running)
        return -1;
    s_dev_scanning = true;
    return 0;
}

static void dev_scan_close(void *ctx)
{
    if (s_fake_scanner.errors)
        ESP_LOGW(TAG, "emulated scanner: %d protocol violations, first: %s", s_fake_scanner.errors,
                 s_fake_scanner.error);
    s_dev_scanning = false;
}
#endif

// ---------------------------------------------------------------------------
// scanner

static bool scan_available(void *ctx)
{
    if (scan_target_is_net())
        return net_scan_configured();
    return print_job_usb_scan_model() != NULL;
}

static void scan_usb_diag(unsigned *ep, bool *reconnect)
{
    if (scan_target_is_net()) {
        *ep = 0;
        *reconnect = false;
        return;
    }
    *ep = usb_scanner_last_endpoint();
    *reconnect = usb_scanner_needs_reconnect();
}

static int scan_open_common(void *ctx, airprint_stop_fn stop, void *stop_ctx)
{
    if (management_restarting() || web_ota_busy()) return -1;
    if (scan_target_is_net()) {
        if (!net_scan_configured() || !internal_heap_ready(48 * 1024, 16 * 1024))
            return -1;
        atomic_store(&s_scan_is_net, true);
        return 0;
    }
    if (!scan_available(ctx))
        return -1;
    esp_err_t err = stop ? usb_scanner_begin_wait(stop, stop_ctx) : usb_scanner_begin();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scanner not available: %s", esp_err_to_name(err));
        return -1;
    }
    // Re-check with the USB slot held, in case the device or mode changed at open.
    if (scan_target_is_net() || !scan_available(ctx)) {
        usb_scanner_end();
        return -1;
    }
    atomic_store(&s_scan_is_net, false);
    return 0;
}

static int scan_open(void *ctx) { return scan_open_common(ctx, NULL, NULL); }

static int scan_wait_open(void *ctx, airprint_stop_fn stop, void *stop_ctx)
{
    return scan_open_common(ctx, stop, stop_ctx);
}

static void scan_close(void *ctx)
{
    if (atomic_exchange(&s_scan_is_net, false))
        return;
    usb_scanner_end();
}

static int scan_io_result(int r)
{
    return r >= 0 ? r : r == USB_SCAN_TIMEOUT ? PIXMA_ETIMEDOUT : PIXMA_EIO;
}

static int scan_write(void *ctx, const uint8_t *data, size_t len, int timeout_ms)
{
    return scan_io_result(usb_scanner_write(data, len, (uint32_t)timeout_ms));
}

static int scan_read(void *ctx, uint8_t *buf, size_t len, int timeout_ms)
{
    return scan_io_result(usb_scanner_read(buf, len, (uint32_t)timeout_ms));
}

static void scan_unsynced(void *ctx)
{
    usb_scanner_mark_unsynced();
}

static int scan_read_interrupt(void *ctx, uint8_t *buf, size_t len, int timeout_ms)
{
    return scan_io_result(usb_scanner_read_interrupt(buf, len, (uint32_t)timeout_ms));
}

static uint64_t scan_now_ms(void *ctx)
{
    return (uint64_t)esp_timer_get_time() / 1000;
}

static int scan_brother_session(void *ctx, uint8_t request, uint8_t reply[5])
{
    return scan_io_result(usb_scanner_brother_session(request, reply));
}

static bool scan_escl_available(void *ctx)
{
    // The Brother USB path and external network eSCL scanners must not be
    // advertised as a Canon eSCL AirScan bridge.
    return !scan_target_is_net() && !usb_scanner_is_brother();
}

static bool scan_hp_escl(void *ctx)
{
    (void)ctx;
    return !scan_target_is_net() && usb_scanner_is_hp_escl();
}

static bool scan_is_jpeg_source(void *ctx)
{
    (void)ctx;
    return atomic_load(&s_scan_is_net) || usb_scanner_is_hp_escl();
}

static int scan_acquire_jpeg(void *ctx, const pixma_params_t *params, bool gray,
                             int (*emit)(void *u, const uint8_t *data, size_t len), void *emit_u,
                             void (*phase)(void *u, const char *name), void *phase_u,
                             volatile bool *cancel)
{
    (void)ctx;
    if (!atomic_load(&s_scan_is_net)) {
#ifdef PRINTSERVER_NO_USB
        return PIXMA_EIO;
#else
        if (!usb_scanner_is_hp_escl()) return PIXMA_EIO;
        const pixma_io_t hp = {.read = scan_read, .write = scan_write, .sleep_ms = s_scan_cfg.io.sleep_ms,
                               .now_ms = scan_now_ms, .phase = phase, .ctx = phase_u, .unsynced = scan_unsynced};
        return hp_usb_escl_scan(&hp, params, gray, emit, emit_u, cancel);
#endif
    }
    return net_scan_acquire_jpeg(params, gray, emit, emit_u, phase, phase_u, cancel);
}

static int scan_acquire_rgb(const pixma_io_t *io, const pixma_params_t *params, pixma_line_fn line,
                            void *user, volatile bool *cancel)
{
#ifdef PRINTSERVER_NO_USB
    (void)io; (void)params; (void)line; (void)user; (void)cancel;
    (void)scan_read_interrupt; (void)scan_brother_session; (void)scan_now_ms; (void)scan_unsynced;
    return PIXMA_EIO;
#else
    if (usb_scanner_is_brother()) {
        const brother_scan_io_t br = {.bulk = *io, .session = scan_brother_session, .rejected = usb_diag_brother_rejected, .stalled = usb_diag_brother_wait};
        return brother_scan(&br, params, line, user, cancel);
    }
    pixma_io_t pixma = *io;
    if (usb_scanner_has_interrupt())
        pixma.read_interrupt = scan_read_interrupt;
    pixma.now_ms = scan_now_ms;
    pixma.unsynced = scan_unsynced;
    return pixma_scan(&pixma, params, line, user, cancel);
#endif
}

static void scan_sleep(void *ctx, int ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static bool http_handler(void *ctx, airprint_http_t *h, const char *method, const char *path)
{
    return web_http(h, method, path);
}

// Most of the PSRAM, for scans (and the dev mode print capture). It is taken
// when a job needs it and given back when it holds nothing, so a PDF print can
// use the same memory while no scan is running.
static uint8_t *shared_buf_alloc(size_t want, size_t *got, void *ctx)
{
    (void)ctx;
    if (!heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) {
        // On PSRAM-less targets (ESP32-WROOM-32), allow bounded <= 36 KiB transient
        // print/CUPS blocks only when >= 48 KiB contiguous internal RAM remains.
        const size_t max_internal_sbuf = 36 * 1024;
        const size_t min_internal_headroom = 48 * 1024;
        size_t largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (want > 0 && want <= max_internal_sbuf && largest_int >= want + min_internal_headroom) {
            uint8_t *ibuf = heap_caps_malloc(want, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            *got = ibuf ? want : 0;
            return ibuf;
        }
        *got = 0;
        return NULL;
    }
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    size_t size = largest > PSRAM_RESERVE + SHARED_BUF_MIN ? largest - PSRAM_RESERVE : 0;
    // Keep room for TLS and the printer encoder. Never fall back to internal RAM.
    if (want) {
        const size_t reserve = 2 * 1024 * 1024;
        size_t available = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        if (want > 4 * 1024 * 1024 || want > size || available < reserve + want)
            size = 0;
        else
            size = want;
    }
    uint8_t *buf = size ? heap_caps_malloc(size, MALLOC_CAP_SPIRAM) : NULL;
    *got = buf ? size : 0;
    if (buf)
        ESP_LOGI(TAG, "shared buffer: %u KB of PSRAM (%u KB PSRAM left)", (unsigned)(size / 1024),
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    else
        ESP_LOGW(TAG, "no PSRAM for the shared buffer");
    return buf;
}

static void shared_buf_free(uint8_t *data, void *ctx)
{
    (void)ctx;
    heap_caps_free(data);
}

// Asked before a PDF is buffered: a scan that is only kept for download can go.
static bool release_kept_memory(void *ctx)
{
    (void)ctx;
    return sbuf_drop_kept();
}

// application/pdf is spooled and rendered in memory, which needs PSRAM. Without
// it PDF is neither accepted nor advertised.
static size_t pdf_spool_limit(void)
{
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) >= 4 * 1024 * 1024 ? PDF_SPOOL_BYTES : 0;
}

// ---------------------------------------------------------------------------

// The printer and scanner services of the current driver
static esp_err_t announce(const char *hostname)
{
    esp_err_t err = ESP_OK;
    const printer_driver_t *drv = s_cfg.driver;
    bool has_printer = (strcmp(MODE, "dev") == 0) || cloud_system_active() || (print_job_active_driver() != NULL);
    bool scan = scan_available(NULL) && (strcmp(MODE, "dev") == 0 || scan_escl_available(NULL));
    char adminurl[96];
    snprintf(adminurl, sizeof(adminurl), "http://%s.local/", hostname);
    if (has_printer && drv) {
        char product[sizeof s_usb_mdl[0] + 2], urf[64];
        const bool sys = cloud_system_active();
        const printer_driver_t *usb_drv = print_job_usb_driver();
        const bool color = sys ? (usb_drv ? usb_drv->color : true) : drv->color;
        int duplex = sys ? 0 : printer_driver_duplex(drv, s_cfg.printer_id);
        const char *mfg = s_usb_mfg[s_device_id_cur][0] ? s_usb_mfg[s_device_id_cur] : drv->usb_mfg;
        const char *mdl = s_usb_mdl[s_device_id_cur][0] ? s_usb_mdl[s_device_id_cur] : drv->usb_mdl;
        snprintf(product, sizeof(product), "(%s)", mdl);
        if (sys)
            snprintf(urf, sizeof(urf), "V1.4,CP1,W8%s,RS300-600,MT1,PQ3-4-5", color ? ",SRGB24" : "");
        else
            printer_driver_urf(drv, duplex, urf, sizeof(urf));
        // Bonjour Printing / AirPrint TXT record.
        // espressif/mdns prepends each item onto its internal TXT linked list,
        // so list items in reverse wire order to emit txtvers=1 first (RFC 6763 6.5).
        mdns_txt_item_t txt[] = {
            {"Fax", "F"},
            {"Scan", scan ? "T" : "F"},    // the eSCL scanner below, same UUID
            {"TBCP", "F"},
            {"Binary", "T"},
            {"Transparent", "T"},
            {"air", "none"},
            {"usb_MDL", mdl},
            {"usb_MFG", mfg},
            {"PaperMax", "<legal-A4"},     // up to A4
            {"kind", "document"},
            {"Copies", "F"},
            {"Duplex", duplex ? "T" : "F"},
            {"Color", color ? "T" : "F"},
            {"UUID", s_uuid},
            {"URF", urf},
            {"pdl", AIRPRINT_PDL},
            {"priority", "50"},
            {"adminurl", adminurl},
            {"note", ""},
            {"product", product},
            {"ty", s_cfg.make_model},
            {"rp", "ipp/print"},
            {"qtotal", "1"},
            {"txtvers", "1"},
        };
        err = mdns_service_add(s_cfg.name, "_ipp", "_tcp", IPP_PORT, txt, sizeof(txt) / sizeof(txt[0]));
        if (err != ESP_OK)
            return err;
        // "_universal" is what iOS looks for; "_print" is IPP Everywhere
        mdns_service_subtype_add_for_host(s_cfg.name, "_ipp", "_tcp", NULL, "_universal");
        mdns_service_subtype_add_for_host(s_cfg.name, "_ipp", "_tcp", NULL, "_print");

        // _printer._tcp denotes LPD. Advertising it on the IPP socket lets
        // multi-protocol clients pick a transport this bridge cannot speak.
    }

    if (!scan) {
        if (has_printer)
            ESP_LOGI(TAG, "announced \"%s\" as %s.local:%d", s_cfg.name, hostname, IPP_PORT);
        return ESP_OK;
    }
    const char *scan_model = strcmp(MODE, "dev") != 0 ? print_job_usb_scan_model() : NULL;
    if (!scan_model)
        scan_model = s_cfg.make_model;
    // eSCL scanner (AirScan): macOS Image Capture / Preview, sane-airscan, Windows.
    // Reverse order so espressif/mdns emits txtvers=1 first on the wire.
    char icon[96];
    snprintf(icon, sizeof(icon), "http://%s.local/icon.png", hostname);
    mdns_txt_item_t scan_txt[] = {
        {"representation", icon},
        {"adminurl", adminurl},
        {"UUID", s_uuid},
        {"duplex", "F"},
        {"is", "platen"},
        {"cs", "color,grayscale"},
        {"pdl", "image/jpeg"},
        {"note", ""},
        {"ty", scan_model},
        {"rs", "eSCL"},
        {"vers", "2.0"},
        {"txtvers", "1"},
    };
    err = mdns_service_add(s_cfg.name, "_uscan", "_tcp", WEB_PORT, scan_txt, sizeof(scan_txt) / sizeof(scan_txt[0]));
    if (err != ESP_OK)
        ESP_LOGW(TAG, "cannot announce the scanner: %s", esp_err_to_name(err));
    ESP_LOGI(TAG, "announced \"%s\" as %s.local:%d", s_cfg.name, hostname, IPP_PORT);
    return ESP_OK;
}

static esp_err_t start_mdns(const char *hostname)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK)
        return err;
    ESP_RETURN_ON_ERROR(mdns_hostname_set(hostname), TAG, "mDNS hostname");
    return mdns_instance_name_set(s_cfg.name);
}

// What IPP, eSCL and mDNS say the printer is. Other tasks read these while
// they change: each pointer is written whole, and the device id that was
// replaced stays valid until the next change.
static void sanitize_id_token(char *dst, size_t cap, const char *src, const char *fallback)
{
    size_t w = 0;
    if (src) {
        while (*src == ' ') src++;
        for (const char *p = src; *p && w + 1 < cap; ++p) {
            unsigned char c = (unsigned char)*p;
            if (c >= 0x20 && c <= 0x7e && c != ';')
                dst[w++] = (char)c;
        }
        while (w > 0 && dst[w - 1] == ' ')
            w--;
    }
    if (!w && fallback) {
        snprintf(dst, cap, "%s", fallback);
        return;
    }
    dst[w] = 0;
}

static bool ieee1284_token(const char *id, const char *k1, const char *k2, char *dst, size_t cap)
{
    if (!id || !id[0]) return false;
    const char *p = id;
    while (*p) {
        while (*p == ';' || *p == ' ') p++;
        const char *colon = strchr(p, ':');
        const char *semi = strchr(p, ';');
        const char *end = semi ? semi : p + strlen(p);
        if (colon && colon < end) {
            size_t klen = (size_t)(colon - p);
            if ((k1 && strlen(k1) == klen && !strncasecmp(p, k1, klen)) ||
                (k2 && strlen(k2) == klen && !strncasecmp(p, k2, klen))) {
                char tmp[64];
                size_t vlen = (size_t)(end - (colon + 1));
                if (vlen >= sizeof(tmp)) vlen = sizeof(tmp) - 1;
                memcpy(tmp, colon + 1, vlen);
                tmp[vlen] = 0;
                sanitize_id_token(dst, cap, tmp, NULL);
                if (dst[0]) return true;
            }
        }
        p = semi ? semi + 1 : end;
    }
    return false;
}

static void set_identity(const printer_driver_t *drv)
{
    // Without a matched driver, never leak CONFIG_PRINTER_DRIVER (canon-mg2500)
    // into IPP/eSCL/mDNS/state: present the real USB IEEE-1284/descriptor
    // identity when a USB printer is attached, or "OnePrint" when idle.
    const printer_driver_t *active_drv = strcmp(MODE, "dev") == 0 ? drv : print_job_active_driver();
    usb_printer_info_t info;
    bool have_usb = !printer_target_is_net() && usb_printer_get_info(&info);
    int i = s_device_id_cur ^ 1;
    bool usb_named = false;
    if (have_usb) {
        if (!ieee1284_token(info.device_id, "MFG", "MANUFACTURER", s_usb_mfg[i], sizeof(s_usb_mfg[i])))
            sanitize_id_token(s_usb_mfg[i], sizeof(s_usb_mfg[i]), info.manufacturer,
                              active_drv ? active_drv->usb_mfg : "USB");
        if (!ieee1284_token(info.device_id, "MDL", "MODEL", s_usb_mdl[i], sizeof(s_usb_mdl[i])))
            sanitize_id_token(s_usb_mdl[i], sizeof(s_usb_mdl[i]), info.product,
                              active_drv ? NULL : "Printer");
        if (s_usb_mdl[i][0]) {
            size_t mlen = strlen(s_usb_mfg[i]);
            bool hp_prefixed = !strcasecmp(s_usb_mfg[i], "Hewlett-Packard") && !strncasecmp(s_usb_mdl[i], "HP ", 3);
            if (hp_prefixed || (mlen && !strncasecmp(s_usb_mdl[i], s_usb_mfg[i], mlen) &&
                                (s_usb_mdl[i][mlen] == ' ' || s_usb_mdl[i][mlen] == 0)))
                snprintf(s_make_model[i], sizeof(s_make_model[i]), "%s", s_usb_mdl[i]);
            else
                snprintf(s_make_model[i], sizeof(s_make_model[i]), "%s %s", s_usb_mfg[i], s_usb_mdl[i]);
            usb_named = true;
        }
    }
    if (!usb_named && active_drv) {
        snprintf(s_usb_mfg[i], sizeof(s_usb_mfg[i]), "%s", active_drv->usb_mfg);
        snprintf(s_usb_mdl[i], sizeof(s_usb_mdl[i]), "%s", active_drv->usb_mdl);
        snprintf(s_make_model[i], sizeof(s_make_model[i]), "%s", active_drv->make_model);
    } else if (!usb_named) {
        snprintf(s_usb_mfg[i], sizeof(s_usb_mfg[i]), "OnePrint");
        snprintf(s_usb_mdl[i], sizeof(s_usb_mdl[i]), "OnePrint");
        snprintf(s_make_model[i], sizeof(s_make_model[i]), "OnePrint");
    }
    snprintf(s_device_id[i], sizeof(s_device_id[i]), "MFG:%s;MDL:%s;CMD:URF,PWG;CLS:PRINTER;", s_usb_mfg[i],
             s_usb_mdl[i]);
    s_device_id_cur = i;
    s_cfg.device_id = s_device_id[i];
    s_cfg.make_model = s_make_model[i];
    s_cfg.driver = drv;
    // The attached printer's own IEEE 1284 ID: it tells whether the model has a duplexer.
    static char s_printer_id[sizeof(((usb_printer_info_t *)0)->device_id)];
    s_printer_id[0] = 0;
    if (have_usb)
        snprintf(s_printer_id, sizeof(s_printer_id), "%s", info.device_id);
    s_cfg.printer_id = s_printer_id[0] ? s_printer_id : NULL;
}

static void set_scan_identity(void)
{
    // Refresh even if the default print driver didn't change, e.g. plugging
    // in a G3010 family MFP whose print path remains RAW-only.
    const char *model = !scan_target_is_net() && strcmp(MODE, "dev") != 0 ? print_job_usb_scan_model() : NULL;
    s_scan_cfg.make_model = model ? model : s_cfg.make_model;
}

// Advertise the USB/IP listener where the listener is known to be up.
// AirUSB and its Windows app discover the standard _usbip._tcp service on
// port 3240; the project-specific _oneprint-usbip service is optional.
static void announce_usbip(void)
{
    if (!usbip_listening()) {
        usbip_discovery_registered(false);
        return;
    }
    mdns_txt_item_t txt[] = {{"v", "1"}, {"busid", USBIP_BUSID}};
    esp_err_t advertised = mdns_service_add(s_cfg.name, "_oneprint-usbip", "_tcp", USBIP_PORT,
                                            txt, sizeof(txt) / sizeof(txt[0]));
    if (advertised != ESP_OK)
        ESP_LOGW(TAG, "cannot announce USB/IP: %s", esp_err_to_name(advertised));
    mdns_txt_item_t airusb_txt[] = {{"model", "OnePrint"}, {"v", "1"}, {"busid", USBIP_BUSID}};
    esp_err_t airusb = mdns_service_add(s_cfg.name, "_usbip", "_tcp", USBIP_PORT,
                                        airusb_txt, sizeof(airusb_txt) / sizeof(airusb_txt[0]));
    usbip_discovery_registered(airusb == ESP_OK);
    if (airusb != ESP_OK)
        ESP_LOGW(TAG, "cannot announce AirUSB _usbip: %s", esp_err_to_name(airusb));
    else
        ESP_LOGI(TAG, "announced AirUSB _usbip._tcp (port %d, busid %s)", USBIP_PORT, USBIP_BUSID);
}

void airprint_esp_driver_changed(void)
{
    if (!s_identity_ready)
        return;     // startup will pick up any USB change before enabling announcements
    xSemaphoreTake(s_identity_lock, portMAX_DELAY);
    const printer_driver_t *drv = print_job_driver();
    char prev_model[sizeof s_make_model[0]];
    snprintf(prev_model, sizeof(prev_model), "%s", s_cfg.make_model ? s_cfg.make_model : "");
    set_identity(drv);
    if (prev_model[0] && strcmp(prev_model, s_cfg.make_model) != 0)
        ESP_LOGI(TAG, "printer model changed: %s -> %s", prev_model, s_cfg.make_model);
    set_scan_identity();
    if (strcmp(MODE, "dev") != 0) {
        mdns_service_remove_all();
        announce_usbip();
        if (print_job_active_driver() || cloud_system_active() || scan_available(NULL))
            announce(s_hostname);
    }
    xSemaphoreGive(s_identity_lock);
    events_poke();
}

static bool target_is_busy(void *ctx)
{
    (void)ctx;
    return s_job_running || airprint_jobs_pending() || (usb_printer_job_active() && !usb_scanner_active()) ||
           net_printer_job_active() || web_ota_busy();
}

static bool scan_target_is_busy(void *ctx)
{
    (void)ctx;
    return scan_service_active() || web_ota_busy();
}

static int target_save(void *ctx, const printer_target_config_t *cfg)
{
    (void)ctx;
    return printer_target_store_save(cfg) == ESP_OK ? 0 : -1;
}

static int scan_target_save(void *ctx, const scan_target_config_t *cfg)
{
    (void)ctx;
    return scan_target_store_save(cfg) == ESP_OK ? 0 : -1;
}

static void target_on_change(void *ctx)
{
    (void)ctx;
    airprint_esp_driver_changed();
    events_poke();
}

static bool target_is_self_addr(void *ctx, const struct sockaddr *sa, socklen_t len)
{
    (void)ctx;
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if (!netif || esp_netif_get_ip_info(netif, &info) != ESP_OK || !info.ip.addr)
        return false;
    if (sa->sa_family == AF_INET && len >= (socklen_t)sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *in4 = (const struct sockaddr_in *)sa;
        return in4->sin_addr.s_addr == info.ip.addr;
    }
#ifdef AF_INET6
    if (sa->sa_family == AF_INET6 && len >= (socklen_t)sizeof(struct sockaddr_in6)) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;
        if (IN6_IS_ADDR_V4MAPPED(&in6->sin6_addr)) {
            uint32_t addr = 0;
            memcpy(&addr, &in6->sin6_addr.s6_addr[12], 4);
            return addr == info.ip.addr;
        }
    }
#endif
    return false;
}

static bool target_authorize(void *ctx, const char *token)
{
    (void)ctx;
    return airprint_token_matches(LAN_TOKEN, token);
}

static int network_status_json(void *ctx, char *buf, size_t n)
{
    (void)ctx;
    char ip[16];
    wifi_get_ip(ip, sizeof(ip));
    if (n < 6 * sizeof(s_hostname) + 80) return -1;
    size_t pos = (size_t)snprintf(buf, n, "{\"mode\":\"%s\",\"ipv4\":\"%s\",\"hostname\":",
                                  wifi_uses_static_ip() ? "static" : "dhcp", ip);
    pos = events_json_str(buf, pos, n, s_hostname);
    buf[pos++] = '}';
    buf[pos] = 0;
    return (int)pos;
}

esp_err_t airprint_esp_start(const char *hostname, const char *name, void (*on_job_state)(bool printing))
{
    s_identity_lock = xSemaphoreCreateMutex();
    if (!s_identity_lock)
        return ESP_ERR_NO_MEM;
    s_on_job_state = on_job_state;
    // stable per-board UUID from the MAC address
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_uuid, sizeof(s_uuid), "a4d1e9b2-0b6f-4c3e-9d2a-%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2],
             mac[3], mac[4], mac[5]);

    const esp_timer_create_args_t targs = {.callback = cancel_timeout, .name = "ipp_cancel"};
    s_cancel_lock = xSemaphoreCreateMutex();
    if (!s_cancel_lock) return ESP_ERR_NO_MEM;
    ESP_RETURN_ON_ERROR(esp_timer_create(&targs, &s_cancel_timer), TAG, "create cancel timer");

    printer_target_config_t tcfg;
    printer_target_store_load(&tcfg);
    static const printer_target_hooks_t thooks = {
        .is_busy = target_is_busy,
        .save = target_save,
        .on_change = target_on_change,
        .is_self_addr = target_is_self_addr,
        .authorize = target_authorize,
        .allow_loopback = false,
    };
    printer_target_init(&tcfg, &thooks);
    if (strcmp(MODE, "dev") != 0) printer_queues_init(s_uuid, print_job_usb_driver, target_authorize, false);

    scan_target_config_t stcfg;
    scan_target_store_load(&stcfg);
    static const scan_target_hooks_t shooks = {
        .is_busy = scan_target_is_busy,
        .save = scan_target_save,
        .on_change = target_on_change,
        .is_self_addr = target_is_self_addr,
        .authorize = target_authorize,
        .allow_loopback = false,
    };
    scan_target_init(&stcfg, &shooks);

    const printer_driver_t *drv = print_job_driver();
    ESP_LOGI(TAG, "printer driver: %s (%s)", drv->id, drv->make_model);
    snprintf(s_hostname, sizeof(s_hostname), "%s", hostname);
    s_cfg = (airprint_config_t){
        .name = name,
        .uuid = s_uuid,
        .port = IPP_PORT,
        .web_port = WEB_PORT,
        .get_status = get_status,
        .system_active = cloud_system_active,
        .system_route = cloud_system_route,
        .system_print = cloud_system_print,
        .job_open = job_open,
        .job_wait_open = default_wait_open,
        .job_write = job_write,
        .job_sync = job_sync,
        .job_read = job_read,
        .job_close = job_close,
        .job_cancel = job_cancel,
        .job_state = job_state,
        .get_queue = queue_get,
        .queue_open = queue_open,
        .identify = identify,
        .authorize = access_control_http,
        .pdf_spool_bytes = pdf_spool_limit(),
        .pdf_memory_bytes = PDF_MEMORY_BYTES,
        .free_memory = release_kept_memory,
    };
    sbuf_set_allocator(shared_buf_alloc, shared_buf_free, NULL);
    s_scan_cfg = (scan_config_t){
        .available = scan_available,
        .open = scan_open,
        .wait_open = scan_wait_open,
        .usb_diag = scan_usb_diag,
        .failed = usb_diag_scan_failed,
        .close = scan_close,
        .acquire_rgb = scan_acquire_rgb,
        .is_jpeg_source = scan_is_jpeg_source,
        .hp_usb_escl = scan_hp_escl,
        .acquire_jpeg = scan_acquire_jpeg,
        .escl_available = scan_escl_available,
        .io = {.write = scan_write, .read = scan_read, .sleep_ms = scan_sleep},
        .state = NULL,
        .uuid = s_uuid,
    };
    xSemaphoreTake(s_identity_lock, portMAX_DELAY);
    set_identity(print_job_driver());
    set_scan_identity();
    xSemaphoreGive(s_identity_lock);
    s_cfg.http_handler = http_handler;
    s_cfg.home_html = SCAN_HOME_HTML;
    if (strcmp(MODE, "dev") == 0) {
        ESP_LOGW(TAG, "MODE=dev: AirPrint jobs are converted but NOT printed, scans come from an emulated scanner");
        s_cfg.get_status = dev_get_status;
        s_cfg.job_open = dev_job_open;
        s_cfg.job_wait_open = NULL;
        s_cfg.job_write = dev_job_write;
        s_cfg.job_sync = dev_job_sync;
        s_cfg.job_read = NULL;
        s_cfg.job_close = dev_job_close;
        s_cfg.job_cancel = NULL;
        s_cfg.http_handler = dev_http;
#ifndef PRINTSERVER_NO_USB
        if (fake_scanner_init(&s_fake_scanner, DEV_SCANNER_RATE) == 0) {
            s_scan_cfg.available = dev_scan_available;
            s_scan_cfg.open = dev_scan_open;
            s_scan_cfg.wait_open = NULL;
            s_scan_cfg.close = dev_scan_close;
            s_scan_cfg.acquire_rgb = NULL;
            s_scan_cfg.hp_usb_escl = NULL;
            s_scan_cfg.is_jpeg_source = NULL;
            s_scan_cfg.usb_diag = NULL;
            s_scan_cfg.escl_available = NULL;
            s_scan_cfg.io = fake_scanner_io(&s_fake_scanner);
        }
#endif
    }
    scan_service_init(&s_scan_cfg);
    // live state for the web UI (GET /events)
    events_add_source("printer", airprint_status_json, NULL);
    events_add_source("scan", scan_service_status_json, NULL);
    events_add_source("target", printer_target_status_json, NULL);
    events_add_source("scan_target", scan_target_status_json, NULL);
    events_add_source("network", network_status_json, NULL);
    events_add_source("access", access_control_status_json, NULL);
    events_add_source("usbip", usbip_status_json, NULL);
    if (airprint_start(&s_cfg) != 0 || events_start() != 0)
        return ESP_FAIL;
    esp_err_t err = start_mdns(hostname);
    // from now on a printer of another model changes what is announced; one
    // plugged in while this started is caught up here
    if (err != ESP_OK)
        return err;
    // The project can start mDNS after STA already has an address. Explicitly
    // enable the station IPv4 interface so Bonjour/AirPrint queries are heard
    // on the LAN even when the normal netif event happened before mdns_init().
    esp_netif_t *sta_netif = wifi_station_netif();
    if (sta_netif) {
        err = mdns_netif_action(sta_netif, MDNS_EVENT_ENABLE_IP4 | MDNS_EVENT_ANNOUNCE_IP4);
        if (err != ESP_OK)
            ESP_LOGW(TAG, "cannot enable mDNS on STA: %s", esp_err_to_name(err));
    }
    announce_usbip();
    xSemaphoreTake(s_identity_lock, portMAX_DELAY);
    if (s_cfg.driver != print_job_driver())
        set_identity(print_job_driver());
    set_scan_identity();
    s_identity_ready = true;
    if (strcmp(MODE, "dev") == 0 || print_job_active_driver() || cloud_system_active() || scan_available(NULL)) {
        err = announce(hostname);
        if (err == ESP_OK && sta_netif)
            err = mdns_netif_action(sta_netif, MDNS_EVENT_ANNOUNCE_IP4);
    }
    xSemaphoreGive(s_identity_lock);
    return err;
}
