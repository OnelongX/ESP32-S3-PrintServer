// Test the production session state machine. The fake never completes a USB
// transfer synchronously, and errors out on a DMA free before its callback.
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

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)
#define OK(fn) do { CHECK((fn) == ESP_OK); } while (0)
static const usb_device_desc_t device = {.idVendor=0x04f9, .idProduct=0x1234,
                                         .bNumConfigurations=1, .bcdDevice=0x0100};
// Printer with bulk pipes plus a vendor-specific interface with interrupt IN.
static const struct {
    usb_config_desc_t config;
    uint8_t other[39];
} configs = {{9, 2, 48, 2, 1, 0, 0x80, 50}, {
    9,4,0,0,2,7,1,2,0, 7,5,0x01,2,64,0,0, 7,5,0x81,2,64,0,0,
    9,4,1,0,1,0xff,0,0,0, 7,5,0x82,3,8,0,10,
}};
static unsigned claimed, allocs, frees, live_payloads, resets, flushes, clears, toggles;
static int claim_fail_num = -1, release_fail_num = -1;
static bool cancel_on_claim, stall_config, delay_config;
static bool link_up = true, allowed = true, open, setup_active, power_off_fails;
static TickType_t ticks;
static bool local_shared, local_busy, cancel_handoff, local_waiting;
static unsigned handoffs, returns, physical_detaches;
static int dev_token;
static usb_transfer_t *inflight[EP_SLOTS];
static bool halted[EP_SLOTS];
static uint8_t input[9000], output[2 * USBIP_MAX_PAYLOAD];
static size_t input_len, rd, wr;
static bool enum_exchange, stalled_recv, block_send, fail_large_alloc, fail_all_alloc;
static unsigned write_waits, complete_during_send;
static bool revoke_during_send;
static void expect_diag(const char *err, const char *denied)
{
    char json[256], field[64];
    CHECK(usbip_status_json(NULL, json, sizeof(json)) > 0);
    snprintf(field, sizeof(field), "\"lastError\":\"%s\"", err);
    CHECK(strstr(json, field));
    snprintf(field, sizeof(field), "\"lastDenied\":\"%s\"", denied);
    CHECK(strstr(json, field));
}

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
static void usb_printer_share_detached(void) { ++physical_detaches; }
static bool usb_printer_share_begin(usb_job_stop_fn stop, void *ctx)
{
    CHECK(!local_shared && !claimed);
    expect_snapshot("waiting", true);
    if (cancel_handoff) { usbip_cancel(); return false; }
    if (stop(ctx)) return false;
    if (local_busy) { ticks += 100; local_busy = false; }
    local_shared = true;
    ++handoffs;
    return true;
}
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
    CHECK(fd == 1 && flags == MSG_DONTWAIT);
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
static void expect_reply(size_t i, uint32_t cmd, uint32_t seq, int status, unsigned actual)
{ CHECK(word(i) == cmd && word(i+4) == seq && word(i+20) == (uint32_t)status && word(i+24) == actual); }
static void wire_input(size_t offset, uint16_t op)
{
    memset(input, 0, sizeof(input));
    input[0] = 1; input[1] = 0x11;
    input[2] = (uint8_t)(op >> 8); input[3] = (uint8_t)op;
    rd = wr = 0;
    input_len = offset;
}
static void request(session_t *s, uint32_t seq, unsigned ep, bool in, unsigned length, uint32_t flags)
{
    usbip_request_t r = {.command=USBIP_CMD_SUBMIT, .seq=seq, .ep=ep, .in=in, .length=length, .flags=flags};
    CHECK(process_request(s, &r));
}
static void unlink_seq(session_t *s, unsigned seq, unsigned target)
{
    usbip_request_t r = {.command=USBIP_CMD_UNLINK, .seq=seq, .unlink_seq=target};
    CHECK(process_request(s, &r));
}

int main(void)
{
    s_client = &dev_token;
    session_t s = {.fd=1, .local={AF_INET,0,1}, .peer={AF_INET,0,2}};
    expect_snapshot("disabled", false);
    atomic_store(&s_service, SERVICE_FAILED);
    expect_snapshot("start_failed", false);
    atomic_store(&s_service, SERVICE_LISTENING);
    expect_snapshot("wait_usb", true);
    CHECK(open_device(6) && usbip_attached());
    expect_snapshot("ready", true);

    // Idle mounted device + queued local work: only a full grace period with
    // no USB traffic hands the device back. A recent request keeps it remote.
    local_waiting = true;
    session_t hs = {.imported = true, .idle_at = 100};
    CHECK(!local_handback_due(&hs, 100 + LOCAL_HANDBACK_MS - 1));
    CHECK(local_handback_due(&hs, 100 + 2 * LOCAL_HANDBACK_MS));
    hs.idle_at = 100 + 2 * LOCAL_HANDBACK_MS - 1;
    CHECK(!local_handback_due(&hs, 100 + 2 * LOCAL_HANDBACK_MS));
    hs.idle_at = 100;
    local_waiting = false;
    CHECK(!local_handback_due(&hs, 100 + 2 * LOCAL_HANDBACK_MS));
    hs.imported = false;
    local_waiting = true;
    CHECK(!local_handback_due(&hs, 100 + 2 * LOCAL_HANDBACK_MS));
    local_waiting = false;

    link_up = false;
    expect_snapshot("network_paused", true);
    link_up = true;
    setup_active = true;
    expect_snapshot("network_paused", true);
    setup_active = false;
    wire_input(8, USBIP_REQ_LIST);
    serve(&s);
    CHECK(wr == 12 + USBIP_DEVICE_SIZE + 8 && word(8) == 1);
    CHECK(!memcmp(output + 12 + 256, "1-1", 4));
    CHECK(!memcmp(output + wr - 8, (uint8_t[]){7,1,2,0,0xff,0,0,0}, 8));
    allowed = false;
    rd = wr = 0;
    serve(&s);
    CHECK(!rd && !wr);
    expect_diag("none", "allowlist");
    allowed = true;
    s.peer.addr = s.local.addr;
    serve(&s);
    CHECK(!rd && !wr);
    expect_diag("none", "subnet");
    s.peer.addr = 2;
    stalled_recv = true;
    serve(&s);
    stalled_recv = false;
    expect_diag("handshake_timeout", "subnet");
    ticks = 0;
    CHECK(usbip_maintenance_begin());
    expect_snapshot("maintenance", true);
    serve(&s);
    CHECK(wr == 12 && word(8) == 0);
    usbip_maintenance_end();

    // Fail the second claim in a framed IMPORT. Keep the device enumerated
    // so the next client can retry without waiting for a power cycle.
    wire_input(8 + USBIP_BUSID_SIZE, USBIP_REQ_IMPORT);
    memcpy(input + 8, "1-1", 4);
    input[8] = '2';
    serve(&s);
    CHECK(wr == 8 && word(4) == 1);
    expect_diag("busid", "subnet");
    input[8] = '1'; rd = wr = 0;
    claim_fail_num = 1;
    serve(&s);
    expect_diag("usb_claim", "subnet");
    CHECK(wr == 8 && word(4) == 1);
    CHECK(usbip_attached() && !usbip_active() && open && !claimed && !s_claimed && !resets);
    claim_fail_num = -1;

    rd = wr = 0;
    cancel_handoff = true;
    serve(&s);
    cancel_handoff = false;
    CHECK(!local_shared && !usbip_active() && !claimed);
    atomic_store(&s_enabled, false);
    expect_snapshot("disabled", true);
    rd = wr = 0;
    serve(&s);
    CHECK(!rd && !wr && !claimed && !local_shared);
    atomic_store(&s_enabled, true);

    // Cancellation while the gate is reserved must also roll back claims.
    rd = wr = 0;
    cancel_on_claim = true;
    serve(&s);
    CHECK(!wr && usbip_attached() && !usbip_active() && open && !claimed && !s_claimed && !resets);
    cancel_on_claim = false;

    // Complete an actual framed IMPORT -> GET_DESCRIPTOR -> disconnect.
    wire_input(8 + USBIP_BUSID_SIZE + USBIP_HEADER, USBIP_REQ_IMPORT);
    memcpy(input + 8, "1-1", 4);
    uint8_t *h = input + 8 + USBIP_BUSID_SIZE;
    usbip_put32(h, USBIP_CMD_SUBMIT); usbip_put32(h + 4, 41); usbip_put32(h + 8, (1u << 16) | 6);
    usbip_put32(h + 12, 1); usbip_put32(h + 24, 18); usbip_put32(h + 32, UINT32_MAX);
    memcpy(h + 40, (uint8_t[]){0x80,6,0,1,0,0,18,0}, 8);
    local_busy = true;
    enum_exchange = true;
    serve(&s);
    enum_exchange = false;
    size_t after_import = 8 + USBIP_DEVICE_SIZE;
    CHECK(word(0) == 0x01110003 && word(4) == 0);
    expect_reply(after_import, USBIP_RET_SUBMIT, 41, 0, 18);
    CHECK(output[after_import + USBIP_HEADER + 8] == 0xf9 && wr == after_import + USBIP_HEADER + 18);
    CHECK(resets == 1 && !usbip_active() && !s_dev && allocs == frees && !live_payloads);
    CHECK(!local_busy && handoffs == returns && !physical_detaches);
    expect_snapshot("wait_usb", true);
    expect_diag("none", "none");

    CHECK(open_device(6) && claim_all());
    atomic_store(&s_gate, EXPORTED);
    wr = rd = 0; input_len = 8192;
    memset(input, 0x23, 4096); memset(input + 4096, 0x56, 4096);
    request(&s, 1, 1, false, 8192, USBIP_ZERO_PACKET);
    request(&s, 2, 1, false, 0, 0);
    request(&s, 3, 2, true, 16, USBIP_SHORT_NOT_OK);
    CHECK(progress(&s) && rd == 8192);
    usb_transfer_t *bulk = inflight[1], *intr = inflight[18];
    CHECK(bulk && intr && bulk->num_bytes == 4096 && !bulk->flags && intr->num_bytes == 16);
    CHECK(bulk->data_buffer[0] == 0x23);
    memset(intr->data_buffer, 0x5a, 5);
    complete(18, USB_TRANSFER_STATUS_COMPLETED, 5);
    CHECK(progress(&s));
    expect_reply(0, USBIP_RET_SUBMIT, 3, -UIP_EREMOTEIO, 5);
    CHECK(wr == USBIP_HEADER + 5 && output[wr-1] == 0x5a);
    complete(1, USB_TRANSFER_STATUS_COMPLETED, 4096);
    CHECK(progress(&s) && inflight[1] == bulk && bulk->data_buffer[0] == 0x56);
    CHECK(bulk->num_bytes == 4096 && bulk->flags == USB_TRANSFER_FLAG_ZERO_PACK);
    complete(1, USB_TRANSFER_STATUS_COMPLETED, 4096);
    CHECK(progress(&s) && inflight[1] && !inflight[1]->num_bytes);
    expect_reply(USBIP_HEADER + 5, USBIP_RET_SUBMIT, 1, 0, 8192);
    complete(1, USB_TRANSFER_STATUS_COMPLETED, 0);
    CHECK(progress(&s));
    expect_reply(2 * USBIP_HEADER + 5, USBIP_RET_SUBMIT, 2, 0, 0);

    wr = 0;
    request(&s, 5, 1, true, 13, 0);
    request(&s, 6, 1, true, 13, 0);
    CHECK(progress(&s) && inflight[17] && inflight[17]->num_bytes == 64);
    unlink_seq(&s, 7, 6); // queued; never submitted to USB
    expect_reply(0, USBIP_RET_UNLINK, 7, -UIP_ECONNRESET, 0);
    unlink_seq(&s, 8, 5); // running; wait for callback before replying or freeing
    CHECK(flushes == 1 && wr == USBIP_HEADER && frees + 1 == allocs);
    complete(17, USB_TRANSFER_STATUS_CANCELED, 0);
    CHECK(progress(&s) && clears == 1 && !toggles && frees == allocs);
    expect_reply(USBIP_HEADER, USBIP_RET_UNLINK, 8, -UIP_ECONNRESET, 0);
    unlink_seq(&s, 9, 5);
    expect_reply(2 * USBIP_HEADER, USBIP_RET_UNLINK, 9, 0, 0);

    // Windows can send SET_CONFIGURATION again during enumeration. The
    // bridge must keep its claims and endpoint mapping usable afterwards.
    usbip_request_t config = {.command=USBIP_CMD_SUBMIT, .seq=12, .setup={0,9,1}};
    wr = 0;
    CHECK(process_request(&s, &config) && progress(&s) && inflight[0]);
    complete(0, USB_TRANSFER_STATUS_COMPLETED, 8);
    CHECK(progress(&s) && claimed == 3 && s_eps[17].mps == 64);
    expect_reply(0, USBIP_RET_SUBMIT, 12, 0, 0);

    // The guest hub reset must not disturb a physical USB transfer.
    request(&s, 13, 1, true, 64, 0);
    CHECK(progress(&s) && inflight[17]);
    usb_transfer_t *pending = inflight[17];
    usbip_request_t port_reset = {.command = USBIP_CMD_SUBMIT, .seq = 16,
                                  .setup = {0x23, 3, 4, 0, 1, 0}};
    wr = 0;
    CHECK(process_request(&s, &port_reset) && progress(&s));
    expect_reply(0, USBIP_RET_SUBMIT, 16, -UIP_EBUSY, 0);
    CHECK(wr == USBIP_HEADER && !inflight[0] && inflight[17] == pending &&
          usbip_active() && claimed == 3 && resets == 1 && flushes == 1);
    halted[17] = true; // hardware stalls the pipe before delivering callback
    complete(17, USB_TRANSFER_STATUS_STALL, 0);
    CHECK(progress(&s) && s_halted[17]);
    expect_reply(USBIP_HEADER, USBIP_RET_SUBMIT, 13, -UIP_EPIPE, 0);
    usbip_request_t clear = {.command=USBIP_CMD_SUBMIT, .seq=14, .setup={2,1,0,0,0x81}};
    CHECK(process_request(&s, &clear) && progress(&s) && inflight[0]);
    request(&s, 15, 1, true, 64, 0);
    CHECK(progress(&s) && !inflight[17]); // do not bypass pending toggle reset
    complete(0, USB_TRANSFER_STATUS_COMPLETED, 8);
    CHECK(progress(&s) && inflight[17] && !s_halted[17] && clears == 2 && toggles == 1);
    expect_reply(2 * USBIP_HEADER, USBIP_RET_SUBMIT, 14, 0, 0);
    complete(17, USB_TRANSFER_STATUS_COMPLETED, 0);
    CHECK(progress(&s));
    expect_reply(3 * USBIP_HEADER, USBIP_RET_SUBMIT, 15, 0, 0);

    // Unlike PORT_RESET, Printer Class SOFT_RESET reaches the device.
    usbip_request_t soft_reset = {.command = USBIP_CMD_SUBMIT, .seq = 17, .setup = {0x23, 2}};
    wr = 0;
    CHECK(process_request(&s, &soft_reset) && progress(&s) && !wr && inflight[0]);
    CHECK(!memcmp(inflight[0]->data_buffer, soft_reset.setup, sizeof(soft_reset.setup)));
    complete(0, USB_TRANSFER_STATUS_COMPLETED, 8);
    CHECK(progress(&s) && resets == 1);
    expect_reply(0, USBIP_RET_SUBMIT, 17, 0, 0);

    // A full scan-sized bulk IN request stays byte-exact across chunk and
    // TCP packet boundaries. The last read ends early with a USB short packet.
    wr = 0;
    request(&s, 50, 1, true, USBIP_MAX_PAYLOAD, 0);
    CHECK(progress(&s) && s_large_dma);
    unsigned len = 0, submits = 0;
    usb_transfer_t *scanner = inflight[17];
    while (inflight[17]) {
        CHECK(inflight[17] == scanner && scanner->num_bytes <= 127 * 64);
        unsigned n = submits == 8 ? 173 : 127 * 64;
        for (unsigned j = 0; j < n; ++j) scanner->data_buffer[j] = (uint8_t)((len + j) * 41u);
        complete(17, USB_TRANSFER_STATUS_COMPLETED, n);
        len += n;
        ++submits;
        CHECK(progress(&s));
    }
    CHECK(submits == 9 && !s_large_dma && wr == USBIP_HEADER + len);
    expect_reply(0, USBIP_RET_SUBMIT, 50, 0, len);
    for (unsigned j = 0; j < len; ++j) CHECK(output[USBIP_HEADER + j] == (uint8_t)(j * 41u));

    wr = 0;
    fail_large_alloc = true;
    request(&s, 51, 1, true, 8192, 0);
    CHECK(progress(&s) && !s_large_dma && inflight[17]->num_bytes == 4096);
    memset(inflight[17]->data_buffer, 0x55, 4096);
    complete(17, USB_TRANSFER_STATUS_COMPLETED, 4096);
    CHECK(progress(&s) && inflight[17]);
    complete(17, USB_TRANSFER_STATUS_COMPLETED, 0);
    CHECK(progress(&s));
    expect_reply(0, USBIP_RET_SUBMIT, 51, 0, 4096);
    fail_large_alloc = false;

    // While a large IN reply is blocked, an earlier slot's interrupt callback
    // is driven by pump(). Its reply cannot interleave or be skipped.
    wr = 0;
    request(&s, 52, 2, true, 8, 0);
    request(&s, 53, 1, true, 8192, 0);
    CHECK(progress(&s) && s_large_dma && inflight[17] && inflight[18]);
    memset(inflight[17]->data_buffer, 0x2a, 8100);
    complete(17, USB_TRANSFER_STATUS_COMPLETED, 8100);
    s.imported = true;
    write_waits = 3;
    complete_during_send = 18;
    CHECK(progress(&s) && !inflight[18] && !s_large_dma && !write_waits);
    expect_reply(0, USBIP_RET_SUBMIT, 53, 0, 8100);
    expect_reply(USBIP_HEADER + 8100, USBIP_RET_SUBMIT, 52, 0, 0);
    CHECK(wr == 2 * USBIP_HEADER + 8100);
    for (unsigned j = 0; j < 8100; ++j) CHECK(output[USBIP_HEADER + j] == 0x2a);

    wr = 0;
    fail_all_alloc = true;
    request(&s, 54, 1, true, 8192, 0);
    CHECK(progress(&s) && !s_large_dma && !inflight[17] && !live_payloads);
    expect_reply(0, USBIP_RET_SUBMIT, 54, -UIP_ENOMEM, 0);
    expect_diag("memory", "none");
    fail_all_alloc = false;

    wr = 0;
    request(&s, 55, 1, true, 8192, 0);
    CHECK(progress(&s) && inflight[17]);
    complete(17, USB_TRANSFER_STATUS_COMPLETED, 0);
    block_send = true;
    CHECK(!progress(&s) && !s_large_dma && !live_payloads && !wr);
    expect_diag("tcp_write_timeout", "none");
    block_send = false;
    s.imported = false;
    ticks = 0;
    s.acl_at = 0;

    // Keep idle IN polling alive, but recheck the allowlist while a completed
    // chunk is blocked on TCP. No reply bytes or DMA/PSRAM leaks on denial.
    wr = 0;
    request(&s, 56, 1, true, 8192, 0);
    CHECK(progress(&s) && s_large_dma);
    ticks = OUT_TIMEOUT_MS + 1;
    CHECK(progress(&s) && inflight[17]);
    complete(17, USB_TRANSFER_STATUS_COMPLETED, 0);
    s.imported = true;
    block_send = true;
    revoke_during_send = true;
    CHECK(!progress(&s) && !wr && !s_large_dma && !live_payloads);
    CHECK(!revoke_during_send && !allowed);
    expect_diag("tcp_write_timeout", "allowlist"); // Previous error, separate from access denial.
    allowed = true;
    block_send = false;
    s.imported = false;
    ticks = 0;
    s.acl_at = 0;
    atomic_store(&s_denial, ALLOWED);

    // An EP0 URB cannot be individually flushed. Cleanup must retain the
    // DMA until the root-port power cycle delivers the completion.
    usbip_request_t setup = {.command=USBIP_CMD_SUBMIT, .seq=10, .setup={0x21,0}};
    CHECK(process_request(&s, &setup) && progress(&s) && inflight[0]);
    usbip_request_t cancel = {.command=USBIP_CMD_UNLINK, .seq=11, .unlink_seq=10};
    CHECK(!process_request(&s, &cancel) && !drain_usb(0) && frees + 1 == allocs);
    usbip_cancel();
    CHECK(!progress(&s));
    end_session();
    CHECK(!s_dev && !open && !usbip_active() && !claimed && resets == 2);

    // If rollback itself fails, the existing detach cleanup must still
    // know which interface was claimed. Retry release only after detach.
    CHECK(open_device(6));
    claim_fail_num = 1;
    release_fail_num = 0;
    wire_input(8 + USBIP_BUSID_SIZE, USBIP_REQ_IMPORT);
    memcpy(input + 8, "1-1", 4);
    serve(&s);
    CHECK(wr == 8 && word(4) == 1);
    CHECK(!s_dev && !open && !usbip_attached() && !usbip_active() && !claimed && !s_claimed && resets == 3);

    // A root-port failure is reported until physical removal permits cleanup.
    claim_fail_num = release_fail_num = -1;
    CHECK(open_device(6) && claim_all());
    atomic_store(&s_gate, EXPORTED);
    power_off_fails = true;
    end_session();
    expect_snapshot("replug", true);
    expect_diag("cleanup", "none");
    usb_host_client_event_msg_t gone = {.event=USB_HOST_CLIENT_EVENT_DEV_GONE, .dev_gone={s_dev}};
    event_cb(&gone, NULL);
    CHECK(drain_usb(0) && close_device());
    expect_snapshot("wait_usb", true);
    CHECK(!live_payloads && frees == allocs);

    // Failed physical configuration returns the local lease after reset.
    power_off_fails = false;
    CHECK(open_device(6));
    wire_input(8 + USBIP_BUSID_SIZE, USBIP_REQ_IMPORT);
    memcpy(input + 8, "1-1", 4);
    stall_config = true;
    serve(&s);
    stall_config = false;
    CHECK(wr == 8 && word(4) == 1 && !s_dev && !local_shared && handoffs == returns);
    expect_diag("usb_transfer", "none");

    // A timed-out EP0 stays allocated and retains the local lease if reset fails.
    CHECK(open_device(6));
    rd = wr = ticks = 0;
    delay_config = power_off_fails = true;
    serve(&s);
    CHECK(wr == 8 && word(4) == 1 && inflight[0] && local_shared && usbip_active());
    CHECK(frees + 1 == allocs && handoffs == returns + 1);
    expect_snapshot("replug", true);
    complete(0, USB_TRANSFER_STATUS_NO_DEVICE, 0);
    gone.dev_gone.dev_hdl = s_dev;
    event_cb(&gone, NULL);
    CHECK(drain_usb(0) && close_device());
    return_local();
    CHECK(!local_shared && handoffs == returns && allocs == frees && !live_payloads);

    // An idle imported session with queued local work ends its own read loop.
    // No URB is active here; only the header wait and the fake clock advance.
    session_t idle = {.fd = 1, .imported = true,
                      .local = {AF_INET, 0, 1}, .peer = {AF_INET, 0, 2}};
    uint8_t idle_header[USBIP_HEADER];
    atomic_store(&s_gate, EXPORTED);
    atomic_store(&s_attached, true);
    atomic_store(&s_denial, ALLOWED);
    local_waiting = true;
    stalled_recv = true;
    ticks = 0;
    CHECK(!read_exact(&idle, idle_header, sizeof(idle_header), true, true));
    expect_diag("local_handback", "none");
    stalled_recv = false;
    local_waiting = false;
    atomic_store(&s_gate, FREE);
    atomic_store(&s_attached, false);

    puts("USB/IP session: framed import/control, byte-exact large IN, bounded DMA fallback, TCP backpressure, ACL refresh, toggle recovery, cancellation and diagnostics passed (fake USB)");
    return 0;
}
