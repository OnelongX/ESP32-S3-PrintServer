// Driverless printing over USB (IPP over USB, interface class 7/1/4).
//
// Any printer that offers this interface describes itself, so nothing here is
// specific to a model: ask which raster format, resolutions, duplex modes and
// colour spaces it takes, then stream Apple Raster (image/urf) or PWG Raster
// (PWG 5102.4) in one constant-8KB Transfer-Encoding: chunked Print-Job
// (pb_usb_ipp.c converts chunked -> Content-Length in two streaming /tmp passes
// without holding multi-MB pages on the router heap).
#include "printer_driver.h"
#include "usb_ipp_transport.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PWG_HEADER_SIZE 1796
#define STREAM_BUF_BYTES 8192
#define MAX_RES 8
#define REPLY_TIMEOUT_MS 2000
#define MAX_REPLY 32768

enum { OP_PRINT_JOB = 0x0002, OP_GET_ATTRS = 0x000b };

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const int paper_points[][2] = {{595, 842}, {612, 792}};

typedef struct {
    bool urf, pwg;                      // document formats
    bool urf_color, urf_gray, pwg_color, pwg_gray;
    bool saw_sides, sides_long, sides_short;
    uint8_t urf_dm;                     // DM1..DM4 advertised in urf-supported
    int urf_res[MAX_RES], pwg_res[MAX_RES];
    int nurf, npwg;
} caps_t;

typedef struct {
    printer_io_t io;
    caps_t caps;
    bool urf, open, failed, http_started;
    int dpi, out_dpi, paper, pages;
    int src_w, src_h, bpp, next_y;          // incoming page
    int width, height, out_bpp, next_out;   // outgoing page
    size_t row_bytes, total;
    uint32_t *acc;                          // box filter, one outgoing row
    int *cols;                              // source span of each outgoing column
    uint8_t *row, *prev;
    int repeat;                             // copies of prev seen so far, -1: none
    size_t tx_used;
    uint8_t tx_buf[STREAM_BUF_BYTES];       // constant 8 KB HTTP chunk buffer
} job_t;

static void put_be16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    put_be16(p, v >> 16);
    put_be16(p + 2, v & 0xffff);
}

static int fail(job_t *j, const char *why, int cmd, int status)
{
    j->failed = true;
    if (j->io.note)
        j->io.note(j->io.ctx, why, cmd, status);
    return -1;
}

// ---------------------------------------------------------------- IPP

static size_t add_attr(uint8_t *b, size_t n, uint8_t tag, const char *name, const char *value)
{
    size_t nl = strlen(name), vl = strlen(value);
    b[n++] = tag;
    put_be16(b + n, (unsigned)nl);
    memcpy(b + n + 2, name, nl);
    n += 2 + nl;
    put_be16(b + n, (unsigned)vl);
    memcpy(b + n + 2, value, vl);
    return n + 2 + vl;
}

static size_t start_request(uint8_t *b, unsigned op)
{
    static const uint8_t head[] = {2, 0, 0, 0, 0, 0, 0, 1, 1};
    memcpy(b, head, sizeof(head));
    put_be16(b + 2, op);
    size_t n = add_attr(b, sizeof(head), 0x47, "attributes-charset", "utf-8");
    n = add_attr(b, n, 0x48, "attributes-natural-language", "en");
    n = add_attr(b, n, 0x45, "printer-uri", "ipp://localhost/ipp/print");
    return add_attr(b, n, 0x42, "requesting-user-name", "ESP32");
}

static int post_head(job_t *j, size_t body)
{
    char h[160];
    int n = snprintf(h, sizeof(h), "POST /ipp/print HTTP/1.1\r\nHost: localhost\r\n"
                     "Content-Type: application/ipp\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", body);
    return j->io.write(j->io.ctx, (const uint8_t *)h, (size_t)n) < 0 ? -1 : 0;
}

static int post_head_chunked(job_t *j)
{
    static const char h[] =
        "POST /ipp/print HTTP/1.1\r\nHost: localhost\r\n"
        "Content-Type: application/ipp\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
    return j->io.write(j->io.ctx, (const uint8_t *)h, sizeof(h) - 1) < 0 ? -1 : 0;
}

// Completes a request. Returns the IPP body length with *body pointing into rx.
static int exchange(job_t *j, unsigned op, uint8_t *rx, const uint8_t **body)
{
    if (j->io.sync(j->io.ctx, "IPP"))
        return fail(j, "no-reply", (int)op, 0);
    size_t got = 0;
    for (;;) {
        int r = got < MAX_REPLY ? j->io.read(j->io.ctx, rx + got, MAX_REPLY - got, REPLY_TIMEOUT_MS) : 0;
        if (r < 0)
            return fail(j, "link-lost", (int)op, 0);
        if (!r)
            break;
        got += (size_t)r;
    }
    // version 1.x/2.x, status, request-id 1
    if (got < 9 || rx[0] < 1 || rx[0] > 2 || rx[4] || rx[5] || rx[6] || rx[7] != 1 ||
        rx[got - 1] != 3)
        return fail(j, "bad-reply", (int)op, 0);
    int status = rx[2] << 8 | rx[3];
    if (status >= 0x0100)
        return fail(j, status == 0x0507 ? "printer-busy" : "rejected", (int)op, status);
    *body = rx;
    return (int)got;
}

static bool is(const char *s, size_t n, const char *want)
{
    return n == strlen(want) && !memcmp(s, want, n);
}

static void add_res(int *list, int *n, int res)
{
    if (res >= 150 && res <= 1200 && *n < MAX_RES)
        list[(*n)++] = res;
}

static void take_value(caps_t *c, const char *name, size_t nl, uint8_t tag, const uint8_t *v, size_t vl)
{
    const char *s = (const char *)v;
    if (is(name, nl, "document-format-supported")) {
        c->urf |= is(s, vl, "image/urf");
        c->pwg |= is(s, vl, "image/pwg-raster");
    } else if (is(name, nl, "sides-supported")) {
        c->saw_sides = true;
        c->sides_long |= is(s, vl, "two-sided-long-edge");
        c->sides_short |= is(s, vl, "two-sided-short-edge");
    } else if (is(name, nl, "urf-supported")) {
        c->urf_gray |= is(s, vl, "W8");
        c->urf_color |= is(s, vl, "SRGB24");
        if (vl == 3 && !memcmp(s, "DM", 2) && s[2] >= '1' && s[2] <= '4') {
            c->urf_dm = (uint8_t)(s[2] - '0');
        } else if (vl > 2 && !memcmp(s, "RS", 2)) {  // RS300-600
            int res = 0;
            for (size_t i = 2; i <= vl; i++) {
                if (i < vl && s[i] >= '0' && s[i] <= '9' && res < 10000) {
                    res = res * 10 + s[i] - '0';
                } else {
                    add_res(c->urf_res, &c->nurf, res);
                    res = 0;
                }
            }
        }
    } else if (is(name, nl, "pwg-raster-document-type-supported")) {
        c->pwg_gray |= is(s, vl, "sgray_8");
        c->pwg_color |= is(s, vl, "srgb_8");
    } else if (is(name, nl, "pwg-raster-document-resolution-supported") && tag == 0x32 && vl == 9 && v[8] == 3 &&
               !memcmp(v, v + 4, 4)) {
        add_res(c->pwg_res, &c->npwg, v[0] || v[1] ? 0 : v[2] << 8 | v[3]);
    }
}

static bool parse_caps(caps_t *c, const uint8_t *b, size_t n)
{
    const char *name = "";
    size_t nl = 0;
    for (size_t i = 8; i < n;) {
        uint8_t tag = b[i++];
        if (tag == 3)
            return i == n;
        if (tag < 0x10) {
            name = NULL;
            nl = 0;
            continue;
        }
        if (n - i < 2)
            return false;
        size_t len = (size_t)(b[i] << 8 | b[i + 1]);
        i += 2;
        if (n - i < len + 2)
            return false;
        if (len) {  // an empty name is a further value of the same attribute
            name = (const char *)b + i;
            nl = len;
        }
        i += len;
        len = (size_t)(b[i] << 8 | b[i + 1]);
        i += 2;
        if (n - i < len)
            return false;
        if (!nl) return false;
        take_value(c, name, nl, tag, b + i, len);
        i += len;
    }
    return false;
}

static int ask_printer(job_t *j)
{
    static const char *const wanted[] = {"document-format-supported", "urf-supported",
                                         "pwg-raster-document-resolution-supported",
                                         "pwg-raster-document-type-supported",
                                         "sides-supported"};
    uint8_t *b = malloc(MAX_REPLY);
    if (!b)
        return -1;
    size_t n = start_request(b, OP_GET_ATTRS);
    for (size_t i = 0; i < sizeof(wanted) / sizeof(wanted[0]); i++)
        n = add_attr(b, n, 0x44, i ? "" : "requested-attributes", wanted[i]);
    b[n++] = 3;
    const uint8_t *body = NULL;
    int got = post_head(j, n) || j->io.write(j->io.ctx, b, n) < 0 ? fail(j, "link-lost", OP_GET_ATTRS, 0)
                                                                  : exchange(j, OP_GET_ATTRS, b, &body);
    if (got > 0 && !parse_caps(&j->caps, body, (size_t)got))
        got = fail(j, "bad-reply", OP_GET_ATTRS, 0);
    free(b);
    return got > 0 ? 0 : -1;
}

// The requested resolution when the printer has it, else its best up to 600.
static int pick_res(const int *list, int n, int want)
{
    int best = 0;
    for (int i = 0; i < n; i++) {
        if (list[i] == want)
            return want;
        if ((list[i] <= 600 && (list[i] > best || best > 600)) || !best)
            best = list[i];
    }
    return best ? best : want;
}

static int effective_sides(const job_t *j)
{
    if (j->io.sides == 1) {
        if (!j->caps.saw_sides || j->caps.sides_long || j->caps.urf_dm > 0)
            return 1;
    } else if (j->io.sides == 2) {
        if (!j->caps.saw_sides || j->caps.sides_short || j->caps.urf_dm > 0)
            return 2;
        if (j->caps.sides_long)
            return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- streaming chunked document

static int flush_tx_chunk(job_t *j)
{
    if (j->failed || j->tx_used == 0)
        return j->failed ? -1 : 0;
    char hdr[16];
    int hn = snprintf(hdr, sizeof(hdr), "%zx\r\n", j->tx_used);
    if (hn <= 0 ||
        j->io.write(j->io.ctx, (const uint8_t *)hdr, (size_t)hn) < 0 ||
        j->io.write(j->io.ctx, j->tx_buf, j->tx_used) < 0 ||
        j->io.write(j->io.ctx, (const uint8_t *)"\r\n", 2) < 0) {
        return fail(j, "link-lost", OP_PRINT_JOB, 0);
    }
    j->tx_used = 0;
    return 0;
}

static int doc_put(job_t *j, const void *data, size_t n)
{
    const uint8_t *p = data;
    while (n && !j->failed) {
        size_t space = STREAM_BUF_BYTES - j->tx_used;
        size_t take = n < space ? n : space;
        memcpy(j->tx_buf + j->tx_used, p, take);
        j->tx_used += take;
        j->total += take;
        p += take;
        n -= take;
        if (j->tx_used == STREAM_BUF_BYTES && flush_tx_chunk(j))
            return -1;
    }
    return j->failed ? -1 : 0;
}

static int begin_stream_job(job_t *j)
{
    if (j->http_started)
        return 0;
    uint8_t b[512];
    size_t n = start_request(b, OP_PRINT_JOB);
    n = add_attr(b, n, 0x42, "job-name", "ESP32 Print Bridge");
    n = add_attr(b, n, 0x49, "document-format", j->urf ? "image/urf" : "image/pwg-raster");
    b[n++] = 2; // job-attributes-tag
    n = add_attr(b, n, 0x44, "media", papers[j->paper].pwg);
    int sides = effective_sides(j);
    if (sides == 1)
        n = add_attr(b, n, 0x44, "sides", "two-sided-long-edge");
    else if (sides == 2)
        n = add_attr(b, n, 0x44, "sides", "two-sided-short-edge");
    b[n++] = 3; // end-of-attributes-tag
    if (j->urf) {
        // UNIRAST streaming header: page_count = 0 signals unknown page count.
        memcpy(b + n, "UNIRAST", 8);
        put_be32(b + n + 8, 0);
        n += 12;
    } else {
        memcpy(b + n, "RaS2", 4);
        n += 4;
    }
    if (post_head_chunked(j))
        return fail(j, "link-lost", OP_PRINT_JOB, 0);
    j->http_started = true;
    return doc_put(j, b, n);
}

// Both formats: a repeat count, then PackBits over whole pixels, 128 = white to the edge.
static int put_row(job_t *j, const uint8_t *row, int repeat)
{
    const size_t b = (size_t)j->out_bpp;
    int end = j->width;
    while (end > 0 && row[(size_t)end * b - 1] == 255 && (b == 1 || (row[(size_t)end * b - 2] == 255 && row[(size_t)end * b - 3] == 255)))
        end--;
    uint8_t c = (uint8_t)repeat;
    if (doc_put(j, &c, 1))
        return -1;
#define PX(i) (row + (size_t)(i) * b)
#define SAME(i, k) (!memcmp(PX(i), PX(k), b))
    for (int x = 0; x < end;) {
        int run = 1;
        while (run < 128 && x + run < end && SAME(x, x + run))
            run++;
        if (run > 1 || x + 1 == end) {
            c = (uint8_t)(run - 1);
            if (doc_put(j, &c, 1) || doc_put(j, PX(x), b))
                return -1;
            x += run;
            continue;
        }
        int lit = 1;
        while (lit < 128 && x + lit < end && (x + lit + 1 >= end || !SAME(x + lit, x + lit + 1)))
            lit++;
        c = lit == 1 ? 0 : (uint8_t)(257 - lit);
        if (doc_put(j, &c, 1) || doc_put(j, PX(x), (size_t)lit * b))
            return -1;
        x += lit;
    }
#undef PX
#undef SAME
    c = 128;
    return end < j->width ? doc_put(j, &c, 1) : 0;
}

static int flush_row(job_t *j)
{
    int r = j->repeat < 0 ? 0 : put_row(j, j->prev, j->repeat);
    j->repeat = -1;
    return r;
}

static int emit_row(job_t *j)
{
    if (j->repeat >= 0 && j->repeat < 255 && !memcmp(j->row, j->prev, j->row_bytes)) {
        j->repeat++;
        return 0;
    }
    if (flush_row(j))
        return -1;
    uint8_t *t = j->prev;
    j->prev = j->row;
    j->row = t;
    j->repeat = 0;
    return 0;
}

static int page_header(job_t *j)
{
    int sides = effective_sides(j);
    if (j->urf) {
        uint8_t h[32] = {0};
        h[0] = (uint8_t)(j->out_bpp * 8);
        h[1] = j->out_bpp == 3 ? 1 : 0;                      // sRGB, sGray
        h[2] = (uint8_t)(sides == 1 ? 2 : sides == 2 ? 3 : 1); // 1=one-sided, 2=long-edge, 3=short-edge
        h[3] = 4;                                            // normal quality
        put_be32(h + 12, (uint32_t)j->width);
        put_be32(h + 16, (uint32_t)j->height);
        put_be32(h + 20, (uint32_t)j->out_dpi);
        return doc_put(j, h, sizeof(h));
    }
    uint8_t h[PWG_HEADER_SIZE];
    memset(h, 0, sizeof(h));
    memcpy(h, "PwgRaster", 9);
    put_be32(h + 272, sides != 0 ? 1u : 0u);                 // Duplex
    put_be32(h + 276, (uint32_t)j->out_dpi);
    put_be32(h + 280, (uint32_t)j->out_dpi);
    put_be32(h + 340, 1);
    put_be32(h + 352, (uint32_t)paper_points[j->paper][0]);
    put_be32(h + 356, (uint32_t)paper_points[j->paper][1]);
    put_be32(h + 372, (uint32_t)j->width);
    put_be32(h + 376, (uint32_t)j->height);
    put_be32(h + 384, 8);
    put_be32(h + 388, (uint32_t)(j->out_bpp * 8));
    put_be32(h + 392, (uint32_t)j->row_bytes);
    put_be32(h + 400, j->out_bpp == 3 ? 19u : 18u);
    put_be32(h + 368, sides == 2 ? 1u : 0u);                 // Tumble (short-edge)
    put_be32(h + 420, (uint32_t)j->out_bpp);
    put_be32(h + 456, 1);
    put_be32(h + 460, 1);
    return doc_put(j, h, sizeof(h));
}

// ---------------------------------------------------------------- driver

static void free_page(job_t *j)
{
    free(j->acc);
    free(j->cols);
    j->cols = NULL;
    free(j->row);
    free(j->prev);
    j->acc = NULL;
    j->row = j->prev = NULL;
}

static void free_job(job_t *j)
{
    free_page(j);
    free(j);
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    if (!io->read || !io->sync) {
        fail(j, "no-backchannel", 0, 0);
        goto out;
    }
    if (ask_printer(j))
        goto out;
    const caps_t *c = &j->caps;
    if (!c->urf && !c->pwg) {
        fail(j, "no-raster-format", OP_GET_ATTRS, 0);
        goto out;
    }
    j->urf = c->urf;
    j->out_dpi = j->urf ? pick_res(c->urf_res, c->nurf, dpi) : pick_res(c->pwg_res, c->npwg, dpi);
    return j;
out:
    free_job(j);
    return NULL;
}

// Source samples [*a, *b) that make up outgoing sample i.
static void span(int i, int from, int to, int max, int *a, int *b)
{
    *a = (int)((long long)i * from / to);
    *b = (int)((long long)(i + 1) * from / to);
    if (*b <= *a)
        *b = *a + 1;
    if (*b > max)
        *b = max;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    const caps_t *c = &j->caps;
    bool color = j->urf ? c->urf_color : c->pwg_color, gray = j->urf ? c->urf_gray : c->pwg_gray;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    // A printer that names no colour space gets what the page is.
    j->out_bpp = !color && !gray ? bpp : bpp == 3 ? (color ? 3 : 1) : (gray ? 1 : 3);
    j->width = (int)((long long)src_w * j->out_dpi / j->dpi);
    j->height = (int)((long long)src_h * j->out_dpi / j->dpi);
    if (j->width < 1 || j->height < 1)
        return -1;
    j->row_bytes = (size_t)j->width * (size_t)j->out_bpp;
    j->next_y = j->next_out = 0;
    j->repeat = -1;
    free_page(j);
    j->acc = malloc(j->row_bytes * sizeof(*j->acc));
    j->cols = malloc((size_t)j->width * 2 * sizeof(*j->cols));
    j->row = malloc(j->row_bytes);
    j->prev = malloc(j->row_bytes);
    if (!j->acc || !j->cols || !j->row || !j->prev)
        return fail(j, "out-of-memory", 0, 0);
    for (int x = 0; x < j->width; x++)
        span(x, j->dpi, j->out_dpi, src_w, j->cols + 2 * x, j->cols + 2 * x + 1);
    if (begin_stream_job(j) || page_header(j))
        return -1;
    j->pages++;
    j->open = true;
    return 0;
}

static void sample(const job_t *j, const uint8_t *px, int x, uint32_t out[3])
{
    const int a = j->cols[2 * x], b = j->cols[2 * x + 1];
    uint32_t s[3] = {0, 0, 0};
    for (int i = a; i < b; i++) {
        const uint8_t *p = px + (size_t)i * (size_t)j->bpp;
        if (j->bpp == 1 || j->out_bpp == 1) {
            uint32_t g = j->bpp == 1 ? p[0] : (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8;
            s[0] += g;
            s[1] += g;
            s[2] += g;
        } else {
            s[0] += p[0];
            s[1] += p[1];
            s[2] += p[2];
        }
    }
    uint32_t n = (uint32_t)(b - a);
    for (int k = 0; k < 3; k++)
        out[k] = n == 1 ? s[k] : n ? s[k] / n : 255;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    if (j->io.stopped && j->io.stopped(j->io.ctx))
        return fail(j, "canceled", OP_PRINT_JOB, 0);
    j->next_y++;
    while (j->next_out < j->height) {
        int a, b;
        span(j->next_out, j->dpi, j->out_dpi, j->src_h, &a, &b);
        if (y < a)
            break;
        if (!px && b - a == 1) {
            memset(j->row, 255, j->row_bytes);
            j->next_out++;
            if (emit_row(j))
                return -1;
            continue;
        }
        if (y == a)
            memset(j->acc, 0, j->row_bytes * sizeof(*j->acc));
        for (int x = 0; x < j->width; x++) {
            uint32_t v[3] = {255, 255, 255};
            if (px)
                sample(j, px, x, v);
            for (int k = 0; k < j->out_bpp; k++)
                j->acc[(size_t)x * (size_t)j->out_bpp + (size_t)k] += v[k];
        }
        if (y < b - 1)
            break;
        for (size_t i = 0; i < j->row_bytes; i++)
            j->row[i] = (uint8_t)(b - a == 1 ? j->acc[i] : j->acc[i] / (uint32_t)(b - a));
        j->next_out++;
        if (emit_row(j))
            return -1;
    }
    return 0;
}

static int page_end(void *job)
{
    job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    while (j->next_y < j->src_h)
        if (page_line(j, j->next_y, NULL))
            return -1;
    while (j->next_out < j->height) {
        memset(j->row, 255, j->row_bytes);
        j->next_out++;
        if (emit_row(j))
            return -1;
    }
    if (flush_row(j))
        return -1;
    j->open = false;
    return 0;
}

static int finish_stream_job(job_t *j)
{
    if (!j->http_started)
        return 0;
    if (flush_tx_chunk(j))
        return -1;
    if (j->io.write(j->io.ctx, (const uint8_t *)"0\r\n\r\n", 5) < 0)
        return fail(j, "link-lost", OP_PRINT_JOB, 0);
    uint8_t *rx = malloc(MAX_REPLY);
    if (!rx)
        return fail(j, "out-of-memory", 0, 0);
    const uint8_t *body = NULL;
    int r = exchange(j, OP_PRINT_JOB, rx, &body) > 0 ? 0 : -1;
    free(rx);
    return r;
}

static int job_end(void *job)
{
    job_t *j = job;
    bool stop = j->open || !j->pages || (j->io.stopped && j->io.stopped(j->io.ctx));
    int r = j->failed || j->open ? -1 : 0;
    if (!r && !stop)
        r = finish_stream_job(j);
    free_job(j);
    return r;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    int w = 21000 * dpi / 2540, h = 29700 * dpi / 2540;
    uint8_t *row = malloc((size_t)w);
    void *j = row ? job_begin(d, io, dpi, 0) : NULL;
    int r = j ? page_begin(j, w, h, 1) : -1;
    for (int y = 0; y < h && !r; y++) {
        bool frame = y > h / 4 && y < h * 3 / 4;
        for (int x = 0; x < w && frame; x++)
            row[x] = x < w / 8 || x >= w * 7 / 8 ? 255 : (uint8_t)((x - w / 8) * 255 / (w * 3 / 4));
        r = page_line(j, y, frame ? row : NULL);
        if (io->progress && (y & 63) == 63)
            io->progress(io->ctx, y, h);
    }
    if (!r)
        r = page_end(j);
    if (j && job_end(j))
        r = -1;
    free(row);
    return r;
}

const printer_driver_t generic_ipp_usb_driver = {
    .id = "generic-ipp-usb",
    .make_model = "Driverless Printer (IPP over USB)",
    .usb_mfg = "Generic",
    .usb_mdl = "IPP over USB",
    .color = true,
    .usb_ipp = true,
    .duplex = DUPLEX_NORMAL,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = papers,
    .npapers = 2,
    .margin_left = 423,
    .margin_right = 423,
    .margin_top = 423,
    .margin_bottom = 423,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
