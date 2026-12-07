// Test the production session state machine. The fake never completes a USB
// transfer synchronously, and errors out on a DMA free before its callback.
#define ONEPRINT_USBIP_SESSION_TEST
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
static bool cancel_on_claim;
static bool link_up = true, allowed = true, open;
static TickType_t ticks;
static int dev_token;
static usb_transfer_t *inflight[EP_SLOTS];
static bool halted[EP_SLOTS];
static uint8_t input[9000], output[12000];
static size_t input_len, rd, wr;
static bool enum_exchange;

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
static bool wifi_connected(void) { return link_up; }
static bool wifi_ipv4_on_link(uint32_t local, uint32_t peer) { return local != peer; }
static bool access_control_allows_usbip(const struct sockaddr_storage *peer,
                                        const struct sockaddr_storage *local)
{
    return allowed && local && peer;
}
static int fake_send(int fd, const void *data, size_t n, int flags)
{
    CHECK(fd == 1 && !flags);
    if (n > 19) n = 19;
    CHECK(n <= sizeof(output) - wr);
    memcpy(output + wr, data, n);
    wr += n;
    return (int)n;
}
static int fake_recv(int fd, void *data, size_t n, int flags)
{
    CHECK(fd == 1 && flags == MSG_DONTWAIT);
    if (rd == input_len && enum_exchange && wr < 8 + USBIP_DEVICE_SIZE + USBIP_HEADER + 18) {
        errno = EAGAIN;
        return -1;
    }
    if (n > input_len - rd) n = input_len - rd;
    if (n > 23) n = 23;
    memcpy(data, input + rd, n);
    rd += n;
    return (int)n;
}
static int fake_shutdown(int fd, int how) { CHECK(fd == 1 && how == SHUT_RDWR); return 0; }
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
    CHECK(usbip_active()); // The gate must not open during rollback.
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
    CHECK(ticks < 10000); // Fail instead of waiting forever on a missing reply.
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
    CHECK(open_device(6) && usbip_attached());
    wire_input(8, USBIP_REQ_LIST);
    serve(&s);
    CHECK(wr == 12 + USBIP_DEVICE_SIZE + 8 && word(8) == 1);
    CHECK(!memcmp(output + 12 + 256, "1-1", 4));
    CHECK(!memcmp(output + wr - 8, (uint8_t[]){7,1,2,0,0xff,0,0,0}, 8));
    allowed = false;
    rd = wr = 0;
    serve(&s);
    CHECK(!rd && !wr);
    allowed = true;
    CHECK(usbip_maintenance_begin());
    serve(&s);
    CHECK(wr == 12 && word(8) == 0);
    usbip_maintenance_end();

    // Fail the second claim in a framed IMPORT. Keep the device enumerated
    // so the next client can retry without waiting for a power cycle.
    wire_input(8 + USBIP_BUSID_SIZE, USBIP_REQ_IMPORT);
    memcpy(input + 8, "1-1", 4);
    claim_fail_num = 1;
    serve(&s);
    CHECK(wr == 8 && word(4) == 1);
    CHECK(usbip_attached() && !usbip_active() && open && !claimed && !s_claimed && !resets);
    claim_fail_num = -1;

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
    enum_exchange = true;
    serve(&s);
    enum_exchange = false;
    size_t after_import = 8 + USBIP_DEVICE_SIZE;
    CHECK(word(0) == 0x01110003 && word(4) == 0);
    expect_reply(after_import, USBIP_RET_SUBMIT, 41, 0, 18);
    CHECK(output[after_import + USBIP_HEADER + 8] == 0xf9 && wr == after_import + USBIP_HEADER + 18);
    CHECK(resets == 1 && !usbip_active() && !s_dev && allocs == frees && !live_payloads);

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
    expect_reply(0, USBIP_RET_SUBMIT, 16, -UIP_EOPNOTSUPP, 0);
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

    CHECK(!live_payloads && frees == allocs);
    puts("USB/IP session: framed import/control, ordered chunks, parallel IN, toggle recovery, safe PORT_RESET rejection, cancellation and claim rollback passed (fake USB)");
    return 0;
}
