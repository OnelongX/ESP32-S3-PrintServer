// USB/IP import client skeleton (PRINTSERVER_USBIP_IMPORT).
//
// Connects to a PC-side USB/IP server, imports the exported printer and offers
// control/bulk URBs. Not yet wired into usb_printer.c: this is the transport
// and enumeration skeleton described in docs/usbip-import.md.
#include "usbip_client.h"

#if PRINTSERVER_USBIP_IMPORT

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"

static const char *TAG = "usbip_client";

#define WIRE 0x0111
#define REQ_DEVLIST 0x8005
#define REQ_IMPORT 0x8003
#define REP_DEVLIST 0x0005
#define REP_IMPORT 0x0003
#define URB_SUBMIT 1
#define URB_RET 3
#define USBIP_HEADER 48
#define USBIP_RET_HEADER 40
#define USBIP_DEVICE_SIZE 312
#define BUSID "1-1"

static SemaphoreHandle_t s_lock;
static int s_sock = -1;
static uint16_t s_vid, s_pid;
static bool s_imported;
static uint32_t s_seq;

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}
static uint16_t get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static bool read_all(int fd, void *buf, size_t len)
{
    uint8_t *p = buf;
    while (len) {
        int n = recv(fd, (char *)p, len, 0);
        if (n <= 0)
            return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static bool write_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    while (len) {
        int n = send(fd, p, len, 0);
        if (n <= 0)
            return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static bool op_req(int fd, uint16_t op, const void *body, size_t body_len, uint16_t *rep)
{
    uint8_t head[8];
    put16(head, WIRE);
    put16(head + 2, op);
    put32(head + 4, 0);
    if (!write_all(fd, head, sizeof head) || (body_len && !write_all(fd, body, body_len)))
        return false;
    if (!read_all(fd, head, sizeof head) || get16(head) != WIRE)
        return false;
    *rep = get16(head + 2);
    return get32(head + 4) == 0;
}

static bool import_device(int fd)
{
    char busid[32] = {0};
    memcpy(busid, BUSID, strlen(BUSID));
    uint16_t rep = 0;
    if (!op_req(fd, REQ_IMPORT, busid, sizeof busid, &rep) || rep != REP_IMPORT)
        return false;
    uint8_t dev[USBIP_DEVICE_SIZE];
    if (!read_all(fd, dev, sizeof dev))
        return false;
    // struct usbip_usb_device: path[256], busid[32], busnum, devnum, speed,
    // idVendor, idProduct, bcdDevice, class, subclass, protocol, config…
    s_vid = get16(dev + 300);
    s_pid = get16(dev + 302);
    s_imported = true;
    ESP_LOGI(TAG, "imported %04x:%04x", s_vid, s_pid);
    return true;
}

bool usbip_client_start(const char *host, uint16_t port)
{
    if (!s_lock && !(s_lock = xSemaphoreCreateMutex()))
        return false;
    usbip_client_stop();
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port)};
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        ESP_LOGE(TAG, "bad host %s", host);
        return false;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket failed");
        return false;
    }
    // Bounded connect: a dropped SYN must not stall the boot past the OTA
    // health-confirmation window.
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(fd, (struct sockaddr *)&addr, sizeof addr);
    if (rc != 0 && errno == EINPROGRESS) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        struct timeval wait = {.tv_sec = 3, .tv_usec = 0};
        rc = select(fd + 1, NULL, &wfds, NULL, &wait) > 0 ? 0 : -1;
        if (rc == 0) {
            int err = 0;
            socklen_t len = sizeof err;
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
            if (err)
                rc = -1;
        }
    }
    fcntl(fd, F_SETFL, flags);
    if (rc != 0) {
        ESP_LOGE(TAG, "connect %s:%u failed (3s)", host, port);
        close(fd);
        return false;
    }
    struct timeval tv = {.tv_sec = 10, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (!import_device(fd)) {
        ESP_LOGE(TAG, "import failed");
        close(fd);
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_sock = fd;
    xSemaphoreGive(s_lock);
    return true;
}

void usbip_client_stop(void)
{
    if (!s_lock)
        return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_sock >= 0)
        close(s_sock);
    s_sock = -1;
    s_imported = false;
    xSemaphoreGive(s_lock);
}

bool usbip_client_imported(uint16_t *vid, uint16_t *pid)
{
    if (!s_imported)
        return false;
    if (vid) *vid = s_vid;
    if (pid) *pid = s_pid;
    return true;
}

bool usbip_client_submit(uint8_t ep, bool in, const uint8_t setup[8],
                         const void *data, size_t len, size_t *actual)
{
    if (!s_lock || s_sock < 0)
        return false;
    uint8_t head[USBIP_HEADER] = {0};
    uint32_t seq;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    seq = ++s_seq;
    put32(head + 0, URB_SUBMIT);
    put32(head + 4, seq);
    put32(head + 8, 1); // devid
    put32(head + 12, in ? 1 : 0);
    put32(head + 16, ep);
    put32(head + 20, 0);            // transfer_flags
    put32(head + 24, (uint32_t)len); // transfer_buffer_length
    put32(head + 28, 0);
    put32(head + 32, 0);
    put32(head + 36, 0);
    if (setup)
        memcpy(head + 40, setup, 8);
    // For an IN transfer the buffer receives data: never write it. For OUT,
    // send the payload after the header.
    bool ok = write_all(s_sock, head, sizeof head) &&
              (in || !len || write_all(s_sock, data, len));
    uint8_t ret[USBIP_RET_HEADER]; // basic 20 + ret_submit 20, not the 48-byte submit header
    int32_t status = 0;
    uint32_t got = 0;
    bool read_ok = ok && read_all(s_sock, ret, sizeof ret);
    if (read_ok) {
        status = (int32_t)get32(ret + 20);
        got = get32(ret + 24);
        ok = status == 0;
        if (ok && in) {
            if (got > len)
                got = (uint32_t)len;
            ok = read_all(s_sock, (void *)data, got);
        }
        if (actual)
            *actual = ok ? got : 0;
    } else {
        ok = false;
    }
    xSemaphoreGive(s_lock);
    if (!ok) {
        char hex[41];
        for (int i = 0; i < 20; ++i)
            sprintf(hex + i * 2, "%02x", ret[i]);
        hex[40] = 0;
        ESP_LOGW(TAG, "urb ep=%02x dir=%s len=%u failed status=%ld got=%u read=%d ret=%s",
                 ep, in ? "in" : "out", (unsigned)len, (long)status, (unsigned)got, (int)read_ok, hex);
    }
    return ok;
}

#endif // PRINTSERVER_USBIP_IMPORT
