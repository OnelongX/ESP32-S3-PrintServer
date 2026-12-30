// Proxy regression for the virtual printer path: a Canon layout with the
// printer on interface 1, USBPRINT's 4-byte GET_DEVICE_ID probe, and one
// 261 KB bulk OUT URB. The fake USB/TCP environment is kept from the earlier
// session test; the virtual-printer proxy no longer claims or hands off the
// physical device, so the old export-state assertions are not used here.
#define ONEPRINT_USBIP_SESSION_TEST
#include "usbip_test_hal.h"
esp_err_t usb_host_device_addr_list_fill(int list_len, uint8_t *addrs, int *count)
{
    if (!addrs || list_len < 1 || !count) return ESP_FAIL;
    addrs[0] = 6;
    *count = 1;
    return ESP_OK;
}
#include "../src/usbip_server.c"

#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)
#define OK(fn) do { CHECK((fn) == ESP_OK); } while (0)
static const usb_device_desc_t device = {.bLength=18, .bDescriptorType=1, .bcdUSB=0x0200,
                                         .bMaxPacketSize0=64, .idVendor=0x04a9, .idProduct=0x176d,
                                         .bNumConfigurations=1, .bcdDevice=0x0100};
// Canon MG2500 layout: interface 0 is the scanner, interface 1 the printer.
static const struct {
    usb_config_desc_t config;
    uint8_t other[53];
} configs = {{9, 2, 62, 2, 1, 0, 0x80, 50}, {
    9,4,0,0,3,0xff,0,0,0, 7,5,0x07,2,64,0,0, 7,5,0x88,2,64,0,0, 7,5,0x89,3,8,0,10,
    9,4,1,0,2,7,1,2,0, 7,5,0x01,2,64,0,0, 7,5,0x82,2,64,0,0,
}};
static unsigned claimed, allocs, frees, live_payloads, resets, flushes, clears, toggles;
static int claim_fail_num = -1, release_fail_num = -1;
static bool cancel_on_claim, stall_config, delay_config;
static bool link_up = true, allowed = true, open, setup_active, power_off_fails;
static TickType_t ticks;
static bool local_shared, local_waiting;
static unsigned returns;
static int dev_token;
static usb_transfer_t *inflight[EP_SLOTS];
static bool halted[EP_SLOTS];
static uint8_t input[300 * 1024], output[2 * USBIP_MAX_PAYLOAD];
static size_t input_len, rd, wr;
static bool enum_exchange, stalled_recv, block_send, fail_large_alloc, fail_all_alloc;
static unsigned write_waits, complete_during_send;
static bool revoke_during_send;
static bool cancel_after_import, cancel_on_events;
static jmp_buf worker_done;
static const char *worker_parts[2];
static unsigned worker_index;
static bool worker_running;

static void expect_snapshot(const char *state, bool listening)
{
    char json[256], want[128];
    int n = snprintf(want, sizeof(want), "{\"state\":\"%s\",\"listening\":%s,\"port\":3240,\"busid\":\"1-1\"}",
                     state, listening ? "true" : "false");
    CHECK(n > 0 && (size_t)n < sizeof(want));
    CHECK(usbip_status_json(NULL, json, sizeof(json)) > n && !strncmp(json, want, n - 1));
    CHECK(usbip_status_json(NULL, json, (size_t)n) == -1);
}

static void complete(unsigned key, usb_transfer_status_t status, int actual)
{
    usb_transfer_t *x = inflight[key];
    CHECK(x && actual >= 0 && actual <= x->num_bytes);
    inflight[key] = NULL;
    x->status = status;
    x->actual_num_bytes = actual;
    x->callback(x);
}

static TickType_t xTaskGetTickCount(void) { return ticks; }
static void vTaskDelay(TickType_t n) { ticks += n; }
static bool usb_printer_share_active(void) { return local_shared; }
static bool usb_printer_local_waiting(void) { return local_waiting; }
static void usb_printer_share_end(void) { CHECK(local_shared && !claimed); local_shared = false; ++returns; }
static bool wifi_connected(void) { return link_up; }
static bool wifi_setup_active(void) { return setup_active; }
static bool wifi_ipv4_on_link(uint32_t local, uint32_t peer) { return local != peer; }
static bool access_control_allows_usbip(const struct sockaddr_storage *peer,
                                        const struct sockaddr_storage *local)
{
    return allowed && local && peer;
}
static int fake_send(int fd, const void *data, size_t n, int flags)
{
    if (worker_running && n > 3) n = 3; // force partial loopback writes
    CHECK(fd == 1 && (flags == 0 || flags == MSG_DONTWAIT));
    if (block_send || write_waits) {
        if (write_waits) --write_waits;
        errno = EAGAIN;
        return -1;
    }
    if (enum_exchange && wr < 8 + USBIP_DEVICE_SIZE) expect_snapshot("attaching", true);
    if (n > 19) n = 19;
    CHECK(n <= sizeof(output) - wr);
    memcpy(output + wr, data, n);
    wr += n;
    // After the IMPORT reply (8 + 312 bytes), let the next event pump cancel
    // the gate so the imported read loop exits deterministically.
    if (cancel_after_import && !cancel_on_events && wr >= 8 + USBIP_DEVICE_SIZE) cancel_on_events = true;
    return (int)n;
}
static int fake_recv(int fd, void *data, size_t n, int flags)
{
    CHECK(fd == 1 && (flags == MSG_DONTWAIT || flags == (MSG_DONTWAIT | MSG_PEEK)));
    if (flags & MSG_PEEK) { errno = EAGAIN; return -1; }
    if (enum_exchange && wr >= 8 + USBIP_DEVICE_SIZE) expect_snapshot("attached", true);
    if (rd == input_len && enum_exchange && wr < 8 + USBIP_DEVICE_SIZE + USBIP_HEADER + 18) {
        errno = EAGAIN;
        return -1;
    }
    if (stalled_recv) { errno = EAGAIN; return -1; }
    if (n > input_len - rd) n = input_len - rd;
    if (n > 23) n = 23;
    memcpy(data, input + rd, n);
    rd += n;
    return (int)n;
}
static int fake_shutdown(int fd, int how)
{
    CHECK(fd == 1 && how == SHUT_RDWR);
    if (enum_exchange) expect_snapshot("disconnecting", true);
    return 0;
}
static void *heap_caps_malloc(size_t n, unsigned caps)
{
    CHECK(n && (caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    void *p = malloc(n);
    CHECK(p);
    ++live_payloads;
    return p;
}
static void heap_caps_free(void *p) { if (p) { CHECK(live_payloads); --live_payloads; free(p); } }

static const usb_printer_info_t printer = {
    .vid = 0x04a9, .pid = 0x176d,
    .device_id = "MFG:Canon;CMD:BJL,BJRaster3,BSCCe,IVEC,IVECPLI;MDL:MG2500 series;CLS:PRINTER;DES:Canon MG2500 series;VER:2.050;STA:10;",
};
static bool usb_printer_get_info(usb_printer_info_t *out) { *out = printer; return true; }
static bool cached_port_valid;
static uint8_t cached_port = 0x18;
static bool usb_printer_cached_port_status(uint8_t *out)
{
    if (!out || !cached_port_valid) return false;
    *out = cached_port;
    return true;
}
static uint8_t reverse_data[64];
static size_t reverse_len;
static size_t usb_printer_usbip_rx_take(uint8_t *out, size_t cap)
{
    if (!out || !cap) return 0;
    size_t n = reverse_len < cap ? reverse_len : cap;
    memcpy(out, reverse_data, n);
    memmove(reverse_data, reverse_data + n, reverse_len - n);
    reverse_len -= n;
    return n;
}

// Scanner passthrough fakes. The Canon-like descriptor uses scanner
// endpoints 0x07/0x88/0x89 and printer endpoints 0x01/0x82.
static bool scan_claimed;
static bool scan_busy;
static unsigned scanner_control_calls, scanner_write_calls, scanner_read_calls;
static uint8_t scanner_last_control;
static bool usb_scanner_is_brother(void) { return false; }
static int usb_scanner_brother_session(uint8_t request, uint8_t reply[5]) { (void)request; (void)reply; return 5; }

static esp_err_t usb_scanner_begin_wait(usb_job_stop_fn stop, void *ctx)
{
    (void)stop, (void)ctx;
    if (scan_busy) return ESP_FAIL;
    CHECK(!scan_claimed);
    scan_claimed = true;
    return ESP_OK;
}
static void usb_scanner_end(void) { CHECK(scan_claimed); scan_claimed = false; }
static bool usb_scanner_active(void) { return scan_claimed; }
static int usb_scanner_write(const uint8_t *data, size_t len, uint32_t timeout)
{
    (void)data, (void)timeout;
    ++scanner_write_calls;
    return (int)len;
}
static int usb_scanner_read(uint8_t *buf, size_t len, uint32_t timeout)
{
    (void)timeout;
    ++scanner_read_calls;
    memset(buf, 0x5a, len);
    return (int)len;
}
static int usb_scanner_read_interrupt(uint8_t *buf, size_t len, uint32_t timeout)
{
    (void)timeout;
    memset(buf, 0x33, len);
    return (int)len;
}
static esp_err_t usb_printer_scanner_control(uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue,
                                             uint16_t wIndex, uint8_t *data, uint16_t len, size_t *actual)
{
    (void)wValue, (void)wIndex;
    ++scanner_control_calls;
    scanner_last_control = bRequest;
    if (actual) *actual = len;
    if (!(bmRequestType & 0x80) && data && len) return ESP_OK;
    if (data && len) memset(data, 0x44, len);
    return ESP_OK;
}
static void usb_printer_proxy_endpoints(uint8_t *printer_out, uint8_t *printer_in,
                                        uint8_t *scanner_out, uint8_t *scanner_in, uint8_t *scanner_intr,
                                        uint8_t *printer_intr)
{
    if (printer_out) *printer_out = 0x01;
    if (printer_in) *printer_in = 0x82;
    if (scanner_out) *scanner_out = 0x07;
    if (scanner_in) *scanner_in = 0x88;
    if (scanner_intr) *scanner_intr = 0x89;
    if (printer_intr) *printer_intr = 0x81;
}
static int usb_printer_read_interrupt(uint8_t *buf, size_t len, uint32_t timeout)
{
    (void)timeout;
    if (!buf || !len) return -1;
    size_t n = len < 8 ? len : 8;
    memset(buf, 0x44, n);
    return (int)n;
}
static esp_err_t usb_printer_get_string(uint8_t index, uint16_t langid, uint8_t *out, size_t cap, size_t *len)
{
    (void)langid;
    static const uint8_t lang[] = {4, 3, 0x09, 0x04};
    if (!out || cap < 4) return ESP_FAIL;
    if (index == 0) {
        memcpy(out, lang, sizeof(lang));
        if (len) *len = sizeof(lang);
        return ESP_OK;
    }
    const char *s = index == 1 ? "Brother" : index == 2 ? "MFC-7470D" : "E69809K4J657251";
    size_t n = strlen(s), d = 2 + 2 * n;
    if (cap < d) return ESP_FAIL;
    out[0] = (uint8_t)d;
    out[1] = 3;
    for (size_t i = 0; i < n; i++) {
        out[2 + 2 * i] = (uint8_t)s[i];
        out[3 + 2 * i] = 0;
    }
    if (len) *len = d;
    return ESP_OK;
}
static uint16_t fake_htons(uint16_t v) { return v; }
static uint32_t fake_inet_addr(const char *s) { (void)s; return 0x0100007f; }
static int fake_socket(int domain, int type, int protocol)
{
    (void)domain, (void)type, (void)protocol;
    return worker_running ? 1 : -1;
}
static int fake_connect(int fd, const void *addr, int len)
{
    (void)fd, (void)addr, (void)len;
    return worker_running ? 0 : -1;
}
static int fake_close(int fd) { (void)fd; return 0; }
static uint8_t streamed[300 * 1024];
static size_t streamed_len;
static size_t stream_limit = (size_t)-1;
static size_t fake_stream_send(StreamBufferHandle_t sb, const void *data, size_t len, TickType_t wait)
{
    CHECK(sb == (StreamBufferHandle_t)1 && wait == pdMS_TO_TICKS(250));
    size_t room = streamed_len < stream_limit ? stream_limit - streamed_len : 0;
    size_t take = len < room ? len : room;
    CHECK(streamed_len + take <= sizeof(streamed));
    if (take) memcpy(streamed + streamed_len, data, take);
    streamed_len += take;
    // A short send models a full stream buffer and blocks for the timeout.
    if (take < len) ticks += wait;
    return take;
}
static size_t fake_stream_receive(StreamBufferHandle_t sb, void *data, size_t len, TickType_t wait)
{
    CHECK(worker_running && sb == (StreamBufferHandle_t)1 && wait > 0);
    if (worker_index < 2 && worker_parts[worker_index]) {
        const char *part = worker_parts[worker_index++];
        size_t n = strlen(part);
        CHECK(n && n <= len);
        memcpy(data, part, n);
        return n;
    }
    // Stop the infinite worker loop after it closes the simulated 9100 socket.
    if (s_proxy_fd < 0) longjmp(worker_done, 1);
    ticks += wait;
    CHECK(ticks <= pdMS_TO_TICKS(6000));
    return 0;
}

static void check_proxy_job(const char *first, const char *second, bool marked)
{
    worker_parts[0] = first;
    worker_parts[1] = second;
    worker_index = 0;
    wr = ticks = 0;
    worker_running = true;
    s_proxy_sb = (StreamBufferHandle_t)1;
    atomic_store(&s_proxy_active, true);
    if (!setjmp(worker_done)) proxy_worker(NULL);
    CHECK(wr == strlen(first) + (second ? strlen(second) : 0));
    CHECK(!memcmp(output, first, strlen(first)));
    if (second) CHECK(!memcmp(output + strlen(first), second, strlen(second)));
    unsigned idle_ms = marked ? 250 : 5000;
    CHECK(ticks >= pdMS_TO_TICKS(idle_ms) && ticks < pdMS_TO_TICKS(idle_ms + 200));
    proxy_finish();
    s_proxy_sb = NULL;
    worker_running = false;
    wr = ticks = 0;
}
static void fake_stream_reset(StreamBufferHandle_t sb) { (void)sb; }

static esp_err_t usb_host_device_open(usb_host_client_handle_t c, uint8_t addr, usb_device_handle_t *d)
{
    CHECK(c && !open && addr == 6);
    *d = &dev_token;
    open = true;
    return ESP_OK;
}
static esp_err_t usb_host_device_close(usb_host_client_handle_t c, usb_device_handle_t d)
{
    CHECK(c && d == &dev_token && !claimed);
    for (unsigned k = 0; k < EP_SLOTS; ++k) CHECK(!inflight[k]);
    open = false;
    return ESP_OK;
}
static esp_err_t usb_host_get_device_descriptor(usb_device_handle_t d, const usb_device_desc_t **out)
{ CHECK(d == &dev_token); *out = &device; return ESP_OK; }
static esp_err_t usb_host_get_active_config_descriptor(usb_device_handle_t d, const usb_config_desc_t **out)
{ CHECK(d == &dev_token); *out = &configs.config; return ESP_OK; }
static esp_err_t usb_host_device_info(usb_device_handle_t d, usb_device_info_t *out)
{ CHECK(d == &dev_token); *out = (usb_device_info_t){.speed=USB_SPEED_FULL, .bMaxPacketSize0=64}; return ESP_OK; }
static esp_err_t usb_host_interface_claim(usb_host_client_handle_t c, usb_device_handle_t d, uint8_t num, uint8_t alt)
{
    CHECK(c && d == &dev_token && num < 2 && !alt && !(claimed & (1u << num)));
    if (num == claim_fail_num) return ESP_FAIL;
    claimed |= 1u << num;
    if (num == 1 && cancel_on_claim) usbip_cancel();
    return ESP_OK;
}
static esp_err_t usb_host_interface_release(usb_host_client_handle_t c, usb_device_handle_t d, uint8_t num)
{
    CHECK(c && d == &dev_token && num < 2 && (claimed & (1u << num)));
    CHECK(usbip_active() || (s_gone && s_fault)); // Gate held during rollback; quarantined USB is never exported.
    if (num == release_fail_num && !s_gone) return ESP_FAIL;
    claimed &= ~(1u << num);
    return ESP_OK;
}
static esp_err_t usb_host_endpoint_halt(usb_device_handle_t d, uint8_t ep)
{ CHECK(d == &dev_token && ep && !halted[ep_key(ep)]); halted[ep_key(ep)] = true; return ESP_OK; }
static esp_err_t usb_host_endpoint_flush(usb_device_handle_t d, uint8_t ep)
{ CHECK(d == &dev_token && halted[ep_key(ep)]); ++flushes; return ESP_OK; }
static esp_err_t usb_host_endpoint_clear(usb_device_handle_t d, uint8_t ep)
{ CHECK(d == &dev_token && halted[ep_key(ep)]); halted[ep_key(ep)] = false; ++clears; return ESP_OK; }
static esp_err_t usb_host_endpoint_reset_data_toggle(usb_device_handle_t d, uint8_t ep)
{ CHECK(d == &dev_token && halted[ep_key(ep)]); ++toggles; return ESP_OK; }
static esp_err_t usb_host_lib_set_root_port_power(bool on)
{
    if (!on) {
        expect_snapshot("disconnecting", true);
        if (power_off_fails) return ESP_FAIL;
        ++resets;
        for (unsigned k = 0; k < EP_SLOTS; ++k)
            if (inflight[k]) complete(k, USB_TRANSFER_STATUS_NO_DEVICE, 0);
        usb_host_client_event_msg_t msg = {.event=USB_HOST_CLIENT_EVENT_DEV_GONE, .dev_gone={s_dev}};
        event_cb(&msg, NULL);
    } else {
        CHECK(!s_dev);
        memset(halted, 0, sizeof(halted));
    }
    return ESP_OK;
}
static esp_err_t usb_host_client_handle_events(usb_host_client_handle_t c, TickType_t wait)
{
    CHECK(c);
    if (cancel_on_events) { cancel_on_events = false; usbip_cancel(); }
    ticks += wait;
    CHECK(ticks < 2 * OUT_TIMEOUT_MS); // Fail instead of waiting forever on a missing reply.
    if (wait && revoke_during_send) { allowed = false; revoke_during_send = false; }
    if (wait && complete_during_send) {
        complete(complete_during_send, USB_TRANSFER_STATUS_COMPLETED, 0);
        complete_during_send = 0;
    }
    if (!delay_config && inflight[0] && inflight[0]->data_buffer[0] == 0 && inflight[0]->data_buffer[1] == 9) {
        complete(0, stall_config ? USB_TRANSFER_STATUS_STALL : USB_TRANSFER_STATUS_COMPLETED, 8);
    }
    if (enum_exchange && inflight[0]) {
        usb_transfer_t *x = inflight[0];
        const uint8_t descriptor[18] = {18,1,0,2,0,0,0,64,0xf9,4,0x34,0x12,0,1,1,2,3,1};
        CHECK(x->num_bytes == 8 + 64 && x->data_buffer[0] == 0x80 && x->data_buffer[1] == 6);
        memcpy(x->data_buffer + 8, descriptor, sizeof(descriptor));
        complete(0, USB_TRANSFER_STATUS_COMPLETED, 8 + sizeof(descriptor));
    }
    return ESP_OK;
}
static esp_err_t usb_host_transfer_alloc(size_t n, int iso, usb_transfer_t **out)
{
    CHECK(n && !iso);
    if (fail_all_alloc || (fail_large_alloc && n > DMA_CHUNK)) return ESP_ERR_NO_MEM;
    usb_transfer_t *x = calloc(1, sizeof(*x) + n);
    CHECK(x);
    x->data_buffer = (uint8_t *)(x + 1);
    ++allocs;
    *out = x;
    return ESP_OK;
}
static esp_err_t usb_host_transfer_free(usb_transfer_t *x)
{
    CHECK(x);
    for (unsigned k = 0; k < EP_SLOTS; ++k) CHECK(x != inflight[k]);
    ++frees;
    free(x);
    return ESP_OK;
}
static esp_err_t usb_host_transfer_submit(usb_transfer_t *x)
{
    unsigned k = ep_key(x->bEndpointAddress);
    CHECK(open && claimed && !halted[k] && !inflight[k] && x->device_handle == &dev_token);
    inflight[k] = x;
    return ESP_OK;
}
static esp_err_t usb_host_transfer_submit_control(usb_host_client_handle_t c, usb_transfer_t *x)
{ CHECK(c && !x->bEndpointAddress); return usb_host_transfer_submit(x); }

static uint32_t word(size_t i)
{
    CHECK(i + 4 <= wr);
    return (uint32_t)output[i] << 24 | (uint32_t)output[i+1] << 16 | (uint32_t)output[i+2] << 8 | output[i+3];
}
static void wire_input(size_t offset, uint16_t op)
{
    memset(input, 0, sizeof(input));
    input[0] = 1; input[1] = 0x11;
    input[2] = (uint8_t)(op >> 8); input[3] = (uint8_t)op;
    rd = wr = 0;
    input_len = offset;
}

int main(void)
{
    check_proxy_job("page\r\n@PJL EOJ\r\n", NULL, true);
    check_proxy_job("raw %%EOF", NULL, false);
    check_proxy_job("page\r\n@PJL E", "OJ\r\n", true);
    check_proxy_job("%!PS-Adobe-3.0\n", "showpage\n%%EOF\n", true);
    s_client = &dev_token;
    ticks = 0;
    CHECK(open_device(6));
    CHECK(atomic_load(&s_attached));
    CHECK(s_printer_if == 1 && s_printer_rank > 0);

    uint8_t cfg[64];
    unsigned n = proxy_config(cfg, sizeof(cfg));
    CHECK(n == 32);
    CHECK(cfg[2] == 32 && cfg[3] == 0 && cfg[4] == 1);
    CHECK(cfg[10] == 4 && cfg[11] == 0 && cfg[13] == 2 && cfg[14] == 7 && cfg[15] == 1 && cfg[16] == 2);
    CHECK(cfg[18 + 1] == 5 && cfg[18 + 2] == 0x01);
    CHECK(cfg[25 + 1] == 5 && cfg[25 + 2] == 0x82);

    memset(s_urbs, 0, sizeof(s_urbs));
    atomic_store(&s_gate, EXPORTED);
    atomic_store(&s_attached, true);
    atomic_store(&s_denial, ALLOWED);
    s_fault = false;
    s_gone = false;
    link_up = true;
    allowed = true;
    s_proxy_sb = (StreamBufferHandle_t)1;
    s_proxy_fd = -1;
    atomic_store(&s_proxy_active, true);
    session_t ps = {.fd = 1, .imported = true, .local = {AF_INET, 0, 1}, .peer = {AF_INET, 0, 2},
                    .acl_at = ticks, .idle_at = ticks};

    // USBPRINT probes GET_DEVICE_ID with wLength=4; the reply must start with
    // the two-byte 1284 string length, not the bare string.
    usbip_request_t id = {.command = USBIP_CMD_SUBMIT, .seq = 100, .ep = 0, .in = true,
                          .length = 1024, .setup = {0xA1, 0, 0, 0, 0, 0, 0x04, 0}};
    wr = 0;
    CHECK(proxy_request(&ps, &id));
    size_t idlen = strlen(printer.device_id);
    CHECK(wr == 48 + 4);
    CHECK(word(4) == 100 && word(24) == 4);
    CHECK(output[48] == (uint8_t)(idlen >> 8) && output[49] == (uint8_t)idlen);
    CHECK(output[50] == 'M' && output[51] == 'F');

    // String descriptor 0 (LANGID) is the only string the cleared device
    // descriptor can reference.
    usbip_request_t lang = {.command = USBIP_CMD_SUBMIT, .seq = 102, .ep = 0, .in = true,
                            .length = 255, .setup = {0x80, 6, 0x00, 0x03, 0x09, 0x04, 0xff, 0x00}};
    wr = 0;
    CHECK(proxy_request(&ps, &lang));
    CHECK(wr == 48 + 4);
    CHECK(!memcmp(output + 48, "\x04\x03\x09\x04", 4));

    // UNLINK is acknowledged for any endpoint, not just EP0.
    usbip_request_t un = {.command = USBIP_CMD_UNLINK, .seq = 103, .ep = 1, .in = false};
    wr = 0;
    CHECK(proxy_request(&ps, &un));
    CHECK(wr == 48 && word(0) == USBIP_RET_UNLINK && word(4) == 103);

    // Standard control OUT: SET_CONFIGURATION is acknowledged without touching
    // the physical printer (the proxy does not own it).
    usbip_request_t setcfg = {.command = USBIP_CMD_SUBMIT, .seq = 105, .ep = 0, .in = false,
                              .length = 0, .setup = {0x00, 9, 1, 0, 0, 0, 0, 0}};
    wr = 0;
    CHECK(proxy_request(&ps, &setcfg));
    CHECK(wr == 48 && word(4) == 105 && word(20) == 0 && word(24) == 0);

    // Printer-class SOFT_RESET (0x21/0) is acknowledged, not forwarded.
    usbip_request_t soft = {.command = USBIP_CMD_SUBMIT, .seq = 106, .ep = 0, .in = false,
                            .length = 0, .setup = {0x21, 0, 0, 0, 0, 0, 0, 0}};
    wr = 0;
    CHECK(proxy_request(&ps, &soft));
    CHECK(wr == 48 && word(4) == 106 && word(20) == 0 && word(24) == 0);

    // GET_PORT_STATUS returns the stable "selected, no error" byte.
    usbip_request_t port = {.command = USBIP_CMD_SUBMIT, .seq = 107, .ep = 0, .in = true,
                            .length = 1, .setup = {0xA1, 1, 0, 0, 0, 0, 1, 0}};
    wr = 0;
    CHECK(proxy_request(&ps, &port));
    CHECK(wr == 48 + 1 && word(4) == 107 && word(24) == 1);
    CHECK(output[48] == 0x18);

    // The cached status is served when the local driver has read one.
    cached_port = 0x20;
    cached_port_valid = true;
    wr = 0;
    usbip_request_t paper = {.command = USBIP_CMD_SUBMIT, .seq = 109, .ep = 0, .in = true,
                             .length = 1, .setup = {0xA1, 1, 0, 0, 0, 0, 1, 0}};
    CHECK(proxy_request(&ps, &paper));
    CHECK(wr == 48 + 1 && word(4) == 109 && output[48] == 0x20);
    cached_port_valid = false;
    cached_port = 0x18;

    // Scanner export: the virtual config gains the scanner interface; vendor
    // controls and scanner endpoints route to the local scanner API, the
    // local-scan busy path is a clean EIO, and the printer path is unchanged.
    usbip_scanner_export_enable(true);
    CHECK(s_scan_if == 0); // Canon-like: scanner interface 0
    n = proxy_config(cfg, sizeof(cfg));
    CHECK(n == 62);
    CHECK(cfg[4] == 2);
    CHECK(cfg[9 + 2] == 0 && cfg[9 + 5] == 7);
    CHECK(cfg[32 + 2] == 1 && cfg[32 + 5] == 0xff);
    CHECK(cfg[41 + 2] == 0x07 && cfg[48 + 2] == 0x88 && cfg[55 + 2] == 0x89);
    CHECK(exported_interfaces() == 2);
    CHECK(!scan_claimed);

    usbip_request_t scan_ctl = {.command = USBIP_CMD_SUBMIT, .seq = 200, .ep = 0, .in = true,
                                .length = 8, .setup = {0xC0, 1, 2, 0, 0x00, 0, 8, 0}};
    wr = 0;
    CHECK(proxy_request(&ps, &scan_ctl));
    CHECK(scan_claimed);
    CHECK(scanner_control_calls == 1 && scanner_last_control == 1);
    CHECK(wr == 48 + 8 && word(4) == 200 && word(24) == 8);
    CHECK(output[48] == 0x44);

    memset(input, 0x37, 32);
    input_len = 32;
    rd = wr = 0;
    usbip_request_t scan_out = {.command = USBIP_CMD_SUBMIT, .seq = 201, .ep = 0x07, .in = false,
                                .length = 32};
    CHECK(proxy_request(&ps, &scan_out));
    CHECK(scanner_write_calls == 1 && wr == 48 && word(24) == 32);
    wr = 0;
    usbip_request_t scan_in = {.command = USBIP_CMD_SUBMIT, .seq = 202, .ep = 0x88, .in = true,
                               .length = 32};
    CHECK(proxy_request(&ps, &scan_in));
    CHECK(scanner_read_calls == 1 && wr == 48 + 32 && word(24) == 32);
    CHECK(output[48] == 0x5a && output[79] == 0x5a);
    wr = 0;
    usbip_request_t scan_intr = {.command = USBIP_CMD_SUBMIT, .seq = 203, .ep = 0x89, .in = true,
                                 .length = 8};
    CHECK(proxy_request(&ps, &scan_intr));
    CHECK(wr == 48 + 8 && output[48] == 0x33);

    proxy_scan_end();
    CHECK(!scan_claimed);
    scan_busy = true;
    usbip_request_t scan_busy_req = {.command = USBIP_CMD_SUBMIT, .seq = 204, .ep = 0, .in = true,
                                     .length = 8, .setup = {0xC0, 1, 2, 0, 0x00, 0, 8, 0}};
    wr = 0;
    CHECK(proxy_request(&ps, &scan_busy_req));
    CHECK(wr == 48 && word(4) == 204 && word(20) == (uint32_t)-UIP_EIO);
    scan_busy = false;
    CHECK(!scan_claimed);

    wr = 0;
    usbip_request_t printer_id2 = {.command = USBIP_CMD_SUBMIT, .seq = 205, .ep = 0, .in = true,
                                   .length = 1024, .setup = {0xA1, 0, 0, 0, 0, 0, 0x04, 0}};
    CHECK(proxy_request(&ps, &printer_id2));
    CHECK(wr == 48 + 4 && output[48] == (uint8_t)(idlen >> 8));

    // Bulk IN forwards queued reverse data; empty returns a zero-length reply.
    reverse_data[0] = 0x41;
    reverse_data[1] = 0x42;
    reverse_len = 2;
    wr = 0;
    usbip_request_t bin = {.command = USBIP_CMD_SUBMIT, .seq = 110, .ep = 0x82, .in = true,
                           .length = 16};
    CHECK(proxy_request(&ps, &bin));
    CHECK(wr == 48 + 2 && word(4) == 110 && word(24) == 2);
    CHECK(output[48] == 0x41 && output[49] == 0x42);
    CHECK(reverse_len == 0);
    wr = 0;
    usbip_request_t bin_empty = {.command = USBIP_CMD_SUBMIT, .seq = 111, .ep = 0x82, .in = true,
                                 .length = 16};
    CHECK(proxy_request(&ps, &bin_empty));
    CHECK(wr == 48 && word(24) == 0);

    // One usbprint test page is a single 261 KB bulk OUT URB; it must stream
    // through proxy_write instead of being rejected at 64 KiB.
    memset(input, 0x41, 261187);
    input_len = 261187;
    rd = wr = 0;
    streamed_len = 0;
    usbip_request_t out = {.command = USBIP_CMD_SUBMIT, .seq = 101, .ep = 1, .in = false,
                           .length = 261187};
    CHECK(proxy_request(&ps, &out));
    CHECK(wr == 48 && word(24) == 261187);
    CHECK(streamed_len == 261187);
    CHECK(!memcmp(streamed, input, 16) &&
          !memcmp(streamed + 261187 - 16, input + 261187 - 16, 16));

    // An aborted proxy job reports EIO without streaming the tail.
    stream_limit = 0;
    atomic_store(&s_proxy_active, false);
    memset(input, 0x43, 1024);
    input_len = 1024;
    rd = wr = 0;
    streamed_len = 0;
    usbip_request_t aborted = {.command = USBIP_CMD_SUBMIT, .seq = 108, .ep = 1, .in = false,
                               .length = 1024};
    CHECK(proxy_request(&ps, &aborted));
    CHECK(wr == 48 && word(4) == 108 && word(20) == (uint32_t)-UIP_EIO && word(24) == 0);
    CHECK(!streamed_len);
    stream_limit = (size_t)-1;
    atomic_store(&s_proxy_active, true);

    // proxy_write backpressure: a full stream buffer must not report success;
    // the 30 s budget bounds the block, and cancellation stops it earlier.
    uint8_t chunk[1024];
    memset(chunk, 0x5A, sizeof(chunk));
    s_proxy_sb = (StreamBufferHandle_t)1;
    atomic_store(&s_proxy_active, true);
    stream_limit = sizeof(chunk);
    streamed_len = 0;
    ticks = 0;
    CHECK(proxy_write(chunk, sizeof(chunk)));
    CHECK(streamed_len == sizeof(chunk));
    stream_limit = 0;
    streamed_len = 0;
    ticks = 0;
    CHECK(!proxy_write(chunk, sizeof(chunk)));
    CHECK(streamed_len == 0 && ticks >= 30000);
    atomic_store(&s_proxy_active, false);
    ticks = 0;
    CHECK(!proxy_write(chunk, sizeof(chunk)));
    CHECK(ticks < 30000);
    atomic_store(&s_proxy_active, true);
    stream_limit = (size_t)-1;
    memset(input, 0x42, 1024);
    input_len = 1024;
    rd = wr = 0;
    streamed_len = 0;
    ticks = 0;

    // Rejected OUT URB with payload must drain its payload bytes so framing stays aligned,
    // and an oversized vendor scanner control IN (wLength > 512) must return -EIO safely.
    {
        memset(input, 0xaa, 32);
        input_len = 32;
        rd = wr = 0;
        usbip_request_t rej = {.command = USBIP_CMD_SUBMIT, .seq = 105, .ep = 0, .in = false,
                               .length = 32, .rejection = -UIP_EPIPE};
        CHECK(proxy_request(&ps, &rej));
        CHECK(rd == 32 && wr == 48 && word(20) == (uint32_t)-UIP_EPIPE);

        s_scan_export = true;
        s_scan_if = 1;
        scanner_control_calls = 0;
        rd = wr = input_len = 0;
        usbip_request_t big_ctl = {.command = USBIP_CMD_SUBMIT, .seq = 106, .ep = 0, .in = true,
                                   .setup = {0xc0, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04}};
        CHECK(proxy_request(&ps, &big_ctl));
        CHECK(scanner_control_calls == 0 && wr == 48 && word(20) == (uint32_t)-UIP_EIO);
    }

    // ACL refresh: a revoked peer makes the next OUT fail before any data.
    allowed = false;
    ticks += 2001; // > ACL_INTERVAL_MS (2000)
    memset(input, 0x42, 1024);
    input_len = 1024;
    rd = wr = 0;
    streamed_len = 0;
    usbip_request_t revoked = {.command = USBIP_CMD_SUBMIT, .seq = 104, .ep = 1, .in = false,
                               .length = 1024};
    CHECK(!proxy_request(&ps, &revoked));
    CHECK(!wr && !streamed_len);
    allowed = true;

    atomic_store(&s_proxy_active, false);
    s_proxy_sb = NULL;
    atomic_store(&s_gate, FREE);
    atomic_store(&s_attached, false);

    // Proxy IMPORT: no physical claim/handoff; 8+312 reply; a canceled gate
    // ends the session and returns FREE.
    memset(s_urbs, 0, sizeof(s_urbs));
    atomic_store(&s_gate, FREE);
    atomic_store(&s_attached, true);
    atomic_store(&s_denial, ALLOWED);
    s_fault = false;
    s_gone = false;
    link_up = true;
    allowed = true;
    wire_input(8 + USBIP_BUSID_SIZE, USBIP_REQ_IMPORT);
    memcpy(input + 8, "1-1", 4);
    cancel_after_import = true;
    cancel_on_events = false;
    session_t is = {.fd = 1, .local = {AF_INET, 0, 1}, .peer = {AF_INET, 0, 2}};
    serve(&is);
    cancel_after_import = false;
    CHECK(wr == 8 + USBIP_DEVICE_SIZE);
    CHECK(word(4) == 0);
    CHECK(!memcmp(output + 8 + 256, "1-1", 4));
    CHECK(atomic_load(&s_gate) == FREE);

    puts("USB/IP proxy: Canon interface-1 descriptor, 1284 prefix, string 0, control/cached status, reverse IN, any-endpoint UNLINK, ACL revoke, abort EIO, IMPORT, scanner export/config/routing/busy, backpressure and 261 KB bulk OUT passed (fake USB)");
    return 0;
}
