// Self test for the emulated ESP32-S3 (`pio run -e qemu`, tools/qemu_selftest.sh):
//  1. dry-run test page jobs, logging the stream CRC per mode
//  2. the AirPrint/IPP server on QEMU's emulated Ethernet (OpenEth), with a
//     fake printer that logs the CRC of every job it receives, and the scan
//     service with the emulated scanner
//  3. the debug server (log, info, OTA updates with rollback), as in MODE=debug
// QEMU has no USB OTG controller, WiFi or WS2812, so those are left out.
#ifdef PRINTSERVER_QEMU_SELFTEST

#include <stdio.h>
#include <stdatomic.h>
#include <string.h>

#include "airprint.h"
#include "access_control.h"
#include "canon_bjl.h"
#include "debug.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_system.h"
#include "events.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "fake_scanner.h"
#include "lwip/inet.h"
#include "lwip/tcpip.h"
#if CONFIG_LWIP_IPV6
#include "lwip/priv/nd6_priv.h"
#endif
#include "management.h"
#include "recovery.h"
#include "fake_brother_scanner.h"
#include "oled.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "print_job.h"
#include "psa/crypto.h"
#include "printer_target.h"
#include "printer_queues.h"
#ifdef PRINTSERVER_QEMU_LBP3000
#include "qemu_capt_peer.h"
#endif
#include "raw9100.h"
#include "scan_service.h"
#include "scan_target.h"
#include "shared_buf.h"
#include "webui.h"
#include "usb_diag.h"
#include "usbip_server.h"
#include "status_led.h"
#include "cloud_control.h"
#include "usb_job_gate.h"
#if defined(PRINTSERVER_QEMU_HP1020) || defined(PRINTSERVER_QEMU_ML1915) || defined(PRINTSERVER_QEMU_HP154) || defined(PRINTSERVER_QEMU_G3810) || defined(PRINTSERVER_QEMU_HP126)
#include "usb_printer.h"
#endif
#ifdef PRINTSERVER_QEMU_ML1915
#include "printer_fw_policy.h"
#endif
#include "web_ota.h"
#include "wifi_ipv4.h"
#include "wifi_portal.h"
#include "wifi_setup_store.h"

// No PSRAM in QEMU: a small buffer in internal RAM (a bigger one starves the
// network during the 600 dpi print test). Streams wrap it many times; a kept
// scan does not fit and must fail cleanly.
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
// Exactly one authenticated CUPS record, smaller than the multi-block fixture.
#define SCAN_BUF_SIZE (32 * 1024 + 32)
#else
#define SCAN_BUF_SIZE (48 * 1024)
#endif

static const char *TAG = "selftest";
#if defined(PRINTSERVER_QEMU_G3810) || defined(PRINTSERVER_QEMU_HP126)
typedef struct { psa_hash_operation_t op; unsigned bytes; } probe_t;
static int selftest_probe_write(void *ctx, const uint8_t *data, size_t n)
{
    probe_t *p = ctx;
    p->bytes += n;
    return psa_hash_update(&p->op, data, n) == PSA_SUCCESS ? 0 : -1;
}
static void selftest_probe(const printer_driver_t *d)
{
    probe_t p = {.op = PSA_HASH_OPERATION_INIT};
    printer_io_t io = {.write=selftest_probe_write,.ctx=&p};
    uint8_t digest[32];size_t n=0;char hex[65];
    ESP_ERROR_CHECK(psa_crypto_init() == PSA_SUCCESS &&
        psa_hash_setup(&p.op,PSA_ALG_SHA_256) == PSA_SUCCESS && d->probe && !d->probe(d,&io) &&
        psa_hash_finish(&p.op,digest,sizeof digest,&n) == PSA_SUCCESS && n==sizeof digest ? ESP_OK : ESP_FAIL);
    for (int i=0;i<32;i++) snprintf(hex+2*i,3,"%02x",digest[i]);
    ESP_LOGI(TAG,"QEMU_DRIVER_PROBE %s %u %s",d->id,p.bytes,hex);
}
#endif

#ifdef PRINTSERVER_QEMU_G3810
static const char *s_usb_scan_model;
#endif
static SemaphoreHandle_t s_got_ip;
static volatile bool s_net_up;
static uint32_t s_crc, s_bytes;
static usb_job_gate_t s_device = USB_JOB_GATE_INIT;
#ifdef PRINTSERVER_QEMU_LBP3000
static qemu_capt_peer_t s_capt;
static atomic_int s_capt_fault;
#define CAPTURE_TAG "QEMU_CAPT_CAPTURE"
#define CAPTURE_LIMIT (48 * 1024)
#endif
#ifdef CAPTURE_TAG
static atomic_bool s_capture_next;
static bool s_capture_enabled;
static uint8_t s_capture_chunk[128];
static size_t s_capture_chunk_len;

// Use the emulator's serial file to capture synthetic bytes without reserving
// a full job buffer on the same constrained heap as the print encoder.
static void capture_flush(void)
{
    if (!s_capture_chunk_len)
        return;
    static const char hex[] = "0123456789abcdef";
    char line[sizeof(s_capture_chunk) * 2 + 1];
    for (size_t i = 0; i < s_capture_chunk_len; ++i) {
        line[2 * i] = hex[s_capture_chunk[i] >> 4];
        line[2 * i + 1] = hex[s_capture_chunk[i] & 15];
    }
    line[2 * s_capture_chunk_len] = '\0';
    ESP_LOGI(TAG, CAPTURE_TAG " %s", line);
    s_capture_chunk_len = 0;
}

static void capture_write(const uint8_t *data, size_t len)
{
    if (!s_capture_enabled)
        return;
    if (s_bytes > CAPTURE_LIMIT || len > CAPTURE_LIMIT - s_bytes) {
        s_capture_enabled = false;
        ESP_LOGW(TAG, CAPTURE_TAG " overflow");
        return;
    }
    while (len) {
        size_t n = sizeof(s_capture_chunk) - s_capture_chunk_len;
        if (n > len)
            n = len;
        memcpy(s_capture_chunk + s_capture_chunk_len, data, n);
        s_capture_chunk_len += n;
        data += n;
        len -= n;
        if (s_capture_chunk_len == sizeof(s_capture_chunk))
            capture_flush();
    }
}
#endif

#ifdef PRINTSERVER_QEMU_HP1020
// Bounded capture for synthetic jobs in this emulator profile only. Access
// is serialized with the same gate as the fake printer's output callbacks.
static uint8_t s_capture[4096];
static bool s_capture_ok;
#endif

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *e = data;
    ESP_LOGI(TAG, "ethernet up, IP " IPSTR, IP2STR(&e->ip_info.ip));
    s_net_up = true;
    xSemaphoreGive(s_got_ip);
}

static esp_netif_t *start_openeth(void)
{
    s_got_ip = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&ncfg);
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = 1;
    phy_cfg.reset_gpio_num = -1;
    phy_cfg.autonego_timeout_ms = 100;
    esp_eth_mac_t *mac = esp_eth_mac_new_openeth(&mac_cfg);
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
    esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_cfg);
#else
    esp_eth_phy_t *phy = esp_eth_phy_new_dp83848(&phy_cfg);
#endif
    esp_eth_config_t cfg = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t eth;
    ESP_ERROR_CHECK(esp_eth_driver_install(&cfg, &eth));
    ESP_ERROR_CHECK(esp_netif_attach(netif, esp_eth_new_netif_glue(eth)));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_got_ip, NULL));
    ESP_ERROR_CHECK(esp_eth_start(eth));
    return netif;
}

// fake printer: checksum of the generated stream
static void get_status(void *ctx, airprint_status_t *st)
{
#ifdef PRINTSERVER_QEMU_G3810
    st->connected = print_job_usb_driver() != NULL;
#else
    st->connected = true;
#endif
}

static int open_job(uint32_t wait, usb_job_stop_fn stop, void *ctx)
{
    if (!usb_job_gate_take(&s_device, wait, stop, ctx))
        return -1;
    s_crc = 0;
    s_bytes = 0;
#ifdef PRINTSERVER_QEMU_LBP3000
    qemu_capt_begin(&s_capt, atomic_exchange(&s_capt_fault, CAPT_PEER_OK));
#endif
#ifdef CAPTURE_TAG
    s_capture_enabled = atomic_exchange(&s_capture_next, false);
    s_capture_chunk_len = 0;
    if (s_capture_enabled)
        ESP_LOGI(TAG, CAPTURE_TAG " begin");
#endif
#ifdef PRINTSERVER_QEMU_HP1020
    s_capture_ok = false;
#endif
    return 0;
}

static int job_open(void *ctx) { return open_job(0, NULL, NULL); }

static int job_wait_open(void *ctx, const printer_driver_t *driver, airprint_stop_fn stop, void *stop_ctx)
{
    return open_job(USB_JOB_WAIT_MS, stop, stop_ctx);
}

static int job_write(void *ctx, const uint8_t *data, size_t len)
{
#ifdef PRINTSERVER_QEMU_HP1020
    if (s_bytes <= sizeof(s_capture) && len <= sizeof(s_capture) - s_bytes)
        memcpy(s_capture + s_bytes, data, len);
#endif
#ifdef PRINTSERVER_QEMU_LBP3000
    if (qemu_capt_write(&s_capt, data, len) != 0)
        return -1;
#endif
#ifdef CAPTURE_TAG
    capture_write(data, len);
#endif
    s_crc = bjl_crc32(s_crc, data, len);
    s_bytes += len;
    return 0;
}

#ifdef PRINTSERVER_QEMU_LBP3000
static int job_read(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)timeout_ms;
    return qemu_capt_read(&s_capt, buf, cap);
}

static void log_capt(const char *route)
{
    ESP_LOGI(TAG, "QEMU_CAPT %s last=%04x setup=%u fired=%u ended=%u reads=%u pending=%u errors=%u",
             route, (unsigned)s_capt.cmd, s_capt.setups, s_capt.fired, s_capt.ended,
             s_capt.reads, (unsigned)(s_capt.reply_len - s_capt.reply_pos), s_capt.errors);
}
#endif

static void job_close(void *ctx, bool ok)
{
#ifdef CAPTURE_TAG
    if (s_capture_enabled) {
        capture_flush();
        ESP_LOGI(TAG, CAPTURE_TAG " end");
        s_capture_enabled = false;
    }
#endif
#ifdef PRINTSERVER_QEMU_LBP3000
    log_capt("ipp");
#endif
#ifdef PRINTSERVER_QEMU_HP1020
    // `ok` is backend closure, not the terminal IPP job state. A failed
    // document can still emit printer bytes; the smoke test checks job state.
    s_capture_ok = ok && s_bytes > 0 && s_bytes <= sizeof(s_capture);
#endif
    // runs on the IPP connection thread: how much of its stack was used?
    ESP_LOGI(TAG, "QEMU_JOB bytes=%lu crc32=%08lx ok=%d stack_free_min=%u heap_min=%lu", (unsigned long)s_bytes,
             (unsigned long)s_crc, ok, (unsigned)uxTaskGetStackHighWaterMark(NULL),
             (unsigned long)esp_get_minimum_free_heap_size());
    usb_job_gate_give(&s_device);
}

#ifndef PRINTSERVER_QEMU_G3810
static const printer_driver_t *s_queue_usb;
#endif

static const printer_driver_t *queue_usb(void)
{
#if defined(PRINTSERVER_QEMU_CLOUD_TEST) || defined(PRINTSERVER_QEMU_G3810)
    return print_job_usb_driver();
#else
    return s_queue_usb;
#endif
}

static int queue_open(void *ctx, uint32_t id, const printer_driver_t *driver)
{
    if (id == PRINTER_QUEUE_USB) return driver == queue_usb() ? job_open(ctx) : -1;
    return printer_queues_open(id, driver);
}

static bool queue_get(void *ctx, uint32_t id, airprint_queue_t *out)
{
    if (!printer_queues_get(id, out)) return false;
    out->cfg.port = 631;
    out->cfg.web_port = 80;
    out->cfg.queue_open = queue_open;
    if (id == PRINTER_QUEUE_USB) {
        out->cfg.get_status = get_status;
        out->cfg.job_wait_open = job_wait_open;
        out->cfg.job_write = job_write;
#ifdef PRINTSERVER_QEMU_LBP3000
        out->cfg.job_read = job_read;
#endif
        out->cfg.job_close = job_close;
    }
    return true;
}

static esp_err_t raw_begin(uint32_t stall_ms)
{
    if (open_job(USB_JOB_WAIT_MS, NULL, NULL) != 0)
        return ESP_ERR_INVALID_STATE;
    ESP_LOGI(TAG, "QEMU_RAW begin");
    return ESP_OK;
}

static bool raw_ready(void)
{
    return true;
}

#ifdef PRINTSERVER_QEMU_LBP3000
static int raw_reply(uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    return job_read(NULL, buf, cap, timeout_ms);
}
#endif

static esp_err_t raw_write(const uint8_t *data, size_t len)
{
    return job_write(NULL, data, len);
}

static esp_err_t raw_flush(void)
{
    return ESP_OK;
}

static void raw_end(bool abort_job)
{
#ifdef CAPTURE_TAG
    s_capture_enabled = false;
#endif
#ifdef PRINTSERVER_QEMU_LBP3000
    log_capt("raw");
#endif
    ESP_LOGI(TAG, "QEMU_RAW bytes=%lu crc32=%08lx abort=%d", (unsigned long)s_bytes, (unsigned long)s_crc, abort_job);
    usb_job_gate_give(&s_device);
}

#ifdef PRINTSERVER_QEMU_CLOUD_TEST
esp_err_t cups_sink_begin(usb_job_stop_fn stop,void *ctx)
{
    return open_job(USB_JOB_WAIT_MS,stop,ctx)==0?ESP_OK:ESP_ERR_INVALID_STATE;
}
esp_err_t cups_sink_write(const uint8_t *data,size_t len) { return raw_write(data,len); }
esp_err_t cups_sink_flush(void) { return raw_flush(); }
void cups_sink_end(bool abort_job) { raw_end(abort_job); }
#endif

// emulated scanner, as fast as it goes
static bool s_can_scan;
#if defined(PRINTSERVER_QEMU_BROTHER) || defined(PRINTSERVER_QEMU_BROTHER_7470D)
#define QEMU_BROTHER_SCAN 1
static atomic_bool s_bad_record, s_stall_payload, s_missing_marker;
static const uint8_t short_tail[] = {0x82,3,0,1,0,0x84,0x80};
static fake_brother_t s_brother = {.fragment = 257, .broad_bands = true, .wrapped = true};

static bool brother_escl_unavailable(void *ctx)
{
    return false;
}

static int qemu_brother_scan(const pixma_io_t *io, const pixma_params_t *params, pixma_line_fn line,
                            void *user, volatile bool *cancel)
{
    brother_scan_io_t br = fake_brother_io(&s_brother);
    s_brother.malformed = atomic_exchange(&s_bad_record, false);
    s_brother.stall_payload = atomic_exchange(&s_stall_payload, false);
    s_brother.trailer = short_tail;
    s_brother.trailer_size = sizeof(short_tail) - (atomic_exchange(&s_missing_marker,false) ? 1 : 0);
    br.rejected = usb_diag_brother_rejected;
    br.stalled = usb_diag_brother_wait;
    br.bulk.phase = io->phase; // scan_service stage callback is context-independent
    return brother_scan(&br, params, line, user, cancel);
}
#else
static fake_scanner_t s_scanner;
// This one-shot failure never touches the emulated printer state. Exercise
// the real worker/HTTP cancellation and terminal diagnostics, not the HCD.
static atomic_bool s_no_start_reply;
static atomic_uint s_fault_ep;
static int fault_write(void *ctx, const uint8_t *data, size_t len, int ms)
{
    s_fault_ep = 0x07;
    return (int)len;
}
static int fault_read(void *ctx, uint8_t *buf, size_t len, int ms)
{
    s_fault_ep = 0x88;
    vTaskDelay(pdMS_TO_TICKS(150));
    return PIXMA_ETIMEDOUT;
}
static void qemu_usb_diag(unsigned *ep, bool *reconnect)
{
    *ep = s_fault_ep;
    *reconnect = false; // no real URB or DMA buffer in QEMU
}
static int qemu_canon_scan(const pixma_io_t *io, const pixma_params_t *params,
                           pixma_line_fn line, void *user, volatile bool *cancel)
{
    pixma_io_t transport = *io;
    s_fault_ep = 0;
    if (atomic_exchange(&s_no_start_reply, false)) {
        transport.write = fault_write;
        transport.read = fault_read;
    }
    return pixma_scan(&transport, params, line, user, cancel);
}

#endif

static bool scan_available(void *ctx)
{
#ifdef PRINTSERVER_QEMU_G3810
    return s_can_scan && print_job_usb_scan_model() != NULL;
#else
    return s_can_scan;
#endif
}

static int scan_open(void *ctx)
{
    return usb_job_gate_take(&s_device, 0, NULL, NULL) ? 0 : -1;
}

static int scan_wait_open(void *ctx, airprint_stop_fn stop, void *stop_ctx)
{
    return usb_job_gate_take(&s_device, USB_JOB_WAIT_MS, stop, stop_ctx) ? 0 : -1;
}

static void scan_close(void *ctx)
{
#ifdef QEMU_BROTHER_SCAN
    ESP_LOGI(TAG, "QEMU_BROTHER_SCAN violations=%d closed=%d", s_brother.errors, s_brother.closes);
#else
    ESP_LOGI(TAG, "QEMU_SCAN violations=%d stack_free_min=%u heap_min=%lu %s", s_scanner.errors,
             (unsigned)uxTaskGetStackHighWaterMark(NULL), (unsigned long)esp_get_minimum_free_heap_size(),
             s_scanner.error);
#endif
    usb_job_gate_give(&s_device);
}

static bool ota_enter(void)
{
    if (!usb_job_gate_take(&s_device, 0, NULL, NULL)) return false;
    if (net_printer_maintenance_begin()) return true;
    usb_job_gate_give(&s_device);
    return false;
}

static void ota_leave(void)
{
    net_printer_maintenance_end();
    usb_job_gate_give(&s_device);
}

#ifdef PRINTSERVER_QEMU_G3810
static bool g3810_usb_event(const char *path)
{
    qemu_g3810_usb_t state;
    if (!strcmp(path, "/test/g3810-unplug")) state = QEMU_G3810_UNPLUGGED;
    else if (!strcmp(path, "/test/g3810-plug")) state = QEMU_G3810_IVEC;
    else if (!strcmp(path, "/test/g3810-plug-conflict")) state = QEMU_G3810_CONFLICT;
    else return false;

    usb_printer_qemu_g3810_set(state);
    usb_printer_info_t info;
    if (usb_printer_get_info(&info)) {
        usb_diag_event(UD_ATTACH, 2, 0);
        usb_diag_event(UD_IDS, info.vid, info.pid);
        print_job_set_printer(&info);
        scan_service_recalibrate();
    } else {
        usb_diag_event(UD_DETACH, 0, 0);
    }
    return true;
}
#endif

static bool http_handler(void *ctx, airprint_http_t *h, const char *method, const char *path)
{
#ifdef PRINTSERVER_QEMU_HP1020
    if (!strcmp(method, "GET") && !strcmp(path, "/test/hp1020.prn")) {
        if (!usb_job_gate_take(&s_device, 0, NULL, NULL)) {
            airprint_http_send(h, "409 Conflict", "text/plain", "", 0);
        } else {
            if (s_capture_ok)
                airprint_http_send(h, "200 OK", "application/octet-stream", s_capture, s_bytes);
            else
                airprint_http_send(h, "404 Not Found", "text/plain", "", 0);
            usb_job_gate_give(&s_device);
        }
        return true;
    }
#endif
#ifdef QEMU_BROTHER_SCAN
    if (!strcmp(method,"POST") && !strcmp(path,"/test/scan-missing-marker")) {
        s_missing_marker=true; airprint_http_send(h,"204 No Content","text/plain","",0); return true;
    }
    if (!strcmp(method,"POST") && !strcmp(path,"/test/scan-stall-payload")) {
        s_stall_payload=true; airprint_http_send(h,"204 No Content","text/plain","",0); return true;
    }
    if (!strcmp(method, "POST") && !strcmp(path, "/test/scan-bad-record")) {
        s_bad_record = true;
        airprint_http_send(h, "204 No Content", "text/plain", "", 0);
        return true;
    }
#else
    if (!strcmp(method, "POST") && !strcmp(path, "/test/scan-no-start-reply")) {
        s_no_start_reply = true;
        airprint_http_send(h, "204 No Content", "text/plain", "", 0);
        return true;
    }
#endif
#ifdef PRINTSERVER_QEMU_LBP3000
    if (!strcmp(method, "POST") && !strcmp(path, "/test/capt-capture")) {
        atomic_store(&s_capture_next, true);
        airprint_http_send(h, "204 No Content", "text/plain", "", 0);
        return true;
    }
    qemu_capt_fault_t fault = !strcmp(path, "/test/capt-no-ident") ? CAPT_PEER_NO_IDENT :
                              !strcmp(path, "/test/capt-short-xstatus") ? CAPT_PEER_SHORT_XSTATUS :
                              !strcmp(path, "/test/capt-short-job-id") ? CAPT_PEER_SHORT_JOB_ID :
                              !strcmp(path, "/test/capt-reject-reserve") ? CAPT_PEER_REJECT_RESERVE : CAPT_PEER_OK;
    if (!strcmp(method, "POST") && fault != CAPT_PEER_OK) {
        atomic_store(&s_capt_fault, fault);
        airprint_http_send(h, "204 No Content", "text/plain", "", 0);
        return true;
    }
#endif
#ifdef PRINTSERVER_QEMU_G3810
    if (!strcmp(method, "POST") && g3810_usb_event(path)) {
        airprint_http_send(h, "204 No Content", "text/plain", "", 0);
        return true;
    }
#endif
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
    if (!strcmp(method,"POST") && (!strcmp(path,"/test/cups-canon")||!strcmp(path,"/test/cups-samsung")||!strcmp(path,"/test/cups-mismatch"))) {
        usb_diag_event(UD_DETACH,0,0);
        usb_printer_qemu_cups_fixture(!strcmp(path,"/test/cups-canon")?QEMU_CUPS_CANON:
            !strcmp(path,"/test/cups-mismatch")?QEMU_CUPS_MISMATCH:QEMU_CUPS_SAMSUNG);
        usb_printer_info_t info;
        if(usb_printer_get_info(&info))print_job_set_printer(&info);
        airprint_http_send(h,"204 No Content","text/plain","",0);
        return true;
    }
#endif
    if (!strcmp(method, "POST") && !strcmp(path, "/test/ota-arm")) {
        airprint_http_send(h, web_ota_arm() ? "204 No Content" : "409 Conflict", "text/plain", "", 0);
        return true;
    }
    return management_http(h, method, path) || printer_target_http(h, method, path) || scan_target_http(h, method, path) ||
           usb_diag_http(h, method, path) || web_ota_http(h, method, path) ||
           print_job_usb_status_http(h, method, path) ||
           scan_service_http(h, method, path) || events_http(h, method, path) || webui_http(h, method, path);
}

static bool net_up(void)
{
    return s_net_up && airprint_web_listening() && airprint_ipp_listening();
}

// long settle time: the test reboots an update before it confirms itself
static void ota_confirm_task(void *arg)
{
    debug_ota_confirm(net_up, 30, 300);
    web_ota_refresh_status();
    vTaskDelete(NULL);
}

#ifdef PRINTSERVER_QEMU_PROVISIONING
// Ethernet emulation has no radio. Exercise the same bounded list, rendering
// and retry lifecycle as the AP, without pretending to test RF scanning.
static esp_err_t qemu_wifi_scan(setup_networks_t *list)
{
    static unsigned round;
    round++;
    if (round == 2) return ESP_OK; // empty area
    if (round == 3) return ESP_FAIL;
    wifi_portal_add_network(list, "QEMU & WiFi", -84, true);
    wifi_portal_add_network(list, "Cafe <Guest>", -71, false);
    wifi_portal_add_network(list, "QEMU & WiFi", -42, true);
    wifi_portal_add_network(list, "Studio \"2F\"", -80, true);
    wifi_portal_add_network(list, "", -30, false);
    return ESP_OK;
}

static char s_setup_name[WIFI_SETUP_NAME_MAX + 1];
#endif

#if defined(PRINTSERVER_QEMU_PROVISIONING) || defined(PRINTSERVER_QEMU_BROTHER_7470D)
static bool settings_read(wifi_setup_network_t *out)
{
    wifi_setup_config_t stored;
    bool ok = wifi_setup_load(&stored);
    if (ok) *out = stored.network;
#ifdef PRINTSERVER_QEMU_BROTHER_7470D
    // The 7470D smoke profile uses the default hostname without provisioning.
    if (!ok) {
        memset(out, 0, sizeof *out);
        ok = true;
    }
#endif
    wifi_setup_clear(&stored, sizeof(stored));
    return ok;
}

static esp_err_t settings_save(const wifi_setup_network_t *network)
{
    wifi_setup_config_t stored;
    if (!wifi_setup_load(&stored)) return ESP_ERR_INVALID_STATE;
    stored.network = *network;
    esp_err_t err = wifi_setup_save(&stored);
    wifi_setup_clear(&stored, sizeof(stored));
    return err;
}

static void settings_restart(void)
{
    ESP_LOGI(TAG, "QEMU_SETTINGS restart requested (not rebooting simulated Ethernet)");
}

static const management_hooks_t s_settings_hooks = {
    .default_hostname = "qemu", .read_network = settings_read, .save_network = settings_save,
    .enter_restart = ota_enter, .leave_restart = ota_leave, .restart = settings_restart,
};

#endif

#ifdef PRINTSERVER_QEMU_PROVISIONING
static void verify_static(esp_netif_t *netif, const wifi_setup_network_t *cfg)
{
    esp_netif_ip_info_t ip;
    esp_netif_dns_info_t dns;
    esp_netif_dhcp_status_t dhcp;
    const char *hostname;
    ESP_ERROR_CHECK(esp_netif_dhcpc_get_status(netif, &dhcp));
    ESP_ERROR_CHECK(esp_netif_get_ip_info(netif, &ip));
    ESP_ERROR_CHECK(esp_netif_get_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns));
    ESP_ERROR_CHECK(esp_netif_get_hostname(netif, &hostname));
    ESP_ERROR_CHECK(dhcp == ESP_NETIF_DHCP_STOPPED && ip.ip.addr == esp_ip4addr_aton(cfg->ip) &&
                    ip.gw.addr == esp_ip4addr_aton(cfg->gateway) && ip.netmask.addr == esp_ip4addr_aton(cfg->mask) &&
                    dns.ip.u_addr.ip4.addr == esp_ip4addr_aton(*cfg->dns ? cfg->dns : cfg->gateway) &&
                    !strcmp(hostname, cfg->hostname) ? ESP_OK : ESP_FAIL);
}

#if CONFIG_LWIP_IPV6
// QEMU host forwarding exercises IPv4 with real ARP entries. For IPv6,
// seed a short-lived neighbor fixture on the lwIP core, then restore it.
typedef struct {
    struct netif *netif;
    struct nd6_neighbor_cache_entry saved;
    struct sockaddr_storage peer, local;
    unsigned step;
    u8_t addr_state;
    ip6_addr_t addr;
} mac6_fixture_t;

static void mac6_on_core(void *arg)
{
    mac6_fixture_t *f = arg;
    struct netif *n = f->netif;
    struct nd6_neighbor_cache_entry *entry = &neighbor_cache[LWIP_ND6_NUM_NEIGHBORS - 1];
    const unsigned index = LWIP_IPV6_NUM_ADDRESSES - 1;
    if (f->step == 4) {
        *entry = f->saved;
        n->ip6_addr_state[index] = f->addr_state;
        *ip_2_ip6(&n->ip6_addr[index]) = f->addr;
        return;
    }
    if (f->step == 0) {
        f->saved = *entry;
        f->addr_state = netif_ip6_addr_state(n, index);
        f->addr = *netif_ip6_addr(n, index);
        ip6addr_aton("fe80::1234", ip_2_ip6(&n->ip6_addr[index]));
        ip6_addr_assign_zone(ip_2_ip6(&n->ip6_addr[index]), IP6_UNICAST, n);
        n->ip6_addr_state[index] = IP6_ADDR_PREFERRED;
    }
    struct sockaddr_in6 *peer = (struct sockaddr_in6 *)&f->peer;
    *entry = (struct nd6_neighbor_cache_entry){.netif = n, .state = f->step == 3 ? ND6_INCOMPLETE : ND6_REACHABLE,
                  .isrouter = f->step == 2, .lladdr = {0x02, 0x24, 0x68, 0x11, 0x22, 0x33},
                  .counter.reachable_time = 30000};
    const char *ip = f->step == 0 ? "fe80::4321" : "fe80::5678";
    ip6addr_aton(ip, &entry->next_hop_address);
    ip6_addr_assign_zone(&entry->next_hop_address, IP6_UNICAST, n);
    inet_pton(AF_INET6, ip, &peer->sin6_addr);
    peer->sin6_scope_id = netif_get_index(n);
    ((struct sockaddr_in6 *)&f->local)->sin6_scope_id = peer->sin6_scope_id;
}

static void verify_mac6(esp_netif_t *netif)
{
    mac6_fixture_t f = {.netif = esp_netif_get_netif_impl(netif)};
    f.peer.ss_family = f.local.ss_family = AF_INET6;
    inet_pton(AF_INET6, "fe80::1234", &((struct sockaddr_in6 *)&f.local)->sin6_addr);
    access_address_t mac;
    const uint8_t expected[] = {0x02, 0x24, 0x68, 0x11, 0x22, 0x33};
    for (; f.step < 5; ++f.step) {
        ESP_ERROR_CHECK(tcpip_callback_wait(mac6_on_core, &f) == ERR_OK ? ESP_OK : ESP_FAIL);
        if (f.step == 4) break;
        bool found = access_peer_mac(&f.peer, &f.local, &mac);
        ESP_ERROR_CHECK((f.step < 2 ? found && !memcmp(mac.bytes, expected, sizeof(expected)) : !found)
                        ? ESP_OK : ESP_FAIL);
        uint32_t scope = ((struct sockaddr_in6 *)&f.peer)->sin6_scope_id;
        ((struct sockaddr_in6 *)&f.peer)->sin6_scope_id = scope + 1;
        ESP_ERROR_CHECK(!access_peer_mac(&f.peer, &f.local, &mac) ? ESP_OK : ESP_FAIL);
        ((struct sockaddr_in6 *)&f.peer)->sin6_scope_id = scope;
    }
    ESP_LOGI(TAG, "QEMU_SETUP IPv6 MAC neighbor checks passed");
}
#endif

// Keep provisioning scratch off the small main stack during the printer dry run.
static __attribute__((noinline)) void provision_over_ethernet(esp_netif_t *netif)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(access_control_init());
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
    // After OTA or rollback, resume the provisioned Ethernet fixture from NVS.
    static wifi_setup_config_t provisioned;
    if (wifi_setup_load(&provisioned)) {
        ESP_ERROR_CHECK(provisioned.network.static_ip ? ESP_OK : ESP_ERR_INVALID_STATE);
        ESP_ERROR_CHECK(wifi_ipv4_apply(netif, &provisioned.network, "qemu"));
        verify_static(netif, &provisioned.network);
        snprintf(s_setup_name, sizeof(s_setup_name), "%s", provisioned.network.name);
        wifi_setup_clear(&provisioned, sizeof(provisioned));
        ESP_LOGI(TAG, "QEMU_CLOUD restored provisioning after boot");
        return;
    }
#endif
    static access_config_t acl_snapshot; // QEMU app_main has a small stack
    access_control_get(&acl_snapshot);
    // USB/IP follows print/scan: an empty, disabled ACL allows it too.
    ESP_ERROR_CHECK(!acl_snapshot.enabled && acl_snapshot.count == 0 &&
                    access_control_allows(NULL, NULL, ACCESS_PRINT | ACCESS_SCAN) &&
                    access_control_allows_usbip(NULL, NULL) ? ESP_OK : ESP_FAIL);
    // Exercise the real netif APIs on QEMU Ethernet; the physical STA
    // association and SoftAP radio are not emulated.
    static const wifi_setup_network_t fixed = {.static_ip=1, .ip="192.168.4.50", .mask="255.255.255.0",
                                        .gateway="192.168.4.2", .dns="1.1.1.1", .hostname="qemu-static"};
    ESP_ERROR_CHECK(wifi_ipv4_apply(netif, &fixed, "qemu"));
    verify_static(netif, &fixed);
    static const wifi_setup_network_t automatic = {0};
    ESP_ERROR_CHECK(wifi_ipv4_apply(netif, &automatic, "qemu"));
    esp_netif_ip_info_t ip;
    unsigned tries = 0;
    do {
        ESP_ERROR_CHECK(esp_netif_get_ip_info(netif, &ip));
        if (ip.ip.addr == esp_ip4addr_aton(WIFI_SETUP_IP)) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    } while (++tries < 150);
    ESP_ERROR_CHECK(tries < 150 ? ESP_OK : ESP_ERR_TIMEOUT);
    ESP_LOGI(TAG, "QEMU_SETUP static -> DHCP reacquired address");

    bool requested;
    ESP_ERROR_CHECK(wifi_setup_request_next_boot());
    ESP_ERROR_CHECK(wifi_setup_take_request(&requested));
    ESP_ERROR_CHECK(requested ? ESP_OK : ESP_FAIL);
    ESP_ERROR_CHECK(wifi_setup_take_request(&requested));
    ESP_ERROR_CHECK(!requested ? ESP_OK : ESP_FAIL);
    ESP_LOGI(TAG, "QEMU_SETUP one-shot request consumed");
    static wifi_setup_config_t saved;
    ESP_ERROR_CHECK(!wifi_setup_load(&saved) ? ESP_OK : ESP_FAIL);
    static const wifi_setup_credentials_t legacy = {.ssid="QEMU & WiFi", .password="test+pass"};
    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("net_setup", NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_blob(nvs, "wifi_v1", &legacy, sizeof(legacy)));
    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);
    ESP_ERROR_CHECK(wifi_setup_load(&saved) && !memcmp(&legacy, &saved.credentials, sizeof(legacy)) &&
                    !memcmp(&saved.network, &automatic, sizeof(automatic)) ? ESP_OK : ESP_FAIL);
    ESP_LOGI(TAG, "QEMU_SETUP loaded legacy credentials with DHCP and default names");
#ifdef PRINTSERVER_QEMU_ADMIN_TEST
    // A private, explicitly entered AP for administrator setup regression only.
    ESP_ERROR_CHECK(wifi_setup_ap_save("qemu-private-fixture"));
#endif
    ESP_ERROR_CHECK(wifi_portal_start(netif, NULL, &saved.network, true, "qemu", "QEMU & Printer", true));
    ESP_LOGI(TAG, "QEMU_SETUP ready");
    while (1) {
        wifi_setup_config_t cfg;
        bool reuse;
        if (!wifi_portal_take(&cfg, &reuse)) {
            wifi_portal_poll_scan(qemu_wifi_scan);
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (reuse) cfg.credentials = saved.credentials;
        bool ok = !strcmp(cfg.credentials.ssid, legacy.ssid) && !strcmp(cfg.credentials.password, legacy.password);
        vTaskDelay(pdMS_TO_TICKS(500));
        if (!ok) {
            wifi_setup_config_t stored;
            ESP_ERROR_CHECK(wifi_setup_load(&stored) && !memcmp(&stored, &saved, sizeof(stored)) ? ESP_OK : ESP_FAIL);
            wifi_setup_clear(&stored, sizeof(stored));
            wifi_portal_result(false, NULL, "QEMU trial failed");
        } else {
            ESP_ERROR_CHECK(wifi_setup_save(&cfg));
            wifi_setup_config_t stored;
            ESP_ERROR_CHECK(wifi_setup_load(&stored) && !memcmp(&cfg, &stored, sizeof(cfg)) ? ESP_OK : ESP_FAIL);
            ESP_LOGI(TAG, "QEMU_SETUP saved and read from NVS");
            wifi_portal_result(true, stored.network.static_ip ? stored.network.ip : WIFI_SETUP_IP, NULL);
            vTaskDelay(pdMS_TO_TICKS(5000));
            ESP_ERROR_CHECK(wifi_portal_stop());
            // Read the actual persisted ACL before enabling the job listeners,
            // just as a production boot does.
            ESP_ERROR_CHECK(access_control_init());
            access_control_get(&acl_snapshot);
            const access_config_t *acl = &acl_snapshot;
            for (unsigned i = 0; i < acl->count; i++) {
                const access_device_t *d = &acl->devices[i];
                if (d->address.family == ACCESS_MAC_FAMILY) continue;
                struct sockaddr_storage peer = {0};
                if (d->address.family == 4) {
                    struct sockaddr_in *v4 = (struct sockaddr_in *)&peer;
                    v4->sin_family = AF_INET;
                    memcpy(&v4->sin_addr, d->address.bytes, 4);
                } else {
                    struct sockaddr_in6 *v6 = (struct sockaddr_in6 *)&peer;
                    v6->sin6_family = AF_INET6;
                    memcpy(&v6->sin6_addr, d->address.bytes, 16);
                }
                ESP_ERROR_CHECK(access_control_allows(&peer, NULL, ACCESS_PRINT) ==
                                (!acl->enabled || (d->permissions & ACCESS_PRINT)) ? ESP_OK : ESP_FAIL);
                ESP_ERROR_CHECK(access_control_allows(&peer, NULL, ACCESS_SCAN) ==
                                (!acl->enabled || (d->permissions & ACCESS_SCAN)) ? ESP_OK : ESP_FAIL);
                ESP_ERROR_CHECK(access_control_allows_usbip(&peer, NULL) ==
                                (!acl->enabled || d->permissions == (ACCESS_PRINT | ACCESS_SCAN)) ? ESP_OK : ESP_FAIL);
            }
            ESP_LOGI(TAG, "QEMU_SETUP native USB/IP follows print and scan permissions");
            ESP_ERROR_CHECK(wifi_ipv4_apply(netif, &stored.network, "qemu"));
            if (stored.network.static_ip) {
                verify_static(netif, &stored.network);
                ESP_LOGI(TAG, "QEMU_SETUP static IPv4 and hostname applied");
            }
            snprintf(s_setup_name, sizeof(s_setup_name), "%s", stored.network.name);
            wifi_setup_clear(&cfg, sizeof(cfg));
            wifi_setup_clear(&stored, sizeof(stored));
            wifi_setup_clear(&saved, sizeof(saved));
            return;
        }
        wifi_setup_clear(&cfg, sizeof(cfg));
    }
}
#endif

// Recovery mode: the same NVS operations the boot path performs, without the
// restart. The crash counter must trip on the third boot and reset afterwards.
static void recovery_selftest(void)
{
    nvs_handle_t h;
    uint8_t one = 1, value = 0;
    uint16_t dpi = 0;
    // Run the destructive recovery fixture once per emulated flash. Subsequent
    // boots must retain ordinary settings for persistence and OTA tests.
    ESP_ERROR_CHECK(nvs_flash_init());
    if (nvs_open("qemu_test", NVS_READONLY, &h) == ESP_OK) {
        bool tested = nvs_get_u8(h, "recovery_done", &value) == ESP_OK && value == 1;
        nvs_close(h);
        if (tested) return;
    }
    bool ok = true;
    if (nvs_open("net_setup", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "wifi_v2", one);
        nvs_set_u8(h, "wifi_v1", one);
        nvs_set_u8(h, "ap_pass_v1", one);
        ESP_ERROR_CHECK(nvs_set_u16(h, "print_dpi", 300));
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("lan_admin", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "password_v1", one);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("printer_fw_auth", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "token_v1", one);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("usbip", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "enabled", one);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("cloud_v1", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "config", one);
        nvs_set_u8(h, "sign_p256", one);
        nvs_set_u8(h, "sign_bound", one);
        nvs_set_u8(h, "receipt", one);
        nvs_set_u8(h, "pending", one);
        nvs_set_u8(h, "profile", one);
        nvs_set_u8(h, "opd_dev", one);
        nvs_set_u8(h, "drvpack", one);
        nvs_set_u8(h, "print_optin", one);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("oneprint", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "cloud_v1", one);
        nvs_commit(h);
        nvs_close(h);
    }
    recovery_clear_settings();
    if (nvs_open("net_setup", NVS_READWRITE, &h) == ESP_OK) {
        ok = ok && nvs_get_u8(h, "wifi_v2", &value) == ESP_ERR_NVS_NOT_FOUND;
        ok = ok && nvs_get_u8(h, "wifi_v1", &value) == ESP_ERR_NVS_NOT_FOUND;
        ok = ok && nvs_get_u8(h, "ap_pass_v1", &value) == ESP_OK && value == 1;
        ok = ok && nvs_get_u16(h, "print_dpi", &dpi) == ESP_ERR_NVS_NOT_FOUND;
        ok = ok && nvs_get_u8(h, "setup_once", &value) == ESP_OK && value == 1;
        nvs_erase_key(h, "ap_pass_v1");
        nvs_commit(h);
        nvs_close(h);
    } else {
        ok = false;
    }
    if (nvs_open("lan_admin", NVS_READWRITE, &h) == ESP_OK) {
        ok = ok && nvs_get_u8(h, "password_v1", &value) == ESP_OK && value == 1;
        nvs_erase_key(h, "password_v1");
        nvs_commit(h);
        nvs_close(h);
    } else {
        ok = false;
    }
    if (nvs_open("printer_fw_auth", NVS_READONLY, &h) == ESP_OK) {
        ok = ok && nvs_get_u8(h, "token_v1", &value) == ESP_ERR_NVS_NOT_FOUND;
        nvs_close(h);
    } else {
        ok = false;
    }
    if (nvs_open("usbip", NVS_READONLY, &h) == ESP_OK) {
        ok = ok && nvs_get_u8(h, "enabled", &value) == ESP_ERR_NVS_NOT_FOUND;
        nvs_close(h);
    } else {
        ok = false;
    }
    if (nvs_open("cloud_v1", NVS_READONLY, &h) == ESP_OK) {
        ok = ok && nvs_get_u8(h, "config", &value) == ESP_OK && value == 1;
        ok = ok && nvs_get_u8(h, "sign_p256", &value) == ESP_OK && value == 1;
        ok = ok && nvs_get_u8(h, "sign_bound", &value) == ESP_OK && value == 1;
        ok = ok && nvs_get_u8(h, "receipt", &value) == ESP_ERR_NVS_NOT_FOUND;
        ok = ok && nvs_get_u8(h, "pending", &value) == ESP_ERR_NVS_NOT_FOUND;
        ok = ok && nvs_get_u8(h, "profile", &value) == ESP_ERR_NVS_NOT_FOUND;
        ok = ok && nvs_get_u8(h, "opd_dev", &value) == ESP_ERR_NVS_NOT_FOUND;
        ok = ok && nvs_get_u8(h, "drvpack", &value) == ESP_ERR_NVS_NOT_FOUND;
        ok = ok && nvs_get_u8(h, "print_optin", &value) == ESP_ERR_NVS_NOT_FOUND;
        nvs_close(h);
    } else {
        ok = false;
    }
    if (nvs_open("oneprint", NVS_READONLY, &h) == ESP_OK) {
        ok = ok && nvs_get_u8(h, "cloud_v1", &value) == ESP_ERR_NVS_NOT_FOUND;
        nvs_close(h);
    } else {
        ok = false;
    }
    // Factory reset must wipe every namespace, including ap_pass_v1, lan_admin and cloud_v1.
    if (nvs_open("net_setup", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "ap_pass_v1", one);
        nvs_set_u8(h, "setup_once", one);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("lan_admin", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "password_v1", one);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("oneprint", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "cloud_v1", one);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("recovery", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "boots", 2);
        nvs_commit(h);
        nvs_close(h);
    }
    ok = ok && recovery_factory_clear_nvs();
    ok = ok && nvs_open("net_setup", NVS_READONLY, &h) == ESP_ERR_NVS_NOT_FOUND;
    ok = ok && nvs_open("lan_admin", NVS_READONLY, &h) == ESP_ERR_NVS_NOT_FOUND;
    ok = ok && nvs_open("cloud_v1", NVS_READONLY, &h) == ESP_ERR_NVS_NOT_FOUND;
    ok = ok && nvs_open("oneprint", NVS_READONLY, &h) == ESP_ERR_NVS_NOT_FOUND;
    ok = ok && nvs_open("recovery", NVS_READONLY, &h) == ESP_ERR_NVS_NOT_FOUND;
    recovery_clear_crash_count();
    ok = ok && !recovery_due(0) && !recovery_due(2);
    ok = ok && recovery_note_boot() == 1;
    ok = ok && recovery_note_boot() == 2;
    uint8_t boots = recovery_note_boot();
    ok = ok && boots == 3 && recovery_due(boots);
    recovery_clear_crash_count();
    ok = ok && !recovery_due(recovery_note_boot() - 1);
    recovery_clear_crash_count();
    ESP_LOGI(TAG, "recovery selftest: %s", ok ? "passed" : "FAILED");
    ESP_ERROR_CHECK(ok ? ESP_OK : ESP_FAIL);
    ESP_ERROR_CHECK(nvs_open("qemu_test", NVS_READWRITE, &h));
    ESP_ERROR_CHECK(nvs_set_u8(h, "recovery_done", 1));
    ESP_ERROR_CHECK(nvs_commit(h));
    nvs_close(h);
}

static int lq_sink(void *ctx, const uint8_t *data, size_t n)
{
    (void)data;
    *(size_t *)ctx += n;
    return 0;
}

void app_main(void)
{
    const printer_driver_t *lq = printer_driver_match(0x04b8, 0x003e,
        "MFG:EPSON;MDL:LQ-630K;CMD:ESCPL2K,PRPXL24,OKI5530SC,BDC,D4;");
    size_t lq_bytes = 0;
    printer_io_t lq_io = {.write = lq_sink, .ctx = &lq_bytes};
    ESP_ERROR_CHECK(lq && !strcmp(lq->id, "epson-lq630k") && !lq->test_page(lq, &lq_io, 180, NULL)
                    && lq_bytes == 43275 ? ESP_OK : ESP_FAIL);
    ESP_LOGI(TAG, "QEMU_LQ630K bytes=%u", (unsigned)lq_bytes);
    debug_log_start(16 * 1024);
    recovery_selftest();
    xTaskCreate(ota_confirm_task, "ota_confirm", 3072, NULL, 2, NULL);
    oled_start("qemu");     // no display on the emulated I2C bus: must just say so
#if defined(PRINTSERVER_QEMU_BROTHER_7470D)
    const printer_driver_t *drv = printer_driver_match(0x04f9, 0x0271, NULL);
    ESP_ERROR_CHECK(drv && !strcmp(drv->id, "brother-mfc7470d") ? ESP_OK : ESP_ERR_NOT_FOUND);
#elif defined(PRINTSERVER_QEMU_BROTHER)
    const printer_driver_t *drv = printer_driver_match(0x04f9, 0, "MFG:Brother;CMD:PJL,HBP;MDL:MFC-7360;");
    ESP_ERROR_CHECK(drv ? ESP_OK : ESP_ERR_NOT_FOUND);
#elif defined(PRINTSERVER_QEMU_CLOUD_TEST)
    static usb_printer_info_t printer;
    ESP_ERROR_CHECK(usb_printer_get_info(&printer) ? ESP_OK : ESP_FAIL);
    print_job_set_printer(&printer);
    const printer_driver_t *drv = print_job_driver();
    ESP_ERROR_CHECK(drv && !strcmp(drv->id, "generic-spl2") ? ESP_OK : ESP_FAIL);
#elif defined(PRINTSERVER_QEMU_PROVISIONING)
    const printer_driver_t *drv = printer_driver_match_usb(0x04a9, 0, NULL, "Canon PIXMA MG2580S");
    ESP_ERROR_CHECK(drv && !strcmp(drv->id, "canon-mg2500") && drv->scanner ? ESP_OK : ESP_ERR_NOT_FOUND);
    ESP_LOGI(TAG, "QEMU_MG2580S matched %s", drv->id);
#elif defined(PRINTSERVER_QEMU_HP1020)
    const usb_printer_info_t hp = {
        .vid = 0x03f0, .pid = 0x2b17, .product = "HP LaserJet 1020",
        .device_id = "MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ACL;FWVER:1;",
        .bidirectional = true,
    };
    // Inject the USB identity after enumeration: QEMU has no USB OTG.
    print_job_set_printer(&hp);
    const printer_driver_t *drv = print_job_driver();
    ESP_ERROR_CHECK(drv && !strcmp(drv->id, "hp-zjstream") ? ESP_OK : ESP_ERR_NOT_FOUND);
#elif defined(PRINTSERVER_QEMU_LBP3000)
    const usb_printer_info_t lbp = {
        .vid = 0x04a9, .pid = 0x266a, .product = "Canon LBP3000",
        .device_id = "MFG:Canon;MDL:LBP3000;CMD:CAPT;",
        .bidirectional = true,
    };
    print_job_set_printer(&lbp);
    const printer_driver_t *drv = print_job_driver();
    ESP_ERROR_CHECK(drv && !strcmp(drv->id, "canon-capt-lbp3000") ? ESP_OK : ESP_ERR_NOT_FOUND);
#elif defined(PRINTSERVER_QEMU_G3810)
    const printer_driver_t *drv = printer_driver_find("canon-g3010-ivec");
    ESP_ERROR_CHECK(drv ? ESP_OK : ESP_ERR_NOT_FOUND);
#elif defined(PRINTSERVER_QEMU_HP126)
    // Observed USB PID; the IEEE 1284 string is a synthetic fixture.
    const usb_printer_info_t hp126 = {
        .vid = 0x03f0, .pid = 0x222a, .product = "HP LaserJet Pro MFP M126a",
        .device_id = "MFG:HP;MDL:HP LaserJet Pro MFP M126a;CMD:PJL,PCLMS;",
        .bidirectional = true,
    };
    print_job_set_printer(&hp126);
    const printer_driver_t *drv = print_job_driver();
    ESP_ERROR_CHECK(drv && !drv->color && !drv->scanner && !strcmp(drv->id, "hp-laserjet-m125-m126")
                    ? ESP_OK : ESP_ERR_NOT_FOUND);
#elif defined(PRINTSERVER_QEMU_HP154)
    // VID/PID observed on the customer board; the Device ID is synthetic.
    const usb_printer_info_t hp154 = {
        .vid = 0x03f0, .pid = 0xae2a, .product = "HP Color LaserJet Pro M154a",
        .device_id = "MFG:HP;MDL:HP ColorLaserJet M153-M154;CMD:PJL,PCLXL,PCL,PCLMS;",
        .bidirectional = true,
    };
    print_job_set_printer(&hp154);
    const printer_driver_t *drv = print_job_driver();
    ESP_ERROR_CHECK(drv && drv->color && !drv->scanner && !strcmp(drv->id, "hp-color-laserjet-m153-m154")
                    ? ESP_OK : ESP_ERR_NOT_FOUND);
    ESP_LOGI(TAG, "QEMU_HP154 selected %s", drv->id);
#elif defined(PRINTSERVER_QEMU_ML1915)
    // 04e8:3297 is a family ID. Strings and GET_DEVICE_ID payload are
    // synthetic candidates, not a capture from a physical ML-1915.
    usb_printer_info_t samsung = {
        .vid = 0x04e8, .pid = 0x3297, .product = "Samsung ML-191x 252x Series", .bidirectional = true,
    };
    static const char text[] = "MFG:Samsung;MDL:ML-191x 252x Series;CMD:SPL;CLS:PRINTER;";
    uint8_t reply[sizeof(text) + 1] = {0, sizeof(text) + 1};
    memcpy(reply + 2, text, sizeof(text) - 1);
    ESP_ERROR_CHECK(printer_fw_decode_device_id(reply, sizeof(reply), samsung.device_id, sizeof(samsung.device_id))
                    ? ESP_OK : ESP_FAIL);
    const printer_driver_t *family = printer_driver_find("samsung-ml191x-252x");
    ESP_ERROR_CHECK(family && printer_driver_match_usb(samsung.vid, samsung.pid, NULL, NULL) == family &&
                    printer_driver_match_usb(samsung.vid, samsung.pid, NULL, samsung.product) == family ? ESP_OK : ESP_FAIL);
    ESP_ERROR_CHECK(printer_driver_match_usb(samsung.vid, samsung.pid, "MFG:Samsung;MDL:ML-1915;CMD:SPL;", NULL)
                    == printer_driver_find("samsung-ml1915") ? ESP_OK : ESP_FAIL);
    print_job_set_printer(&samsung);
    const printer_driver_t *drv = print_job_driver();
    ESP_ERROR_CHECK(drv == family && !drv->scanner ? ESP_OK : ESP_ERR_NOT_FOUND);
    ESP_LOGI(TAG, "QEMU_ML1915 family class ID selected %s; shared VID/PID fallback", drv->id);
#else
    const printer_driver_t *drv = print_job_driver();
#endif
    // Synthetic lifecycle (QEMU has no USB OTG controller). Exercise rollover,
    // rejected devices, detach, and a new matched device before HTTP starts.
    for (int i=0; i<34; i++) usb_diag_event(UD_ATTACH, i+1, 0);
    usb_diag_event(UD_NO_PRINT,0,0);
    usb_diag_driver(1,2,NULL);
    usb_diag_event(UD_DETACH,0,0);
    usb_diag_event(UD_ATTACH,2,0);
#ifdef PRINTSERVER_QEMU_G3810
    usb_printer_info_t canon;
    ESP_ERROR_CHECK(usb_printer_get_info(&canon) ? ESP_OK : ESP_FAIL);
    usb_diag_event(UD_IDS, canon.vid, canon.pid);
    usb_diag_event(UD_PRINT_IF, 1, 0x0182);
    usb_diag_event(UD_SCAN_IF, 0, 0x0788);
    print_job_set_printer(&canon);
    s_usb_scan_model = print_job_usb_scan_model();
    ESP_ERROR_CHECK(print_job_usb_driver() == drv && s_usb_scan_model && !strcmp(s_usb_scan_model, "Canon G3010 series")
                    ? ESP_OK : ESP_FAIL);
#elif defined(PRINTSERVER_QEMU_ML1915)
    usb_diag_event(UD_IDS,samsung.vid,samsung.pid);
    usb_diag_driver(samsung.vid,samsung.pid,drv);
#else
    usb_diag_event(UD_IDS,drv->usb_vid,drv->usb_pid);
    usb_diag_driver(drv->usb_vid,drv->usb_pid,drv);
#endif
#ifdef PRINTSERVER_QEMU_G3810
    s_can_scan = s_usb_scan_model != NULL;
#else
    s_can_scan = drv->scanner;
#endif
#if !defined(PRINTSERVER_QEMU_BROTHER) && !defined(PRINTSERVER_QEMU_BROTHER_7470D) && \
    !defined(PRINTSERVER_QEMU_LBP3000) && !defined(PRINTSERVER_QEMU_ML1915) && \
    !defined(PRINTSERVER_QEMU_CLOUD_TEST) && !defined(PRINTSERVER_QEMU_HP154) && !defined(PRINTSERVER_QEMU_G3810) && \
    !defined(PRINTSERVER_QEMU_HP126)
    for (int i = 0; i < drv->nresolutions; i++) {
        print_stats_t st;
        int dpi = drv->resolutions[i];
        esp_err_t err = print_job_test_page(true, dpi, &st);
        ESP_LOGI(TAG, "QEMU_SELFTEST mode=%dx%ddpi bytes=%lu crc32=%08lx err=%s heap_min=%lu", dpi, dpi,
                 (unsigned long)st.bytes, (unsigned long)st.crc32, esp_err_to_name(err),
                 (unsigned long)esp_get_minimum_free_heap_size());
    }

#endif  // these profiles print fixtures via IPP instead

    esp_netif_t *netif = start_openeth();
    (void)netif;
    if (xSemaphoreTake(s_got_ip, pdMS_TO_TICKS(20000)) != pdTRUE) {
        ESP_LOGE(TAG, "no IP address");
        return;
    }
#ifdef PRINTSERVER_QEMU_PROVISIONING
    provision_over_ethernet(netif);
#if CONFIG_LWIP_IPV6
    verify_mac6(netif);
#endif
#endif
    // The scan request acquires it; the scan worker releases it.
#if defined(PRINTSERVER_QEMU_PROVISIONING) || defined(PRINTSERVER_QEMU_BROTHER_7470D)
    status_led_load_preference();
    management_init(&s_settings_hooks);
#endif
#ifndef QEMU_BROTHER_SCAN
    if (s_can_scan) {
        fake_scanner_init(&s_scanner, 0);
        s_scanner.ready_on_interrupt = true;
    }
#endif
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
    const bool needs_spool=true;
#else
    const bool needs_spool=s_can_scan;
#endif
    sbuf_init(needs_spool ? heap_caps_malloc(SCAN_BUF_SIZE, MALLOC_CAP_8BIT) : NULL, needs_spool ? SCAN_BUF_SIZE : 0);
    ESP_LOGI(TAG, "shared buffer %s, free heap %lu (largest block %u)", sbuf_size() ? "allocated" : "MISSING",
             (unsigned long)esp_get_free_heap_size(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    static scan_config_t scfg = {.available = scan_available, .open = scan_open, .close = scan_close,
                                 .wait_open = scan_wait_open,
                                 .uuid = "a4d1e9b2-0b6f-4c3e-9d2a-000000000000"};
#ifdef PRINTSERVER_QEMU_G3810
    scfg.make_model = s_usb_scan_model;
#else
    scfg.make_model = drv->make_model;
#endif
    scfg.failed = usb_diag_scan_failed;
#ifdef QEMU_BROTHER_SCAN
    scfg.acquire_rgb = qemu_brother_scan;
    scfg.escl_available = brother_escl_unavailable;
#else
    if (s_can_scan) {
        scfg.io = fake_scanner_io(&s_scanner);
        scfg.acquire_rgb = qemu_canon_scan;
        scfg.usb_diag = qemu_usb_diag;
    }
#endif
    scan_service_init(&scfg);
    static airprint_config_t cfg = {
        .name = "ESP32 Print Bridge (QEMU)",
        .uuid = "a4d1e9b2-0b6f-4c3e-9d2a-000000000000",
        .port = 631,
        .web_port = 80,
        .get_status = get_status,
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
        .system_active = cloud_system_active,
        .system_route = cloud_system_route,
        .system_print = cloud_system_print,
#endif
        .job_open = job_open,
        .job_wait_open = job_wait_open,
        .job_write = job_write,
#ifdef PRINTSERVER_QEMU_LBP3000
        .job_read = job_read,
#endif
        .job_close = job_close,
        .get_queue = queue_get,
        .queue_open = queue_open,
        .http_handler = http_handler,
        .home_html = SCAN_HOME_HTML,
    };
#ifdef PRINTSERVER_QEMU_PROVISIONING
    if (*s_setup_name) cfg.name = s_setup_name;
    cfg.authorize = access_control_http;
    events_add_source("access", access_control_status_json, NULL);
    usbip_preferences_init();
    events_add_source("usbip", usbip_status_json, NULL);
#endif
#if defined(PRINTSERVER_QEMU_G3810) || defined(PRINTSERVER_QEMU_HP126)
    selftest_probe(drv);
#endif
    static char ieee_id[128];
    snprintf(ieee_id, sizeof(ieee_id), "MFG:%s;MDL:%s;CMD:URF,PWG;CLS:PRINTER;", drv->usb_mfg, drv->usb_mdl);
    cfg.driver = drv;
    cfg.make_model = drv->make_model;
    cfg.device_id = ieee_id;
    printer_target_config_t tcfg;
    printer_target_defaults(&tcfg);
    static const printer_target_hooks_t thooks = {.allow_loopback = true};
    printer_target_init(&tcfg, &thooks);
#ifndef PRINTSERVER_QEMU_G3810
    s_queue_usb = drv;
#endif
    printer_queues_init(cfg.uuid, queue_usb, NULL, true);
    events_add_source("printer", airprint_status_json, NULL);
    events_add_source("scan", scan_service_status_json, NULL);
    events_add_source("target", printer_target_status_json, NULL);
    web_ota_init(ota_enter, ota_leave);
#ifdef PRINTSERVER_QEMU_PROVISIONING
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
    cloud_start(web_ota_busy, ota_enter, ota_leave);
    ESP_LOGI(TAG, "QEMU_CLOUD loopback fixture enabled");
#else
    cloud_start(NULL, ota_enter, ota_leave);
#endif
#endif
    airprint_start(&cfg);
    events_start();
    debug_server_start(NULL);
    const raw9100_backend_t raw = {
        .begin = raw_begin, .ready = raw_ready, .write = raw_write, .flush = raw_flush, .end = raw_end,
#ifdef PRINTSERVER_QEMU_LBP3000
        .capt = raw_ready, .read_reply = raw_reply,
#endif
    };
    ESP_ERROR_CHECK(raw9100_start(&raw));
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGI(TAG, "QEMU_SELFTEST ipp ready");
}

#endif
