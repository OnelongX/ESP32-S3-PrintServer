// ESP32 IPP-over-USB transport (class 7/1/4) over main's USB host layer.
//
// Reference pb_usb_ipp.c spooled requests to /tmp and converted a chunked
// body to Content-Length in two streaming file passes. ESP32 has no /tmp, so
// this implementation spools the request in bounded fixed-size PSRAM blocks
// and runs the same two passes over the block list:
//   1. measure the chunk sizes (no USB traffic),
//   2. send a Content-Length HTTP header, then only the chunk payloads.
// Memory: up to USB_IPP_SPOOL_MAX (4 MiB) in 16 KiB PSRAM blocks, plus a
// 32 KiB reply buffer allocated on first sync. The spool is released before
// the reply buffer is filled, so peak PSRAM is the spool, not their sum.
// Static internal RAM: 256 block pointers (1 KiB) + a 1 KiB header copy.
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

#define USB_IPP_SPOOL_BLOCK 16384u
#define USB_IPP_SPOOL_MAX_BLOCKS 256u                 // 256 * 16 KiB = 4 MiB
#define USB_IPP_SPOOL_MAX (USB_IPP_SPOOL_BLOCK * USB_IPP_SPOOL_MAX_BLOCKS)
#define USB_IPP_MAX_REPLY 32768u                      // same cap as reference
#define USB_IPP_HDR_MAX 1024u
#define USB_IPP_RESPONSE_TIMEOUT_MS 120000
#define USB_IPP_RESPONSE_IDLE_MS 2000
#define USB_IPP_READ_SLICE_MS 250

_Static_assert(USB_IPP_SPOOL_MAX == 4u * 1024u * 1024u, "IPP spool budget changed");
_Static_assert(USB_IPP_SPOOL_MAX % USB_IPP_SPOOL_BLOCK == 0, "IPP spool block size");

static struct {
    uint8_t *blocks[USB_IPP_SPOOL_MAX_BLOCKS];
    unsigned nblocks;
    size_t spool_len;
    char *reply;                 // USB_IPP_MAX_REPLY, allocated on first sync
    size_t reply_off, reply_len;
    char hdr[USB_IPP_HDR_MAX];   // request header copy
    bool open, deskjet, wait_reply;
} s;
static atomic_bool s_cancel;

typedef struct {
    size_t off;
} spool_cur_t;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void spool_free(void)
{
    for (unsigned i = 0; i < s.nblocks; i++) {
        heap_caps_free(s.blocks[i]);
        s.blocks[i] = NULL;
    }
    s.nblocks = 0;
    s.spool_len = 0;
}

static uint8_t *block_alloc(unsigned idx)
{
    uint8_t *p = heap_caps_malloc(USB_IPP_SPOOL_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p && idx == 0) {
        // No PSRAM (e.g. QEMU): small capability exchanges still fit in one
        // internal block; a document that needs a second block fails cleanly.
        p = heap_caps_malloc(USB_IPP_SPOOL_BLOCK, MALLOC_CAP_8BIT);
    }
    return p;
}

static int spool_append(const uint8_t *data, size_t len)
{
    while (len) {
        size_t fill = s.spool_len % USB_IPP_SPOOL_BLOCK;
        if (fill == 0) {
            if (s.nblocks >= USB_IPP_SPOOL_MAX_BLOCKS) {
                ESP_LOGW(TAG, "request exceeds the %u KiB spool", (unsigned)(USB_IPP_SPOOL_MAX / 1024));
                return -1;
            }
            uint8_t *b = block_alloc(s.nblocks);
            if (!b) {
                ESP_LOGW(TAG, "no memory for IPP spool block %u", s.nblocks);
                return -1;
            }
            s.blocks[s.nblocks++] = b;
        }
        size_t take = USB_IPP_SPOOL_BLOCK - fill;
        if (take > len) take = len;
        memcpy(s.blocks[s.nblocks - 1] + fill, data, take);
        s.spool_len += take;
        data += take;
        len -= take;
    }
    return 0;
}

static int spool_get_byte(spool_cur_t *c, uint8_t *out)
{
    if (c->off >= s.spool_len) return -1;
    *out = s.blocks[c->off / USB_IPP_SPOOL_BLOCK][c->off % USB_IPP_SPOOL_BLOCK];
    c->off++;
    return 0;
}

// Reads exactly n bytes; the caller guarantees off + n <= s.spool_len.
static void spool_copy(size_t off, void *dst, size_t n)
{
    uint8_t *d = dst;
    while (n) {
        size_t in_block = off % USB_IPP_SPOOL_BLOCK;
        size_t take = USB_IPP_SPOOL_BLOCK - in_block;
        if (take > n) take = n;
        memcpy(d, s.blocks[off / USB_IPP_SPOOL_BLOCK] + in_block, take);
        d += take;
        off += take;
        n -= take;
    }
}

// fgets() over the spool: stores at most cap-1 bytes, stops after a newline.
static int spool_line(spool_cur_t *c, char *line, size_t cap)
{
    size_t n = 0;
    while (n + 1 < cap) {
        uint8_t ch;
        if (spool_get_byte(c, &ch)) break;
        line[n++] = (char)ch;
        if (ch == '\n') break;
    }
    line[n] = 0;
    return n ? (int)n : -1;
}

static int spool_skip_to_nl(spool_cur_t *c)
{
    int extra = 0;
    for (;;) {
        uint8_t ch;
        if (spool_get_byte(c, &ch)) return -1;
        if (ch == '\n') return 0;
        if (++extra > 1024) return -1;
    }
}

static int send_usb(const uint8_t *data, size_t len)
{
    if (!s.open || atomic_load(&s_cancel)) return -1;
    return usb_printer_write(data, len) == ESP_OK ? 0 : -1;
}

static int send_spool_range(size_t off, size_t len)
{
    while (len) {
        if (atomic_load(&s_cancel) || !usb_printer_job_ready()) return -1;
        size_t in_block = off % USB_IPP_SPOOL_BLOCK;
        size_t take = USB_IPP_SPOOL_BLOCK - in_block;
        if (take > len) take = len;
        if (usb_printer_write(s.blocks[off / USB_IPP_SPOOL_BLOCK] + in_block, take) != ESP_OK) return -1;
        off += take;
        len -= take;
    }
    return 0;
}

// Chunk-size line parser; mirrors the reference chunk_size().
static long chunk_size(spool_cur_t *c)
{
    char line[128];
    if (spool_line(c, line, sizeof(line)) < 0) return -1;
    bool has_nl = strchr(line, '\n') != NULL;
    const char *p = line;
    unsigned long sz = 0;
    int digits = 0;
    while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')) {
        unsigned v = *p <= '9' ? (unsigned)(*p - '0') : (unsigned)((*p | 0x20) - 'a' + 10);
        if (sz > (0x3fffffffUL - v) / 16UL) return -1;
        sz = (sz << 4) | v;
        p++;
        digits++;
    }
    while (*p == ' ' || *p == '\t') p++;
    if (!digits) return -1;
    if (*p == ';') {
        if (!has_nl && spool_skip_to_nl(c)) return -1;
        return (long)sz;
    }
    if (!has_nl) return -1;
    if (*p == '\r') p++;
    if (*p != '\n') return -1;
    return (long)sz;
}

// First pass: sum the chunk payloads without touching USB.
static long measure_chunks(spool_cur_t *c)
{
    long total = 0;
    for (;;) {
        long sz = chunk_size(c);
        if (sz < 0) return -1;
        if (sz == 0) {
            char line[128];
            while (spool_line(c, line, sizeof(line)) > 0) {
                if (line[0] == '\r' || line[0] == '\n') break;
            }
            return total;
        }
        if (sz > 0x3fffffffL - total) return -1;
        if ((size_t)sz > s.spool_len - c->off) return -1;
        c->off += (size_t)sz;
        uint8_t cr, lf;
        if (spool_get_byte(c, &cr) || cr != '\r') return -1;
        if (spool_get_byte(c, &lf) || lf != '\n') return -1;
        total += sz;
    }
}

// Second pass: stream only the chunk payloads to the printer.
static int send_chunks(spool_cur_t *c)
{
    for (;;) {
        long sz = chunk_size(c);
        if (sz < 0) return -1;
        if (sz == 0) return 0;
        if ((size_t)sz > s.spool_len - c->off) return -1;
        if (send_spool_range(c->off, (size_t)sz)) return -1;
        c->off += (size_t)sz;
        uint8_t cr, lf;
        if (spool_get_byte(c, &cr) || cr != '\r') return -1;
        if (spool_get_byte(c, &lf) || lf != '\n') return -1;
    }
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

int usb_ipp_open_wait(unsigned vid, unsigned pid, int bus, int address, bool standard,
                      bool (*stop)(void *), void *stop_ctx)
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
    esp_err_t err = usb_printer_job_begin_wait(stop, stop_ctx);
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
    spool_free();
    s.reply_off = s.reply_len = 0;
    s.deskjet = info.vid == 0x03f0 && info.pid == 0x1853;
    s.wait_reply = s.deskjet || (info.vid == 0x03f0 && info.pid == 0xbf2a);
    s.open = true;
    return 0;
}

int usb_ipp_open(unsigned vid, unsigned pid, int bus, int address, bool standard)
{
    return usb_ipp_open_wait(vid, pid, bus, address, standard, NULL, NULL);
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
    return spool_append(data, len);
}

int usb_ipp_sync(void)
{
    if (!s.open || !s.spool_len) return -1;
    if (atomic_load(&s_cancel) || !usb_printer_job_ready()) return -1;

    size_t hn = s.spool_len < USB_IPP_HDR_MAX - 1 ? s.spool_len : USB_IPP_HDR_MAX - 1;
    spool_copy(0, s.hdr, hn);
    s.hdr[hn] = 0;
    char *hend = strstr(s.hdr, "\r\n\r\n");
    if (hn < 12 || memcmp(s.hdr, "POST ", 5) != 0 || !hend) {
        ESP_LOGW(TAG, "bad request header (%u bytes)", (unsigned)hn);
        return -1;
    }
    size_t hlen = (size_t)(hend + 4 - s.hdr);
    s.hdr[hlen] = 0;
    bool chunked = strstr(s.hdr, "chunked") != NULL || strstr(s.hdr, "CHUNKED") != NULL;
    spool_cur_t cur = {hlen};
    long body_len = 0;
    if (chunked) {
        body_len = measure_chunks(&cur);
        if (body_len <= 0) {
            ESP_LOGW(TAG, "chunk measure failed");
            return -1;
        }
    } else {
        body_len = (long)(s.spool_len - hlen);
    }
    if (body_len <= 0) return -1;

    int64_t t0 = now_ms();
    ESP_LOGI(TAG, "upload body=%ld bytes", (long)body_len);
    char req[192];
    int rn = snprintf(req, sizeof(req), "POST /ipp/print HTTP/1.1\r\nHost: localhost\r\n"
                      "Content-Type: application/ipp\r\nContent-Length: %ld\r\nConnection: close\r\n\r\n",
                      (long)body_len);
    if (rn <= 0 || (size_t)rn >= sizeof(req) || send_usb((const uint8_t *)req, (size_t)rn) != 0) {
        ESP_LOGW(TAG, "header send failed");
        return -1;
    }
    cur.off = hlen;
    int send_rc;
    if (chunked)
        send_rc = send_chunks(&cur);
    else
        send_rc = send_spool_range(hlen, (size_t)body_len);
    if (send_rc == 0 && usb_printer_flush() != ESP_OK) send_rc = -1;
    if (send_rc != 0) {
        ESP_LOGW(TAG, "body send failed after %lld ms", (long long)(now_ms() - t0));
        return -1;
    }
    // The request is on the wire: drop the spool before allocating the reply.
    spool_free();
    ESP_LOGI(TAG, "body sent in %lld ms; waiting IPP response", (long long)(now_ms() - t0));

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
    spool_free();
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
