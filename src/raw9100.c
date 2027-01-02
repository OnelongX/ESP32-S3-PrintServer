#include "raw9100.h"

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <sys/time.h>
#include <unistd.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "raw9100_session.h"
#include "usb_printer.h"
#include "usb_diag.h"
#include "status_led.h"
#include "access_control.h"

#define RAW_PORT 9100
#define READ_TIMEOUT_S 30
#define USB_STALL_MS 45000

static const char *TAG = "raw9100";
static bool s_started;
static uint8_t s_buf[2048];
static raw9100_backend_t s_backend;

typedef struct {
    int fd;
    bool owned, loopback, hp;
    TickType_t flushed, idle_since;
    unsigned polls, received, delivered, returned;
} client_t;

static int socket_read(void *ctx, uint8_t *buf, size_t cap)
{
    client_t *client = ctx;
    // Poll up to once per second during a job so unplug and BOOT-cancel
    // free the shared USB slot without waiting out the full idle timeout.
    int idle = 0;
    for (;;) {
        if (client->owned && !s_backend.ready())
            return -1;
        int n = recv(client->fd, buf, cap, 0);
        if (n > 0) {
            client->received += (unsigned)n;
            client->polls = 0;
            return n;
        }
        if (n == 0)
            return 0;
        if (errno == EINTR)
            continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK)
            return -1;
        if (client->hp) {
            if (xTaskGetTickCount() - client->idle_since >= pdMS_TO_TICKS(READ_TIMEOUT_S * 1000))
                return -1;
            if (client->polls < 3) {
                client->polls++;
                return RAW9100_IDLE;
            }
            continue;
        }
        if (++idle == READ_TIMEOUT_S)
            return -1;
    }
}

static int job_begin(void *ctx)
{
    client_t *client = ctx;
    esp_err_t err = s_backend.begin(USB_STALL_MS);
    client->owned = err == ESP_OK;
    return client->owned ? 0 : -1;
}

static int job_write(void *ctx, const uint8_t *data, size_t len)
{
    if (s_backend.write(data, len) != ESP_OK)
        return -1;
    client_t *client = ctx;
    if (client->hp)
        client->idle_since = xTaskGetTickCount();
    return 0;
}

static int job_flush(void *ctx)
{
    if (s_backend.flush() != ESP_OK)
        return -1;
    ((client_t *)ctx)->flushed = xTaskGetTickCount();
    return 0;
}

static bool job_capt(void *ctx)
{
    return s_backend.capt && s_backend.read_reply && s_backend.capt();
}

static bool job_hp_bidi(void *ctx)
{
    client_t *client = ctx;
    client->hp = !client->loopback && s_backend.hp_bidi && s_backend.read_reply && s_backend.hp_bidi();
    if (client->hp) {
        // Flush short requests before a monitor with a one-second deadline gives up.
        // If unsupported the original one-second socket timeout still applies.
        const struct timeval gap = {.tv_usec = 250000};
        setsockopt(client->fd, SOL_SOCKET, SO_RCVTIMEO, &gap, sizeof gap);
    }
    return client->hp;
}

static int job_read_reply(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    const client_t *client = ctx;
    // One deadline for the entire reply, even if USB splits it into tiny pieces.
    uint32_t elapsed = pdTICKS_TO_MS(xTaskGetTickCount() - client->flushed);
    if (elapsed >= 15000)
        return -1;
    uint32_t left = 15000 - elapsed;
    return s_backend.read_reply(buf, cap, timeout_ms < left ? timeout_ms : left);
}

static int socket_reply(void *ctx, const uint8_t *data, size_t len)
{
    client_t *client = ctx;
    while (len) {
        int n = send(client->fd, data, len, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        client->returned += (unsigned)n;
        data += n;
        len -= n;
    }
    return 0;
}

static void job_end(void *ctx, int abort_job)
{
    client_t *client = ctx;
    // Snapshot before releasing the FIFO to another USB job.
    client->delivered = s_backend.out_bytes ? s_backend.out_bytes() : (abort_job ? 0 : client->received);
    s_backend.end(abort_job != 0);
}

static void usb_job_end(bool abort_job)
{
    if (abort_job) {
        status_led_report_error();
        usb_printer_cancel();
    }
    usb_printer_job_end(abort_job);
}

static void serve(int fd, bool loopback)
{
    static const raw9100_io_t io = {socket_read, job_begin, job_write, job_flush, job_end,
                                    job_capt, job_read_reply, socket_reply, job_hp_bidi};
    const struct timeval timeout = {.tv_sec = 1};
    raw9100_result_t result = RAW9100_READ_ERROR;
    client_t client = {.fd = fd, .loopback = loopback};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0) {
        result = raw9100_session(&io, &client, s_buf, sizeof(s_buf));
    }
    usb_diag_raw_result(result, client.delivered > INT_MAX ? INT_MAX : (int)client.delivered,
                        client.hp, client.returned != 0);
    if (result == RAW9100_OK) {
        ESP_LOGI(TAG, "job sent to USB: TCP=%u USB=%u reply=%u", client.received, client.delivered, client.returned);
    } else if (result != RAW9100_EMPTY) {
        const struct linger reset = {.l_onoff = 1, .l_linger = 0};
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
        ESP_LOGW(TAG, "job incomplete TCP=%u USB=%u reply=%u (%s)", client.received, client.delivered, client.returned,
                 result == RAW9100_UNAVAILABLE ? "USB unavailable/busy" :
                 result == RAW9100_REPLY_ERROR ? "USB back channel failed" :
                 result == RAW9100_WRITE_ERROR ? "USB transfer failed" : "network timeout, disconnect or cancel");
    }
    close(fd);
}

static bool peer_is_loopback(const struct sockaddr_storage *peer)
{
    if (peer->ss_family == AF_INET)
        return raw9100_is_loopback_v4((const uint8_t *)&((const struct sockaddr_in *)peer)->sin_addr.s_addr);
#ifdef AF_INET6
    if (peer->ss_family == AF_INET6)
        return raw9100_is_loopback_v6(((const struct sockaddr_in6 *)peer)->sin6_addr.s6_addr);
#endif
    return false;
}

static void listener(void *arg)
{
    int listener_fd = (int)(intptr_t)arg;
    for (;;) {
        struct sockaddr_storage peer = {0};
        socklen_t peer_len = sizeof(peer);
        int fd = accept(listener_fd, (struct sockaddr *)&peer, &peer_len);
        if (fd < 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        struct sockaddr_storage local;
        socklen_t local_len = sizeof(local);
        bool has_local = getsockname(fd, (struct sockaddr *)&local, &local_len) == 0;
        // The USB/IP proxy is a local loopback client; the ACL is for remote
        // clients and must not block the proxy's local 9100 forwarding
        // (including ::ffff:127.0.0.1 on the dual-stack AF_INET6 listener).
        bool loopback = peer_is_loopback(&peer);
        if (!loopback && !access_control_allows(&peer, has_local ? &local : NULL, ACCESS_PRINT)) {
            const struct linger reset = {.l_onoff = 1, .l_linger = 0};
            setsockopt(fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
            close(fd);
            continue;
        }
        serve(fd, loopback);
    }
}

static int open_raw_listener(void)
{
    int one = 1;
#if defined(AF_INET6) && defined(IPV6_V6ONLY)
    int fd6 = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (fd6 >= 0) {
        int off = 0;
        setsockopt(fd6, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (setsockopt(fd6, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof(off)) == 0) {
            struct sockaddr_in6 addr6 = {0};
            addr6.sin6_family = AF_INET6;
            addr6.sin6_port = htons(RAW_PORT);
            if (bind(fd6, (const struct sockaddr *)&addr6, sizeof(addr6)) == 0 && listen(fd6, 1) == 0)
                return fd6;
        }
        close(fd6);
    }
#endif
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0)
        return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    const struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(RAW_PORT),
                                     .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 1) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

esp_err_t raw9100_start(const raw9100_backend_t *backend)
{
    if (s_started)
        return ESP_OK;  // idempotent: the setup AP may have started it already
    int fd = open_raw_listener();
    if (fd < 0) {
        ESP_LOGE(TAG, "listen on TCP %d failed (errno %d)", RAW_PORT, errno);
        return ESP_FAIL;
    }
    s_backend = backend ? *backend : (raw9100_backend_t){
        .begin = usb_printer_raw_job_begin_wait,
        .ready = usb_printer_job_ready,
        .write = usb_printer_write,
        .flush = usb_printer_flush,
        .end = usb_job_end,
        .capt = usb_printer_raw_capt,
        .read_reply = usb_printer_read,
        .hp_bidi = usb_printer_raw_hp_bidi,
        .out_bytes = usb_printer_fw_bytes,
    };
    if (xTaskCreate(listener, "raw9100", 4096, (void *)(intptr_t)fd, 4, NULL) != pdPASS) {
        close(fd);
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "listening on TCP %d", RAW_PORT);
    s_started = true;
    return ESP_OK;
}
