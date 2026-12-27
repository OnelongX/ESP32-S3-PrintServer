// Generic TSPL / TSPL2 thermal label printer driver (4x6, 100x150, 76x130, 50x30mm).
// Emits SIZE / GAP / DIRECTION 1 / CLS + banded BITMAP (0 = black, 1 = white) + PRINT 1,1.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BAND_ROWS 32
#define MAX_STRIDE 152 // 100 mm at 300 dpi plus byte alignment

static const printer_paper_t papers[] = {
    {"4x6", "na_index-4x6_4x6in", 10160, 15240},
    {"100x150", "om_label-100x150_100x150mm", 10000, 15000},
    {"76x130", "om_label-76x130_76x130mm", 7600, 13000},
    {"50x30", "om_label-50x30_50x30mm", 5000, 3000},
};

typedef struct {
    printer_io_t io;
    int dpi, width_mm, height_mm, margin_x, margin_y, width, height, stride;
    int src_w, src_h, bpp, next_y;
    int band_y0, band_rows;
    bool open, failed, band_has_ink;
    uint8_t band[BAND_ROWS * MAX_STRIDE];
} tspl_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static int send(tspl_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int text(tspl_job_t *j, const char *s)
{
    return send(j, s, strlen(s));
}

static int flush_band(tspl_job_t *j)
{
    if (!j->band_rows)
        return 0;
    int rc = 0;
    if (j->band_has_ink) {
        char cmd[64];
        int n = snprintf(cmd, sizeof(cmd), "BITMAP 0,%d,%d,%d,0,", j->band_y0, j->stride, j->band_rows);
        if (n < 0 || (size_t)n >= sizeof(cmd) || send(j, cmd, (size_t)n) ||
            send(j, j->band, (size_t)j->band_rows * (size_t)j->stride) || text(j, "\r\n"))
            rc = -1;
    }
    j->band_rows = 0;
    j->band_has_ink = false;
    return rc;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    tspl_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->width_mm = (d->papers[paper].width + 50) / 100;
    j->height_mm = (d->papers[paper].height + 50) / 100;
    j->margin_x = dots(d->margin_left, dpi);
    j->margin_y = dots(d->margin_top, dpi);
    j->width = dots(d->papers[paper].width, dpi) - 2 * j->margin_x;
    j->height = dots(d->papers[paper].height, dpi) - 2 * j->margin_y;
    j->stride = (j->width + 7) / 8;
    if (j->width < 1 || j->height < 1 || j->stride < 1 || j->stride > MAX_STRIDE) {
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    tspl_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    char hdr[96];
    int n = snprintf(hdr, sizeof(hdr), "SIZE %d mm, %d mm\r\nGAP 2 mm, 0 mm\r\nDIRECTION 1\r\nCLS\r\n",
                     j->width_mm, j->height_mm);
    if (n < 0 || (size_t)n >= sizeof(hdr) || send(j, hdr, (size_t)n))
        return -1;
    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->band_y0 = 0;
    j->band_rows = 0;
    j->band_has_ink = false;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    static const uint8_t screen[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    tspl_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    int dy = y - j->margin_y;
    if (dy < 0 || dy >= j->height)
        return 0;

    if (j->band_rows == 0)
        j->band_y0 = dy;

    // TSPL BITMAP polarity: 1 = white (unprinted), 0 = black (printed).
    // Initializing to 0xff ensures unused trailing bits are white (1).
    uint8_t *dst = j->band + (size_t)j->band_rows * (size_t)j->stride;
    memset(dst, 0xff, (size_t)j->stride);
    if (px && j->src_w > j->margin_x) {
        int copy_w = j->src_w - j->margin_x;
        if (copy_w > j->width)
            copy_w = j->width;
        for (int x = 0; x < copy_w; ++x) {
            int sx = j->margin_x + x;
            const uint8_t *p = px + (size_t)sx * (size_t)j->bpp;
            unsigned gray = j->bpp == 1 ? p[0] : (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8;
            if (gray < 8u + 16u * screen[y & 3][sx & 3]) {
                dst[x / 8] &= (uint8_t)~(0x80u >> (x & 7));
                j->band_has_ink = true;
            }
        }
    }
    j->band_rows++;
    if (j->band_rows == BAND_ROWS)
        return flush_band(j);
    return 0;
}

static int page_end(void *job)
{
    tspl_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    if (flush_band(j))
        return -1;
    j->open = false;
    return text(j, "PRINT 1,1\r\n");
}

static int job_end(void *job)
{
    tspl_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed && j->io.sync && j->io.sync(j->io.ctx, NULL) < 0)
        j->failed = true;
    int rc = j->failed ? -1 : 0;
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = dots(d->papers[0].width, dpi), h = dots(d->papers[0].height, dpi);
    uint8_t *row = malloc((size_t)w);
    if (!row)
        return -1;
    void *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = page_begin(j, w, h, 1);
    for (int y = 0; y < h && !rc; ++y) {
        const uint8_t *px = NULL;
        if (y >= h / 6 && y < 5 * h / 6) {
            memset(row, 255, (size_t)w);
            for (int x = w / 8; x < w - w / 8; ++x) {
                if (y < h / 6 + 10 || y >= 5 * h / 6 - 10 || x < w / 8 + 10 || x >= w - w / 8 - 10)
                    row[x] = 0;
                else if (y > h / 2 - 40 && y < h / 2 + 40)
                    row[x] = (uint8_t)((x - w / 8) * 255 / (w - 2 * (w / 8)));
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

// AiYinEx Linux 3.3.6.628, T300.ppd: TSPL, 300 dpi, default 100 x 150 mm.
const printer_driver_t aiyin_t300_driver = {
    .id = "aiyin-t300",
    .make_model = "AiYin T300 (TSPL 300 dpi)",
    .usb_mfg = "AiYin", .usb_mdl = "T300",
    .resolutions = {300}, .nresolutions = 1,
    .papers = &papers[1], .npapers = 1,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line,
    .page_end = page_end, .job_end = job_end, .test_page = test_page,
};

const printer_driver_t thermal_tspl_driver = {
    .id = "thermal-tspl",
    .make_model = "Generic TSPL Label Printer",
    .usb_mfg = "Generic",
    .usb_mdl = "TSPL Label",
    .color = false,
    .scanner = false,
    .resolutions = {200, 203},
    .nresolutions = 2,
    .papers = papers,
    .npapers = 4,
    .margin_left = 200,
    .margin_right = 200,
    .margin_top = 200,
    .margin_bottom = 200,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
