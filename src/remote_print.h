// Fixed A4/Letter raster on a private, authenticated job channel. The transport
// owns the bounded buffer. Only the local printer driver may emit printer commands.
#pragma once
#include "printer_driver.h"
#include "raster.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
static inline void *rp_alloc_psram(size_t n) {
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}
#else
static inline void *rp_alloc_psram(size_t n) {
    return malloc(n);
}
#endif

#define RP_WIDTH 2480
#define RP_HEIGHT 3508
#define RP_PAGE ((size_t)(RP_WIDTH / 8) * RP_HEIGHT)
#define RP_MAX_PAGES 3

#define RP600_WIDTH 4960
#define RP600_HEIGHT 7016
#define RP600_ROW_BYTES (RP600_WIDTH / 8)
#define RP600_HDR_BYTES 16
#define RP600_MAX_BYTES (8u * 1024u * 1024u)

#define RP_RASTER_MAX_PAGES 50
#define RP_RASTER_MAX_BYTES (30u * 1024u * 1024u)
#define RP_PDF_MAX_BYTES (2560u * 1024u)
#define RP_BLOCK_DATA_MAX 32768u
#define RP_BLOCK_WIRE_MAX (RP_BLOCK_DATA_MAX + 32u)
#define RP_BLOCK_Z1_WIRE_MAX (RP_BLOCK_DATA_MAX + 36u)
#define RP_BLOCK_Z1_SPOOL_BYTES (RP_BLOCK_Z1_WIRE_MAX + RP_BLOCK_DATA_MAX)

static inline bool rp_valid_size(size_t n) {
    return n && n <= RP_PAGE * RP_MAX_PAGES && n % RP_PAGE == 0;
}

static inline bool rp_has_a4(const printer_driver_t *d) {
    if (!d || !d->papers) return false;
    for (int i = 0; i < d->npapers; ++i)
        if (d->papers[i].name && !strcmp(d->papers[i].name, "A4"))
            return true;
    return false;
}

static inline bool rp_is_bench(const printer_driver_t *d) {
    if (!d || !d->id) return true;
    if (strstr(d->id, "-ref") || !strcmp(d->id, "generic-urf-ippusb"))
        return true;
    return strstr(d->id, "-jbig1") && strcmp(d->id, "hp-qpdl3-jbig1") != 0;
}

static inline bool rp_deskjet(const printer_driver_t *d) {
    return d && d->usb_ipp && !strcmp(d->id, "hp-deskjet-2700");
}

static inline bool rp_supported(const printer_driver_t *d) {
    return d && d->id && rp_has_a4(d) && !rp_is_bench(d) &&
           strcmp(d->id, "generic-ps") != 0 &&
           strcmp(d->id, "epson-lq630k") != 0 &&
           strncmp(d->id, "canon-capt", 10) != 0;
}

static inline bool rp_color_supported(const printer_driver_t *d) {
    return rp_supported(d) && d->color;
}

// The same capability check gates both reporting and execution. An IPP
// interface can never accept raw CUPS output or another driver's stream.
// Keep the JSON wire token "mono" for local-driver routes so existing cloud
// servers remain compatible; color/URF/32k-block support is advertised via headers.
static inline const char *rp_route(const printer_driver_t *d, unsigned vid, unsigned pid, bool ipp) {
    if (!vid) return NULL;
    if (ipp) {
        if (!d || !d->usb_ipp || !rp_supported(d)) return NULL;
        if ((d->usb_vid && d->usb_vid != vid) || (d->usb_pid && d->usb_pid != pid)) return NULL;
        return "mono";
    }
    if (!d) return "cups";
    return !d->usb_ipp && rp_supported(d) ? "mono" : NULL;
}

static inline void rp_urf_caps_ex(const printer_driver_t *d, const char *device_id, char *buf, size_t cap) {
    if (!cap) return;
    if (!d) { buf[0] = 0; return; }
    int duplex = device_id ? printer_driver_duplex(d, device_id) : 0;
    // OKI Hi-PER C 600-dpi colour needs ~17 MB heap; keep remote colour at 300 dpi.
    if (d->id && !strcmp(d->id, "oki-hiperc")) {
        snprintf(buf, cap, "V1.4,CP1,W8,SRGB24,RS300,MT1,PQ3-4-5%s",
                 duplex == DUPLEX_ROTATED ? ",DM3" : duplex ? ",DM1" : "");
        return;
    }
    printer_driver_urf(d, duplex, buf, cap);
}

static inline void rp_urf_caps(const printer_driver_t *d, char *buf, size_t cap) {
    rp_urf_caps_ex(d, NULL, buf, cap);
}

static inline bool rp_has_600(const printer_driver_t *d) {
    return rp_supported(d) && printer_driver_has_dpi(d, 600);
}

static inline int rp_render(const printer_driver_t *d, const printer_io_t *io, const uint8_t *bits, size_t n,
                            uint8_t *row, bool (*stop)(void *)) {
    if (!rp_supported(d) || !io || !io->write || !stop || !bits || !row || !rp_valid_size(n) || stop(io->ctx))
        return -1;
    bool upscale = !printer_driver_has_dpi(d, 300) && printer_driver_has_dpi(d, 600);
    int dpi = upscale ? 600 : 300;
    uint8_t *row2 = upscale ? (uint8_t *)rp_alloc_psram(RP600_WIDTH) : NULL;
    if (upscale && !row2) return -1;
    void *job = d->job_begin(d, io, dpi, 0);
    if (!job) { free(row2); return -1; }
    int rc = 0;
    for (size_t page = 0; !rc && page < n / RP_PAGE; ++page) {
        rc = d->page_begin(job, upscale ? RP600_WIDTH : RP_WIDTH, upscale ? RP600_HEIGHT : RP_HEIGHT, 1);
        for (int y = 0; !rc && y < RP_HEIGHT; ++y) {
            if (stop(io->ctx)) { rc = -1; break; }
#ifdef ESP_PLATFORM
            if ((y & 63) == 63)
                vTaskDelay(1);
#endif
            if (upscale) {
                for (int x = 0; x < RP_WIDTH; x++) {
                    uint8_t v = (bits[x >> 3] & (0x80 >> (x & 7))) ? 0 : 255;
                    row2[2 * x] = v;
                    row2[2 * x + 1] = v;
                }
                bits += RP_WIDTH / 8;
                rc = d->page_line(job, 2 * y, row2);
                if (!rc) rc = d->page_line(job, 2 * y + 1, row2);
            } else {
                for (int x = 0; x < RP_WIDTH; x++)
                    row[x] = (bits[x >> 3] & (0x80 >> (x & 7))) ? 0 : 255;
                bits += RP_WIDTH / 8;
                rc = d->page_line(job, y, row);
            }
        }
        if (!rc) rc = d->page_end(job);
    }
    int end = d->job_end(job);
    free(row2);
    return rc || end ? -1 : 0;
}

static inline bool rp_mono_pack_parse(const uint8_t *buf, size_t n, uint32_t *w_out, uint32_t *h_out,
                                      uint16_t *dpi_out, uint16_t *pages_out) {
    if (!buf || n < RP600_HDR_BYTES + 1 || n > RP600_MAX_BYTES) return false;
    if (buf[0]!='O' || buf[1]!='P' || buf[2]!='R' || buf[3]!='1') return false;
    uint32_t w = (uint32_t)buf[4] | ((uint32_t)buf[5]<<8) | ((uint32_t)buf[6]<<16) | ((uint32_t)buf[7]<<24);
    uint32_t h = (uint32_t)buf[8] | ((uint32_t)buf[9]<<8) | ((uint32_t)buf[10]<<16) | ((uint32_t)buf[11]<<24);
    uint16_t dpi = (uint16_t)buf[12] | ((uint16_t)buf[13]<<8);
    uint16_t pages = (uint16_t)buf[14] | ((uint16_t)buf[15]<<8);
    bool geom_ok = (dpi == 600 && w == RP600_WIDTH && h == RP600_HEIGHT) ||
                   (dpi == 300 && w == RP_WIDTH && h == RP_HEIGHT);
    if (!geom_ok || pages < 1 || pages > RP_MAX_PAGES) return false;
    if (w_out) *w_out = w;
    if (h_out) *h_out = h;
    if (dpi_out) *dpi_out = dpi;
    if (pages_out) *pages_out = pages;
    return true;
}

static inline bool rp_mono600_parse(const uint8_t *buf, size_t n, uint16_t *pages_out) {
    return rp_mono_pack_parse(buf, n, NULL, NULL, NULL, pages_out);
}

// Stream-decode OPR1 PackBits 1-bit stream (300 or 600 dpi) one row at a time.
static inline int rp_render_mono600(const printer_driver_t *d, const printer_io_t *io, const uint8_t *buf, size_t n,
                                    uint8_t *row, bool (*stop)(void *)) {
    uint32_t w = 0, h = 0;
    uint16_t dpi = 0, pages = 0;
    if (!rp_supported(d) || !io || !io->write || !stop || !row ||
        !rp_mono_pack_parse(buf, n, &w, &h, &dpi, &pages) || stop(io->ctx))
        return -1;
    bool upscale = (dpi == 300 && !printer_driver_has_dpi(d, 300) && printer_driver_has_dpi(d, 600));
    int target_dpi = upscale ? 600 : (int)dpi;
    if (!printer_driver_has_dpi(d, target_dpi))
        return -1;
    void *job = d->job_begin(d, io, target_dpi, 0);
    if (!job) return -1;
    const size_t row_bytes = w / 8;
    uint8_t bits[RP600_ROW_BYTES];
    size_t pos = RP600_HDR_BYTES;
    int8_t run_hdr = 0;
    size_t run_left = 0;
    uint8_t run_val = 0;
    int rc = 0;
    for (uint16_t page = 0; !rc && page < pages; ++page) {
        rc = d->page_begin(job, upscale ? RP600_WIDTH : (int)w, upscale ? RP600_HEIGHT : (int)h, 1);
        for (uint32_t y = 0; !rc && y < h; ++y) {
            if (stop(io->ctx)) { rc = -1; break; }
#ifdef ESP_PLATFORM
            if ((y & 63) == 63)
                vTaskDelay(1);
#endif
            for (size_t bx = 0; bx < row_bytes; ) {
                while (!run_left) {
                    if (pos >= n) { rc = -1; break; }
                    run_hdr = (int8_t)buf[pos++];
                    if (run_hdr >= 0) {
                        run_left = (size_t)run_hdr + 1;
                        if (pos + run_left > n) { rc = -1; break; }
                    } else if (run_hdr > -128) {
                        if (pos >= n) { rc = -1; break; }
                        run_val = buf[pos++];
                        run_left = (size_t)(1 - run_hdr);
                    }
                }
                if (rc) break;
                size_t take = row_bytes - bx;
                if (take > run_left) take = run_left;
                if (run_hdr >= 0) {
                    memcpy(bits + bx, buf + pos, take);
                    pos += take;
                } else {
                    memset(bits + bx, run_val, take);
                }
                bx += take;
                run_left -= take;
            }
            if (rc) break;
            if (upscale) {
                for (uint32_t x = 0; x < w; ++x) {
                    uint8_t v = (bits[x >> 3] & (0x80 >> (x & 7))) ? 0 : 255;
                    row[2 * x] = v;
                    row[2 * x + 1] = v;
                }
                rc = d->page_line(job, (int)(2 * y), row);
                if (!rc) rc = d->page_line(job, (int)(2 * y + 1), row);
            } else {
                for (uint32_t x = 0; x < w; ++x)
                    row[x] = (bits[x >> 3] & (0x80 >> (x & 7))) ? 0 : 255;
                rc = d->page_line(job, (int)y, row);
            }
        }
        if (!rc) rc = d->page_end(job);
    }
    if (!rc && (run_left || pos != n)) rc = -1;
    int end = d->job_end(job);
    return rc || end ? -1 : 0;
}

// ===========================================================================
// Streaming 24-bit sRGB Colour / 8-bit Grayscale URF & PWG Raster support

static inline bool rp_is_raster_type(const char *type) {
    return type && (!strcmp(type, "urf") || !strcmp(type, "urf-2s") || !strcmp(type, "urf-2t") ||
                    !strcmp(type, "pwg") || !strcmp(type, "raster") || !strcmp(type, "color") ||
                    !strcmp(type, "pwg-2s") || !strcmp(type, "pwg-2t") ||
                    !strcmp(type, "color-2s") || !strcmp(type, "color-2t"));
}

static inline bool rp_is_pdf_type(const char *type) {
    return type && (!strcmp(type, "pdf") || !strcmp(type, "pdf-2s") || !strcmp(type, "pdf-2t"));
}

static inline bool rp_type_requires_color(const char *type) {
    return type && (!strcmp(type, "color") || !strcmp(type, "color-2s") || !strcmp(type, "color-2t"));
}

static inline int rp_type_sides(const char *type) {
    if (!type) return 0;
    if (!strcmp(type, "pwg-2s") || !strcmp(type, "color-2s") ||
        !strcmp(type, "urf-2s") || !strcmp(type, "pdf-2s")) return 1;
    if (!strcmp(type, "pwg-2t") || !strcmp(type, "color-2t") ||
        !strcmp(type, "urf-2t") || !strcmp(type, "pdf-2t")) return 2;
    return 0;
}

static inline bool rp_raster_magic_ok(const char *type, const uint8_t *hdr, size_t len) {
    if (!type || !hdr || len < 12 || !rp_is_raster_type(type)) return false;
    bool is_urf = !memcmp(hdr, "UNIRAST\0", 8);
    bool is_pwg = !memcmp(hdr, "RaS2", 4);
    if (!strcmp(type, "urf") || !strcmp(type, "urf-2s") || !strcmp(type, "urf-2t")) return is_urf;
    if (!strcmp(type, "pwg") || !strcmp(type, "pwg-2s") || !strcmp(type, "pwg-2t")) return is_pwg;
    return is_urf || is_pwg;
}

static inline size_t rp_framed_wire_size(size_t bytes) {
    return bytes + 32u * ((bytes + RP_BLOCK_DATA_MAX - 1u) / RP_BLOCK_DATA_MAX);
}

typedef struct {
    const printer_driver_t *drv;
    printer_io_t io;
    bool (*stop)(void *);
    void (*on_page)(void *ctx, int page);
    void *page_ctx;
    void *drv_job;
    int dpi;
    int pages_done;
    bool force_gray;
    bool cb_err;
    uint8_t *gray_row;
    int gray_w;
} rp_raster_pipe_t;

static inline int rp_raster_page_begin(void *user, const raster_page_t *pg) {
    rp_raster_pipe_t *p = (rp_raster_pipe_t *)user;
    const printer_driver_t *d = p->drv;
    if (p->stop(p->io.ctx)) { p->cb_err = true; return 1; }
    if (pg->page < 1 || pg->page > RP_RASTER_MAX_PAGES || !printer_driver_has_dpi(d, pg->dpi)) {
        p->cb_err = true;
        return 2;
    }
    if (d->id && !strcmp(d->id, "oki-hiperc") && pg->bytes_pp == 3 && pg->dpi > 300) {
        p->cb_err = true;
        return 2;
    }
    if (p->on_page) p->on_page(p->page_ctx, pg->page);
    if (!p->drv_job) {
        int paper = printer_driver_paper_for(d, pg->width, pg->height, pg->dpi);
        p->dpi = pg->dpi;
        p->drv_job = d->job_begin(d, &p->io, pg->dpi, paper);
        if (!p->drv_job) { p->cb_err = true; return 3; }
    } else if (pg->dpi != p->dpi) {
        p->cb_err = true;
        return 2;
    }
    bool fg = (!d->color && pg->bytes_pp == 3);
    if (fg && (p->gray_w < pg->width || !p->gray_row)) {
        uint8_t *g = (uint8_t *)rp_alloc_psram((size_t)pg->width);
        if (!g) { p->cb_err = true; return 3; }
        free(p->gray_row);
        p->gray_row = g;
        p->gray_w = pg->width;
    }
    p->force_gray = fg;
    if (d->page_begin(p->drv_job, pg->width, pg->height, fg ? 1 : pg->bytes_pp)) {
        p->cb_err = true;
        return 4;
    }
    return 0;
}

static inline int rp_raster_line(void *user, int y, const uint8_t *px) {
    rp_raster_pipe_t *p = (rp_raster_pipe_t *)user;
    if (p->stop(p->io.ctx)) { p->cb_err = true; return 1; }
#ifdef ESP_PLATFORM
    if ((y & 63) == 63)
        vTaskDelay(1);
#endif
    const uint8_t *row = px;
    if (p->force_gray && px) {
        uint8_t *g = p->gray_row;
        for (int x = 0; x < p->gray_w; ++x) {
            const uint8_t *q = px + (size_t)x * 3u;
            g[x] = (uint8_t)((77u * q[0] + 150u * q[1] + 29u * q[2] + 128u) >> 8);
        }
        row = g;
    }
    if (p->drv->page_line(p->drv_job, y, row)) {
        p->cb_err = true;
        return 4;
    }
    return 0;
}

static inline int rp_raster_page_end(void *user, const raster_page_t *pg) {
    (void)pg;
    rp_raster_pipe_t *p = (rp_raster_pipe_t *)user;
    if (p->drv->page_end(p->drv_job)) {
        p->cb_err = true;
        return 4;
    }
    p->pages_done++;
    return 0;
}

static inline int rp_render_raster_ex(const printer_driver_t *d, const printer_io_t *io,
                                      raster_read_fn read_fn, void *read_ctx,
                                      bool require_color, bool (*stop)(void *),
                                      void (*on_page)(void *ctx, int page), void *page_ctx) {
    if (!rp_supported(d) || !io || !io->write || !read_fn || !stop ||
        (require_color && !d->color) || stop(io->ctx))
        return -1;
    rp_raster_pipe_t p = {
        .drv = d,
        .io = *io,
        .stop = stop,
        .on_page = on_page,
        .page_ctx = page_ctx,
    };
    const raster_cb_t cb = {rp_raster_page_begin, rp_raster_line, rp_raster_page_end};
    int r = raster_decode(read_fn, read_ctx, &cb, &p);
    bool decode_ok = (r > 0 && !p.cb_err && r == p.pages_done);
    int end = p.drv_job ? d->job_end(p.drv_job) : -1;
    free(p.gray_row);
    return (decode_ok && end == 0) ? 0 : -1;
}

static inline int rp_render_raster(const printer_driver_t *d, const printer_io_t *io,
                                   raster_read_fn read_fn, void *read_ctx,
                                   bool require_color, bool (*stop)(void *)) {
    return rp_render_raster_ex(d, io, read_fn, read_ctx, require_color, stop, NULL, NULL);
}

typedef struct {
    const uint8_t *buf;
    size_t len, pos;
} rp_mem_cursor_t;

static inline int rp_mem_read(void *ctx, uint8_t *dst, size_t n) {
    rp_mem_cursor_t *c = (rp_mem_cursor_t *)ctx;
    size_t rem = c->len - c->pos;
    if (!rem) return 0;
    if (n > rem) n = rem;
    memcpy(dst, c->buf + c->pos, n);
    c->pos += n;
    return (int)n;
}

static inline int rp_render_raster_mem(const printer_driver_t *d, const printer_io_t *io,
                                       const uint8_t *buf, size_t len, const char *type,
                                       bool (*stop)(void *)) {
    if (!rp_raster_magic_ok(type, buf, len)) return -1;
    rp_mem_cursor_t cur = {.buf = buf, .len = len, .pos = 0};
    return rp_render_raster(d, io, rp_mem_read, &cur, rp_type_requires_color(type), stop);
}

// ===========================================================================
// sha256-32k-v1 / sha256-32k-z1 authenticated block-chain streaming reader
// (up to 30 MiB in 32-64 KiB PSRAM, 100% lossless per-block raw DEFLATE in z1)

typedef struct {
    void *ctx;
    int (*read_wire)(void *ctx, uint8_t *dst, size_t len);
    bool (*is_complete)(void *ctx);
    bool (*sha256)(const void *data, size_t len, uint8_t out[32]);
    bool (*total_update)(void *ctx, const uint8_t *data, size_t len);
    bool (*total_finish)(void *ctx, uint8_t out[32]);
    int (*inflate_raw)(const uint8_t *in, size_t in_len, uint8_t *out, size_t expected_len);
    uint8_t *spool;     // v1: >= RP_BLOCK_WIRE_MAX; z1: >= RP_BLOCK_Z1_WIRE_MAX
    uint8_t *plain_buf; // v1: aliases spool + 32; z1: separate RP_BLOCK_DATA_MAX buffer
    size_t total_left, cur_off, cur_len;
    uint16_t next_wire_len;
    uint8_t next_hash[32], expected_total[32];
    bool z1;
    bool failed;
} rp_block_reader_t;

static inline bool rp_block_fetch_one(rp_block_reader_t *b) {
    if (b->failed || !b->total_left) return false;
    size_t count = b->total_left > RP_BLOCK_DATA_MAX ? RP_BLOCK_DATA_MAX : b->total_left;
    uint8_t actual[32];
    if (b->z1) {
        size_t need = b->next_wire_len;
        if (need < 37u || need > RP_BLOCK_Z1_WIRE_MAX) { b->failed = true; return false; }
        for (size_t at = 0; at < need; ) {
            size_t take = need - at;
            int got = b->read_wire(b->ctx, b->spool + at, take > 4096u ? 4096u : take);
            if (got <= 0 || (size_t)got > take) { b->failed = true; return false; }
            at += (size_t)got;
        }
        if (!b->sha256(b->spool, need, actual) || memcmp(actual, b->next_hash, 32) != 0) {
            b->failed = true;
            return false;
        }
        uint16_t next_w = ((uint16_t)b->spool[32] << 8) | b->spool[33];
        uint16_t meta = ((uint16_t)b->spool[34] << 8) | b->spool[35];
        bool is_deflated = (meta & 0x8000u) != 0;
        size_t plain_len = (size_t)(meta & 0x7FFFu) + 1u;
        size_t data_len = need - 36u;
        if (plain_len != count) { b->failed = true; return false; }
        if (is_deflated) {
            if (data_len >= plain_len || !b->inflate_raw ||
                b->inflate_raw(b->spool + 36u, data_len, b->plain_buf, plain_len) != 0) {
                b->failed = true;
                return false;
            }
        } else {
            if (data_len != plain_len) { b->failed = true; return false; }
            memcpy(b->plain_buf, b->spool + 36u, plain_len);
        }
        if (!b->total_update(b->ctx, b->plain_buf, count)) { b->failed = true; return false; }
        memcpy(b->next_hash, b->spool, 32);
        b->next_wire_len = next_w;
    } else {
        size_t need = count + 32u;
        for (size_t at = 0; at < need; ) {
            size_t take = need - at;
            int got = b->read_wire(b->ctx, b->spool + at, take > 4096u ? 4096u : take);
            if (got <= 0 || (size_t)got > take) { b->failed = true; return false; }
            at += (size_t)got;
        }
        if (!b->sha256(b->spool, need, actual) || memcmp(actual, b->next_hash, 32) != 0 ||
            !b->total_update(b->ctx, b->spool + 32, count)) {
            b->failed = true;
            return false;
        }
        memcpy(b->next_hash, b->spool, 32);
    }
    b->total_left -= count;
    b->cur_off = 0;
    b->cur_len = count;
    if (b->total_left == 0) {
        static const uint8_t zero32[32] = {0};
        if ((b->z1 && b->next_wire_len != 0) ||
            memcmp(b->next_hash, zero32, 32) != 0 ||
            (b->is_complete && !b->is_complete(b->ctx)) ||
            !b->total_finish(b->ctx, actual) ||
            memcmp(actual, b->expected_total, 32) != 0) {
            b->failed = true;
            return false;
        }
    }
    return true;
}

static inline bool rp_block_init(rp_block_reader_t *b, uint8_t *spool, size_t total_bytes,
                                 const uint8_t root_hash[32], const uint8_t expected_total[32]) {
    if (!b || !spool || total_bytes < 16u || total_bytes > RP_RASTER_MAX_BYTES ||
        !b->read_wire || !b->sha256 || !b->total_update || !b->total_finish)
        return false;
    b->spool = spool;
    b->plain_buf = spool + 32u;
    b->total_left = total_bytes;
    b->cur_off = 0;
    b->cur_len = 0;
    b->next_wire_len = 0;
    b->z1 = false;
    b->failed = false;
    memcpy(b->next_hash, root_hash, 32);
    memcpy(b->expected_total, expected_total, 32);
    return rp_block_fetch_one(b);
}

static inline bool rp_block_init_z1(rp_block_reader_t *b, uint8_t *spool_and_plain, size_t total_bytes,
                                    uint16_t first_wire_len, const uint8_t root_hash[32],
                                    const uint8_t expected_total[32],
                                    int (*inflate_fn)(const uint8_t *, size_t, uint8_t *, size_t)) {
    if (!b || !spool_and_plain || total_bytes < 16u || total_bytes > RP_RASTER_MAX_BYTES ||
        first_wire_len < 37u || first_wire_len > RP_BLOCK_Z1_WIRE_MAX ||
        !b->read_wire || !b->sha256 || !b->total_update || !b->total_finish || !inflate_fn)
        return false;
    b->spool = spool_and_plain;
    b->plain_buf = spool_and_plain + RP_BLOCK_Z1_WIRE_MAX;
    b->inflate_raw = inflate_fn;
    b->total_left = total_bytes;
    b->cur_off = 0;
    b->cur_len = 0;
    b->next_wire_len = first_wire_len;
    b->z1 = true;
    b->failed = false;
    memcpy(b->next_hash, root_hash, 32);
    memcpy(b->expected_total, expected_total, 32);
    return rp_block_fetch_one(b);
}

static inline int rp_block_read(void *ctx, uint8_t *dst, size_t cap) {
    rp_block_reader_t *b = (rp_block_reader_t *)ctx;
    if (b->failed) return -1;
    if (b->cur_off == b->cur_len) {
        if (!b->total_left) return 0;
        if (!rp_block_fetch_one(b)) return -1;
    }
    size_t avail = b->cur_len - b->cur_off;
    if (cap > avail) cap = avail;
    memcpy(dst, b->plain_buf + b->cur_off, cap);
    b->cur_off += cap;
    return (int)cap;
}
