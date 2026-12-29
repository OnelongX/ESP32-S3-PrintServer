// Generic IPP 2.0 + PWG Raster (5102.4) driver for USB 7/1/4 (IPP-over-USB) and
// network IPP printers (TCP port 631). Emits HTTP/1.1 chunked POST /ipp/print
// containing IPP 2.0 Print-Job + streaming PWG Raster PackBits pages.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARGIN_PT 12
#define MARGIN_HMM 423
#define PWG_HEADER_SIZE 1796

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const int paper_points[][2] = {{595, 842}, {612, 792}};

typedef struct {
    printer_io_t io;
    int dpi, paper, width, height, media_w, media_h, left, right, top, bottom;
    bool scale_page;
    int dst_x, dst_y, dst_w, dst_h, next_out;
    int src_w, src_h, bpp, next_y, lines;
    bool open, failed, have_prev;
    int repeat_count;
    size_t row_bytes;
    uint8_t *cur_row, *prev_row;
    uint8_t buf[4096];
    size_t used;
} ipp_pwg_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static int raw_write(ipp_pwg_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int chunk_flush(ipp_pwg_job_t *j)
{
    if (j->failed || j->used == 0)
        return j->failed ? -1 : 0;
    char hdr[24];
    int n = snprintf(hdr, sizeof(hdr), "%zx\r\n", j->used);
    if (n < 0 || (size_t)n >= sizeof(hdr) || raw_write(j, hdr, (size_t)n) ||
        raw_write(j, j->buf, j->used) || raw_write(j, "\r\n", 2))
        return -1;
    j->used = 0;
    return 0;
}

static int chunk_append(ipp_pwg_job_t *j, const void *data, size_t size)
{
    if (j->failed)
        return -1;
    const uint8_t *p = data;
    while (size) {
        if (j->used == sizeof(j->buf) && chunk_flush(j))
            return -1;
        size_t take = sizeof(j->buf) - j->used;
        if (take > size)
            take = size;
        memcpy(j->buf + j->used, p, take);
        j->used += take;
        p += take;
        size -= take;
    }
    return 0;
}

static int chunk_byte(ipp_pwg_job_t *j, uint8_t b)
{
    return chunk_append(j, &b, 1);
}

static int ipp_str_attr(ipp_pwg_job_t *j, uint8_t tag, const char *name, const char *val)
{
    uint16_t nl = (uint16_t)strlen(name), vl = (uint16_t)strlen(val);
    uint8_t b[2];
    if (chunk_byte(j, tag))
        return -1;
    put_be16(b, nl);
    if (chunk_append(j, b, 2) || chunk_append(j, name, nl))
        return -1;
    put_be16(b, vl);
    return chunk_append(j, b, 2) || chunk_append(j, val, vl) ? -1 : 0;
}

static bool px_eq(const uint8_t *a, const uint8_t *b, int bpp)
{
    return bpp == 1 ? a[0] == b[0] : (a[0] == b[0] && a[1] == b[1] && a[2] == b[2]);
}

static bool px_white(const uint8_t *a, int bpp)
{
    return bpp == 1 ? a[0] == 0xff : (a[0] == 0xff && a[1] == 0xff && a[2] == 0xff);
}

static int encode_pwg_row(ipp_pwg_job_t *j, const uint8_t *row, int repeat)
{
    const int bpp = j->bpp;
    if (chunk_byte(j, (uint8_t)repeat))
        return -1;
    // Scan right-to-left once so trailing-white detection inside the row loop stays O(W).
    int nonwhite_end = j->width;
    while (nonwhite_end > 0 && px_white(row + (size_t)(nonwhite_end - 1) * (size_t)bpp, bpp))
        nonwhite_end--;
    for (int x = 0; x < j->width;) {
        if (x >= nonwhite_end)
            return chunk_byte(j, 128);
        int max_run = j->width - x;
        if (max_run > 128)
            max_run = 128;
        int run = 1;
        while (run < max_run && px_eq(row + (size_t)x * (size_t)bpp,
                                      row + (size_t)(x + run) * (size_t)bpp, bpp))
            run++;
        if (run >= 2) {
            if (chunk_byte(j, (uint8_t)(run - 1)) ||
                chunk_append(j, row + (size_t)x * (size_t)bpp, (size_t)bpp))
                return -1;
            x += run;
            continue;
        }
        int lit = 1;
        while (lit < max_run) {
            int nx = x + lit;
            if (nx >= nonwhite_end)
                break;
            if (nx + 1 < j->width && px_eq(row + (size_t)nx * (size_t)bpp,
                                           row + (size_t)(nx + 1) * (size_t)bpp, bpp))
                break;
            lit++;
        }
        if (lit == 1) {
            if (chunk_byte(j, 0) || chunk_append(j, row + (size_t)x * (size_t)bpp, (size_t)bpp))
                return -1;
        } else {
            if (chunk_byte(j, (uint8_t)(257 - lit)) ||
                chunk_append(j, row + (size_t)x * (size_t)bpp, (size_t)lit * (size_t)bpp))
                return -1;
        }
        x += lit;
    }
    return 0;
}

static int submit_row(ipp_pwg_job_t *j)
{
    if (j->have_prev && j->repeat_count < 255 &&
        memcmp(j->cur_row, j->prev_row, j->row_bytes) == 0) {
        j->repeat_count++;
        return 0;
    }
    if (j->have_prev && encode_pwg_row(j, j->prev_row, j->repeat_count))
        return -1;
    uint8_t *tmp = j->prev_row;
    j->prev_row = j->cur_row;
    j->cur_row = tmp;
    j->have_prev = true;
    j->repeat_count = 0;
    return 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    ipp_pwg_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->media_w = dots(d->papers[paper].width, dpi);
    j->media_h = dots(d->papers[paper].height, dpi);
    if (d->usb_ipp) {
        // PWG Raster carries the printable rectangle; the printer adds its
        // own hardware margins. Scale the whole source page into that
        // rectangle (instead of cropping) so footers and both side borders
        // survive the DeskJet's 8.4/8.4/8.4/36 pt hardware margins.
        j->left = dots(d->margin_left, dpi);
        j->right = dots(d->margin_right, dpi);
        j->top = dots(d->margin_top, dpi);
        j->bottom = dots(d->margin_bottom, dpi);
        j->scale_page = true;
    }
    j->width = j->scale_page ? j->media_w : j->media_w - j->left - j->right;
    j->height = j->media_h - j->top - j->bottom;
    if (j->width < 1 || j->height < 1) {
        free(j);
        return NULL;
    }
    size_t max_row = (size_t)j->width * 3u;
    j->cur_row = malloc(max_row);
    j->prev_row = malloc(max_row);
    if (!j->cur_row || !j->prev_row) {
        free(j->cur_row);
        free(j->prev_row);
        free(j);
        return NULL;
    }

    static const char http_hdr[] =
        "POST /ipp/print HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Content-Type: application/ipp\r\n"
        "Transfer-Encoding: chunked\r\n"
        "Connection: close\r\n\r\n";
    static const uint8_t ipp_hdr[9] = {0x02, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x01};
    if (raw_write(j, http_hdr, sizeof(http_hdr) - 1) || chunk_append(j, ipp_hdr, sizeof(ipp_hdr)) ||
        ipp_str_attr(j, 0x47, "attributes-charset", "utf-8") ||
        ipp_str_attr(j, 0x48, "attributes-natural-language", "en") ||
        ipp_str_attr(j, 0x45, "printer-uri", "ipp://localhost/ipp/print") ||
        ipp_str_attr(j, 0x42, "requesting-user-name", "ESP32") ||
        ipp_str_attr(j, 0x42, "job-name", "ESP32 Print Bridge") ||
        ipp_str_attr(j, 0x49, "document-format", "image/pwg-raster") ||
        chunk_byte(j, 0x02) ||
        ipp_str_attr(j, 0x44, "media", d->papers[paper].pwg) ||
        ((j->io.sides == 1 || j->io.sides == 2) &&
         ipp_str_attr(j, 0x44, "sides", j->io.sides == 1 ? "two-sided-long-edge" : "two-sided-short-edge")) ||
        chunk_byte(j, 0x03) || chunk_append(j, "RaS2", 4)) {
        free(j->cur_row);
        free(j->prev_row);
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    ipp_pwg_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    uint8_t *hdr = calloc(1, PWG_HEADER_SIZE);
    if (!hdr) {
        j->failed = true;
        return -1;
    }
    memcpy(hdr, "PwgRaster", 9);
    put_be32(hdr + 272, j->io.sides ? 1u : 0u);
    put_be32(hdr + 276, (uint32_t)j->dpi);
    put_be32(hdr + 280, (uint32_t)j->dpi);
    put_be32(hdr + 340, 1);
    put_be32(hdr + 352, (uint32_t)paper_points[j->paper][0]);
    put_be32(hdr + 356, (uint32_t)paper_points[j->paper][1]);
    put_be32(hdr + 368, j->io.sides == 2 ? 1u : 0u);
    put_be32(hdr + 372, (uint32_t)j->width);
    put_be32(hdr + 376, (uint32_t)j->height);
    put_be32(hdr + 384, 8);
    put_be32(hdr + 388, (uint32_t)(bpp * 8));
    put_be32(hdr + 392, (uint32_t)(j->width * bpp));
    put_be32(hdr + 396, 0);
    put_be32(hdr + 400, bpp == 3 ? 19u : 18u);
    put_be32(hdr + 420, (uint32_t)bpp);
    put_be32(hdr + 428, 1);
    put_be32(hdr + 432, 1);
    put_be32(hdr + 444, (uint32_t)j->width);
    put_be32(hdr + 448, (uint32_t)j->height);
    put_be32(hdr + 452, 0x00ffffffu);
    put_be32(hdr + 456, 4);
    int rc = chunk_append(j, hdr, PWG_HEADER_SIZE);
    free(hdr);
    if (rc)
        return -1;

    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    if (j->scale_page) {
        int fit_w = j->width, fit_h = j->height;
        int sw = src_w, sh = src_h;
        if ((long long)fit_w * sh <= (long long)fit_h * sw) {
            j->dst_w = fit_w;
            j->dst_h = (int)((long long)sh * fit_w / sw);
        } else {
            j->dst_h = fit_h;
            j->dst_w = (int)((long long)sw * fit_h / sh);
        }
        if (j->dst_w < 1) j->dst_w = 1;
        if (j->dst_h < 1) j->dst_h = 1;
        // The DeskJet maps raster x=0 to its left hardware edge offset
        // (about 8.4 pt to the left of the paper origin in our tests).
        // Centre in the full page, then add the left hardware margin back.
        j->dst_x = (j->width - j->dst_w) / 2 + j->left + dots(364, j->dpi);
        // Up to ~1.4 mm of the trailing white page margin may fall outside
        // the raster; the printed border itself still fits at 300/600 dpi.
        if (j->dst_x + j->dst_w > j->width + dots(140, j->dpi))
            j->dst_x = j->width - j->dst_w + dots(140, j->dpi);
        if (j->dst_x < 0)
            j->dst_x = 0;
        j->dst_y = (j->height - j->dst_h) / 2;
    } else {
        j->dst_x = j->dst_y = 0;
        j->dst_w = j->width;
        j->dst_h = j->height;
    }
    j->next_out = j->dst_y;
    j->row_bytes = (size_t)j->width * (size_t)bpp;
    j->next_y = j->lines = 0;
    j->have_prev = false;
    j->repeat_count = 0;
    if (j->scale_page && j->dst_y > 0) {
        memset(j->cur_row, 0xff, j->row_bytes);
        while (j->lines < j->dst_y) {
            j->lines++;
            if (submit_row(j))
                return -1;
        }
    }
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    ipp_pwg_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (j->scale_page) {
        while (j->next_out < j->dst_y + j->dst_h) {
            int yout = j->next_out;
            int sy = (int)((long long)(yout - j->dst_y) * j->src_h / j->dst_h);
            if (sy > y) break;
            memset(j->cur_row, 0xff, j->row_bytes);
            if (px) {
                // dst_x is deliberately allowed to overhang by up to
                // dots(140,dpi) (17 px at 300 dpi; the full A4 case is
                // 12 px), so clip the copy. cur_row is allocated width*3
                // bytes: the old bpp=1 copy wrote 12 bytes past the logical
                // row_bytes but stayed in the allocation; bpp=3 wrote up to
                // 36 bytes (51 at the guard limit) past the allocation and
                // corrupted the heap.
                int max_x = j->width - j->dst_x;
                if (max_x > j->dst_w) max_x = j->dst_w;
                for (int x = 0; x < max_x; x++) {
                    int sx = (int)((long long)x * j->src_w / j->dst_w);
                    memcpy(j->cur_row + (size_t)(j->dst_x + x) * (size_t)j->bpp,
                           px + (size_t)sx * (size_t)j->bpp, (size_t)j->bpp);
                }
            }
            j->lines++;
            j->next_out++;
            if (submit_row(j)) return -1;
        }
        return 0;
    }
    if (y < j->top || y >= j->top + j->height)
        return 0;
    memset(j->cur_row, 0xff, j->row_bytes);
    if (px) {
        int src_x = (j->src_w >= j->media_w - 2) ? j->left : 0;
        int src_w = j->src_w - src_x;
        int copy_w = src_w < j->width ? src_w : j->width;
        if (copy_w > 0)
            memcpy(j->cur_row, px + (size_t)src_x * (size_t)j->bpp, (size_t)copy_w * (size_t)j->bpp);
    }
    j->lines++;
    return submit_row(j);
}

static int page_end(void *job)
{
    ipp_pwg_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    while (j->lines < (j->scale_page ? j->dst_y + j->dst_h : j->height)) {
        memset(j->cur_row, 0xff, j->row_bytes);
        j->lines++;
        if (submit_row(j))
            return -1;
    }
    if (j->have_prev) {
        j->have_prev = false;
        if (encode_pwg_row(j, j->prev_row, j->repeat_count))
            return -1;
    }
    j->open = false;
    return 0;
}

static int job_end(void *job)
{
    ipp_pwg_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed) {
        if (chunk_flush(j) || raw_write(j, "0\r\n\r\n", 5) || (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    free(j->cur_row);
    free(j->prev_row);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = dots(d->papers[0].width, dpi), h = dots(d->papers[0].height, dpi);
    uint8_t *row = malloc((size_t)w * 3u);
    if (!row)
        return -1;
    void *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = page_begin(j, w, h, 3);
    for (int y = 0; y < h && !rc; ++y) {
        const uint8_t *px = NULL;
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 255, (size_t)w * 3u);
            for (int x = w / 8; x < w - w / 8; ++x) {
                uint8_t r = 255, g = 255, b = 255;
                if (y < h / 4 + dpi / 16 || y >= 3 * h / 4 - dpi / 16 || x < w / 8 + dpi / 16 ||
                    x >= w - w / 8 - dpi / 16) {
                    r = g = b = 0;
                } else if (y > h / 2 && y < h / 2 + dpi / 3) {
                    r = (uint8_t)((x - w / 8) * 255 / (w - 2 * (w / 8)));
                    g = 48;
                    b = (uint8_t)(255 - r);
                }
                row[x * 3 + 0] = r;
                row[x * 3 + 1] = g;
                row[x * 3 + 2] = b;
            }
            px = row;
        }
        rc = page_line(j, y, px);
        if (io->progress && y % 64 == 0)
            io->progress(io->ctx, y, h);
    }
    if (!rc)
        rc = page_end(j);
    free(row);
    int end = job_end(j);
    return rc || end ? -1 : 0;
}

const printer_driver_t generic_ipp_pwg_driver = {
    .id = "generic-ipp-pwg",
    .make_model = "Generic IPP / PWG Raster Printer",
    .usb_mfg = "Generic",
    .usb_mdl = "IPP PWG Raster",
    .duplex = DUPLEX_NORMAL,
    .color = true,
    .scanner = false,
    .resolutions = {150, 300, 600},
    .nresolutions = 3,
    .papers = papers,
    .npapers = 2,
    .margin_left = MARGIN_HMM,
    .margin_right = MARGIN_HMM,
    .margin_top = MARGIN_HMM,
    .margin_bottom = MARGIN_HMM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};

// HP DeskJet 2700 (03f0:1853) exposes IPP/PWG over HTTP on its vendor bulk
// interface, while usblp owns the separate 07/01/02 printer interface. The
// same IPP/PWG encoder is used; pb_main routes io through pb_usb_ipp when
// usb_ipp is set.
const printer_driver_t hp_deskjet_2700_driver = {
    .id = "hp-deskjet-2700",
    .make_model = "HP DeskJet 2700 series",
    .usb_mfg = "HP",
    .usb_mdl = "DeskJet 2700 series",
    .usb_vid = 0x03f0,
    .usb_pid = 0x1853,
    // Colour is back on: the 300 dpi colour crash was a row-buffer overhang
    // in page_line (fixed in 8.65), not a colour-memory limitation.
    .color = true,
    .scanner = true,
    .usb_ipp = true,
    // 600 dpi is temporarily not advertised: its colour jobs died before
    // the real cause was found (a streaming row-buffer overhang, fixed in
    // 8.65, not a full-page allocation). Re-test/re-enable 600 dpi later.
    // 300 dpi colour is verified after the 8.65 fix.
    .resolutions = {150, 300},
    .nresolutions = 2,
    .papers = papers,
    .npapers = 2,
    .margin_left = 296,
    .margin_right = 296,
    .margin_top = 296,
    .margin_bottom = 1270,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
