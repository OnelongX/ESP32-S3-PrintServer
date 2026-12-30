// ESP32 IPP-over-USB transport (class 7/1/4) over main's USB host layer.
//
// Streams HTTP/1.1 IPP requests directly over USB bulk OUT with constant memory:
//   - Headers are inspected in a 1 KiB static buffer until "\r\n\r\n".
//   - Transfer-Encoding: chunked and Content-Length requests pass straight
//     through to usb_printer_write() with zero PSRAM spool allocation, so
//     multi-megabyte colour pages (e.g. HP DeskJet 2700 300 dpi sRGB) never
//     hit an artificial spool cap or exhaust heap/PSRAM.
//   - Only the 32 KiB HTTP/IPP reply buffer is allocated on first sync and
//     released in usb_ipp_close().
// The transport holds main's single-job gate from open to close.
#include "usb_ipp_transport.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef USB_IPP_HOST_TEST
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "usb_printer.h"
#endif

static const char *TAG = "usb_ipp";

#define USB_IPP_MAX_REPLY 32768u                      // same cap as reference
#define USB_IPP_HDR_MAX 1024u
#define USB_IPP_RESPONSE_TIMEOUT_MS 120000
#define USB_IPP_RESPONSE_IDLE_MS 2000
#define USB_IPP_READ_SLICE_MS 250

static struct {
    char *reply;                 // USB_IPP_MAX_REPLY, allocated on first sync
    size_t reply_off, reply_len;
    char hdr[USB_IPP_HDR_MAX];   // static header capture buffer (<= 1 KiB)
    size_t hdr_len;
    bool open, deskjet, wait_reply;
    bool hdr_done, streaming;
    size_t bytes_sent;
} s;
static atomic_bool s_cancel;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void reset_request(void)
{
    s.hdr_len = 0;
    s.hdr_done = false;
    s.streaming = false;
    s.bytes_sent = 0;
}

static int send_usb(const uint8_t *data, size_t len)
{
    if (!s.open || atomic_load(&s_cancel) || !usb_printer_job_ready()) return -1;
    if (!len) return 0;
    if (usb_printer_write(data, len) != ESP_OK) return -1;
    s.bytes_sent += len;
    return 0;
}

static bool has_header_ci(const char *head, const char *name)
{
    size_t nlen = strlen(name);
    const char *end = strstr(head, "\r\n\r\n");
    for (const char *p = strstr(head, "\r\n"); p && end && p < end; p = strstr(p + 2, "\r\n")) {
        if (!strncasecmp(p + 2, name, nlen)) return true;
    }
    return false;
}

static bool header_is_chunked(const char *head)
{
    const char *end = strstr(head, "\r\n\r\n");
    for (const char *p = strstr(head, "\r\n"); p && end && p < end; p = strstr(p + 2, "\r\n")) {
        if (!strncasecmp(p + 2, "Transfer-Encoding:", 18)) {
            const char *v = p + 2 + 18;
            while (*v == ' ' || *v == '\t') v++;
            if (!strncasecmp(v, "chunked", 7)) return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- response

static const char *header_value(const char *head, const char *name)
{
    const char *end = strstr(head, "\r\n\r\n");
    for (const char *p = strstr(head, "\r\n"); p && p < end; p = strstr(p + 2, "\r\n"))
        if (!strncasecmp(p + 2, name, strlen(name))) return p + 2 + strlen(name);
    return NULL;
}

static size_t reply_size(const char *head, size_t header)
{
    const char *v = header_value(head, "Content-Length:");
    if (!v) return 0;
    while (*v == ' ' || *v == '\t') v++;
    if (*v < '0' || *v > '9') return 0;
    size_t cl = 0;
    while (*v >= '0' && *v <= '9') {
        unsigned d = (unsigned)(*v++ - '0');
        if (cl > (16u * 1024u * 1024u - d) / 10u)
            return header + 16u * 1024u * 1024u;
        cl = cl * 10u + d;
    }
    while (*v == ' ' || *v == '\t') ++v;
    if (v[0] != '\r' || v[1] != '\n') return 0;
    return header + cl;
}

static bool parse_chunk_head(const char *b, size_t len, size_t *out_sz, size_t *out_hdr_len)
{
    size_t i = 0, sz = 0;
    int digits = 0;
    while (i < len && ((b[i] >= '0' && b[i] <= '9') ||
                       (b[i] >= 'a' && b[i] <= 'f') || (b[i] >= 'A' && b[i] <= 'F'))) {
        unsigned v = b[i] <= '9' ? (unsigned)(b[i] - '0') : (unsigned)((b[i] | 0x20) - 'a' + 10);
        if (sz > (16u * 1024u * 1024u - v) / 16u) return false;
        sz = (sz << 4) | v;
        i++;
        digits++;
    }
    while (i < len && (b[i] == ' ' || b[i] == '\t')) i++;
    if (!digits || i >= len) return false;
    if (b[i] == ';') {
        const char *nl = memchr(b + i, '\n', len - i);
        if (!nl) return false;
        *out_sz = sz;
        *out_hdr_len = (size_t)(nl + 1 - b);
        return true;
    }
    if (b[i] == '\r') i++;
    if (i >= len || b[i] != '\n') return false;
    *out_sz = sz;
    *out_hdr_len = i + 1;
    return true;
}

static bool chunked_complete(const char *b, size_t n)
{
    size_t pos = 0;
    while (pos < n) {
        size_t csz = 0, hlen = 0;
        if (!parse_chunk_head(b + pos, n - pos, &csz, &hlen))
            return false;
        pos += hlen;
        if (csz == 0) {
            while (pos < n) {
                if (b[pos] == '\n') return true;
                if (b[pos] == '\r') return pos + 1 < n && b[pos + 1] == '\n';
                const char *nl = memchr(b + pos, '\n', n - pos);
                if (!nl) return false;
                pos = (size_t)(nl + 1 - b);
            }
            return false;
        }
        if (csz > n - pos) return false;
        pos += csz;
        if (pos < n && b[pos] == '\r') pos++;
        if (pos >= n || b[pos] != '\n') return false;
        pos++;
    }
    return false;
}

static size_t unchunk(char *b, size_t n)
{
    size_t in = 0, out = 0;
    while (in < n) {
        size_t size = 0, hlen = 0;
        if (!parse_chunk_head(b + in, n - in, &size, &hlen)) break;
        in += hlen;
        if (size == 0) break;
        if (size > n - in) size = n - in;
        memmove(b + out, b + in, size);
        out += size;
        in += size;
        if (in < n && b[in] == '\r') in++;
        if (in < n && b[in] == '\n') in++;
    }
    return out;
}

int usb_ipp_open(unsigned vid, unsigned pid, int bus, int address, bool standard)
{
    (void)bus;
    (void)address;
    // A second caller must queue behind the current job, never close it.
    usb_printer_info_t info;
    if (!usb_printer_connected() || !usb_printer_get_info(&info)) return -1;
    if ((vid && info.vid != vid) || (pid && info.pid != pid) || !info.ipp_usb) {
        ESP_LOGW(TAG, "attached device is not the requested IPP-over-USB printer");
        return -1;
    }
    // The caller declares which kind of interface it expects: the standard
    // 7/1/4 one or the vendor interface this device actually exposes.
    if (standard == info.ipp_usb_vendor) {
        ESP_LOGW(TAG, "IPP-over-USB interface kind does not match the request");
        return -1;
    }
    // Hold main's single-job gate for the whole transport session (open->close).
    esp_err_t err = usb_printer_job_begin_wait(NULL, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "cannot take USB job gate: %s", esp_err_to_name(err));
        return -1;
    }
    if (!usb_printer_connected() || !usb_printer_get_info(&info) ||
        ((vid && info.vid != vid) || (pid && info.pid != pid) || !info.ipp_usb) ||
        standard == info.ipp_usb_vendor) {
        usb_printer_job_end(false);
        return -1;
    }
    atomic_store(&s_cancel, false);
    reset_request();
    s.reply_off = s.reply_len = 0;
    s.deskjet = info.vid == 0x03f0 && info.pid == 0x1853;
    s.wait_reply = s.deskjet || (info.vid == 0x03f0 && info.pid == 0xbf2a);
    s.open = true;
    return 0;
}

int usb_ipp_port_status(unsigned vid, unsigned pid, unsigned *port)
{
    if (!port) return -1;
    *port = 0;
    usb_printer_info_t info;
    if (!usb_printer_connected() || !usb_printer_get_info(&info)) return -1;
    if ((vid && info.vid != vid) || (pid && info.pid != pid) || !info.ipp_usb) return -1;
    if (s.open || usb_printer_job_active()) return -1;
    uint8_t st = 0;
    if (usb_printer_port_status(&st) != ESP_OK) return -1;
    *port = st;
    return 0;
}

void usb_ipp_request_cancel(void)
{
    atomic_store(&s_cancel, true);
    if (s.open) usb_printer_cancel();
}

int usb_ipp_write(const uint8_t *data, size_t len)
{
    if (!s.open) return -1;
    if (!len) return 0;
    if (!data || atomic_load(&s_cancel) || !usb_printer_job_ready()) return -1;

    if (s.streaming)
        return send_usb(data, len);

    // Collect just the HTTP request header (<= 1 KiB) so we can validate it
    // before committing the first byte to USB bulk OUT.
    while (len && !s.hdr_done) {
        size_t avail = (USB_IPP_HDR_MAX - 1) - s.hdr_len;
        if (avail == 0) {
            ESP_LOGW(TAG, "HTTP request header exceeds %u bytes", (unsigned)USB_IPP_HDR_MAX);
            return -1;
        }
        size_t take = len < avail ? len : avail;
        memcpy(s.hdr + s.hdr_len, data, take);
        s.hdr_len += take;
        s.hdr[s.hdr_len] = 0;

        char *hend = strstr(s.hdr, "\r\n\r\n");
        if (!hend) {
            if (take < len) {
                ESP_LOGW(TAG, "HTTP request header exceeds %u bytes", (unsigned)USB_IPP_HDR_MAX);
                return -1;
            }
            return 0;
        }

        size_t hlen = (size_t)(hend + 4 - s.hdr);
        if (hlen < 12 || memcmp(s.hdr, "POST ", 5) != 0) {
            ESP_LOGW(TAG, "bad request header (%u bytes)", (unsigned)hlen);
            return -1;
        }
        bool chunked = header_is_chunked(s.hdr);
        bool has_cl = has_header_ci(s.hdr, "Content-Length:");
        if (!chunked && !has_cl) {
            ESP_LOGW(TAG, "request missing Transfer-Encoding: chunked and Content-Length");
            return -1;
        }
        if (send_usb((const uint8_t *)s.hdr, hlen) != 0) {
            ESP_LOGW(TAG, "header send failed");
            return -1;
        }
        s.hdr_done = true;
        s.streaming = true;

        // Forward any body bytes that arrived in the same write call.
        size_t body_in_hdr = s.hdr_len - hlen;
        if (body_in_hdr && send_usb((const uint8_t *)s.hdr + hlen, body_in_hdr) != 0)
            return -1;
        data += take;
        len -= take;
    }

    if (len && s.streaming)
        return send_usb(data, len);
    return 0;
}

int usb_ipp_sync(void)
{
    if (!s.open || !s.streaming) return -1;
    if (atomic_load(&s_cancel) || !usb_printer_job_ready()) return -1;

    int64_t t0 = now_ms();
    size_t sent_bytes = s.bytes_sent;
    if (usb_printer_flush() != ESP_OK) {
        ESP_LOGW(TAG, "stream flush failed after %zu bytes", sent_bytes);
        reset_request();
        return -1;
    }
    reset_request();
    ESP_LOGI(TAG, "streamed %zu bytes; waiting IPP response", sent_bytes);

    if (!s.reply) {
        s.reply = heap_caps_malloc(USB_IPP_MAX_REPLY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s.reply) s.reply = malloc(USB_IPP_MAX_REPLY);
        if (!s.reply) {
            ESP_LOGW(TAG, "no memory for the %u KiB reply buffer", (unsigned)(USB_IPP_MAX_REPLY / 1024));
            return -1;
        }
    }
    char *head = s.reply;
    size_t used = 0, rx_total = 0, whole = 0;
    s.reply_len = s.reply_off = 0;
    int64_t last = now_ms(), limit = last + USB_IPP_RESPONSE_TIMEOUT_MS;
    static uint8_t discard[64];
    while (now_ms() < limit) {
        if (atomic_load(&s_cancel)) {
            ESP_LOGW(TAG, "canceled while waiting for IPP response");
            return -1;
        }
        int got;
        if (used < USB_IPP_MAX_REPLY - 1)
            got = usb_printer_read((uint8_t *)head + used, USB_IPP_MAX_REPLY - 1 - used, USB_IPP_READ_SLICE_MS);
        else
            got = usb_printer_read(discard, sizeof(discard), USB_IPP_READ_SLICE_MS);
        if (atomic_load(&s_cancel)) {
            ESP_LOGW(TAG, "canceled while waiting for IPP response");
            return -1;
        }
        if (got > 0) {
            rx_total += (size_t)got;
            if (used < USB_IPP_MAX_REPLY - 1) {
                size_t take = (size_t)got;
                if (take > USB_IPP_MAX_REPLY - 1 - used) take = USB_IPP_MAX_REPLY - 1 - used;
                used += take;
            }
            head[used] = 0;
            last = now_ms();
            char *end = strstr(head, "\r\n\r\n");
            while (end && (!strncasecmp(head, "HTTP/1.1 100", 12) || !strncasecmp(head, "HTTP/1.0 100", 12)) &&
                   (head[12] == ' ' || head[12] == '\r')) {
                size_t skip = (size_t)(end + 4 - head);
                memmove(head, end + 4, used - skip + 1);
                used -= skip;
                rx_total = rx_total >= skip ? rx_total - skip : used;
                whole = 0;
                end = strstr(head, "\r\n\r\n");
            }
            if (end && !whole) whole = reply_size(head, (size_t)(end + 4 - head));
            if (whole && rx_total >= whole) break;
            if (end && !whole && !header_value(head, "Content-Length:") &&
                header_value(head, "Transfer-Encoding:")) {
                size_t bhlen = (size_t)(end + 4 - head);
                if (chunked_complete(head + bhlen, used - bhlen)) break;
            }
            continue;
        }
        if (got < 0) break;
        // HP DeskJet and LaserJet M28-M31 IPP-over-USB engines can take several
        // seconds to start an HTTP response while waking or consuming a page.
        if ((used || !s.wait_reply) && now_ms() - last >= USB_IPP_RESPONSE_IDLE_MS) break;
    }
    if (used < 12 || memcmp(head, "HTTP/", 5) != 0) {
        ESP_LOGW(TAG, "no HTTP response (%u bytes) after %lld ms", (unsigned)used,
                 (long long)(now_ms() - t0));
        return -1;
    }
    const char *sp = strchr(head, ' ');
    if (!sp) {
        ESP_LOGW(TAG, "malformed HTTP response");
        return -1;
    }
    int status = atoi(sp + 1);
    ESP_LOGI(TAG, "IPP response status=%d bytes=%u after %lld ms", status, (unsigned)used,
             (long long)(now_ms() - t0));
    const char *body = strstr(head, "\r\n\r\n");
    if (body) {
        s.reply_off = (size_t)(body + 4 - head);
        bool chunks = !header_value(head, "Content-Length:") && header_value(head, "Transfer-Encoding:");
        if (s.deskjet) {
            const char *te = header_value(head, "Transfer-Encoding:");
            if (te) {
                te += strspn(te, " \t");
                if (!chunks || strncasecmp(te, "chunked\r\n", 9) ||
                    !chunked_complete(head + s.reply_off, used - s.reply_off)) return -1;
            } else if (!whole) return -1;
        }
        s.reply_len = chunks ? s.reply_off + unchunk(head + s.reply_off, used - s.reply_off) : used;
    }
    if (s.deskjet) {
        // HTTP success alone is not IPP Print-Job acceptance. The PWG
        // encoder uses request-id 1, and status class 0 is successful.
        if (!body || s.reply_len < s.reply_off + 9 || (whole && whole != rx_total) ||
            used != rx_total) return -1;
        const uint8_t *ipp = (const uint8_t *)head + s.reply_off;
        if ((ipp[0] != 1 && ipp[0] != 2) || ipp[2] ||
            ipp[4] || ipp[5] || ipp[6] || ipp[7] != 1 || head[s.reply_len-1] != 3) {
            ESP_LOGW(TAG, "invalid or rejected DeskJet reply, IPP status %02x%02x", ipp[2], ipp[3]);
            return -1;
        }
    }
    return status == 200 || status == 201 ? 0 : -1;
}

int usb_ipp_read(uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    if (!s.open || !buf || !cap) return -1;
    if (s.reply_len) {
        size_t left = s.reply_len - s.reply_off;
        size_t take = left < cap ? left : cap;
        if (take) memcpy(buf, s.reply + s.reply_off, take);
        s.reply_off += take;
        return (int)take;
    }
    return usb_printer_read(buf, cap, timeout_ms);
}

void usb_ipp_close(void)
{
    reset_request();
    if (s.reply) {
        heap_caps_free(s.reply);
        s.reply = NULL;
    }
    s.reply_off = s.reply_len = 0;
    if (s.open) {
        s.open = false;
        usb_printer_job_end(false);
    }
}

bool usb_ipp_active(void)
{
    return s.open;
}
