// Generic ESC/POS thermal receipt printer drivers (80mm = 576 dots, 58mm = 384 dots).
// Emits ESC @ + GS v 0 raster bands (1 = black, 0 = white) with trailing blank trim
// + ESC d 4 + GS V 66 0; bounded RAM (< 3 KB).
#include "printer_driver.h"

#include <stdlib.h>
#include <string.h>

#define BAND_ROWS 24
#define MAX_STRIDE 72

static const printer_paper_t paper_80[] = {
    {"80mm", "om_receipt-80_80x200mm", 8000, 20000},
};
static const printer_paper_t paper_58[] = {
    {"58mm", "om_receipt-58_58x200mm", 5800, 20000},
};

typedef struct {
    printer_io_t io;
    int dpi, width_dots, stride, margin_x, margin_y, max_h;
    int src_w, src_h, bpp, next_y;
    int band_rows, pending_blank;
    bool open, failed;
    uint8_t band[BAND_ROWS * MAX_STRIDE];
} escpos_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static int send(escpos_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int emit_raster_band(escpos_job_t *j, const uint8_t *rows_data, int nrows)
{
    if (nrows <= 0)
        return 0;
    uint8_t hdr[8] = {
        0x1d, 0x76, 0x30, 0x00,
        (uint8_t)(j->stride & 0xff), (uint8_t)(j->stride >> 8),
        (uint8_t)(nrows & 0xff), (uint8_t)(nrows >> 8),
    };
    return send(j, hdr, sizeof(hdr)) || send(j, rows_data, (size_t)nrows * (size_t)j->stride) ? -1 : 0;
}

static int flush_band(escpos_job_t *j)
{
    if (!j->band_rows)
        return 0;
    int rc = emit_raster_band(j, j->band, j->band_rows);
    j->band_rows = 0;
    return rc;
}

static int flush_pending_blanks(escpos_job_t *j)
{
    if (!j->pending_blank)
        return 0;
    uint8_t white[BAND_ROWS * MAX_STRIDE];
    memset(white, 0, sizeof(white));
    while (j->pending_blank > 0) {
        int chunk = j->pending_blank > BAND_ROWS ? BAND_ROWS : j->pending_blank;
        if (emit_raster_band(j, white, chunk))
            return -1;
        j->pending_blank -= chunk;
    }
    return 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    escpos_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->width_dots = d->papers[0].width >= 7000 ? 576 : 384;
    j->stride = j->width_dots / 8;
    j->margin_x = dots(d->margin_left, dpi);
    j->margin_y = dots(d->margin_top, dpi);
    j->max_h = dots(d->papers[paper].height - d->margin_top - d->margin_bottom, dpi);
    static const uint8_t esc_init[2] = {0x1b, 0x40}; // ESC @
    if (j->stride > MAX_STRIDE || j->max_h < 1 || send(j, esc_init, sizeof(esc_init))) {
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    escpos_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->band_rows = 0;
    j->pending_blank = 0;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    static const uint8_t screen[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    escpos_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    int dy = y - j->margin_y;
    if (dy < 0 || dy >= j->max_h)
        return 0;

    uint8_t row[MAX_STRIDE];
    memset(row, 0, (size_t)j->stride);
    bool has_ink = false;
    int sx_off = j->src_w > j->width_dots ? j->margin_x : 0;
    if (px && j->src_w > sx_off) {
        int copy_w = j->src_w - sx_off;
        if (copy_w > j->width_dots)
            copy_w = j->width_dots;
        for (int x = 0; x < copy_w; ++x) {
            int sx = sx_off + x;
            const uint8_t *p = px + (size_t)sx * (size_t)j->bpp;
            unsigned gray = j->bpp == 1 ? p[0] : (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8;
            if (gray < 8u + 16u * screen[y & 3][sx & 3]) {
                row[x / 8] |= (uint8_t)(0x80u >> (x & 7));
                has_ink = true;
            }
        }
    }
    if (!has_ink) {
        if (flush_band(j))
            return -1;
        j->pending_blank++;
        return 0;
    }
    if (flush_pending_blanks(j))
        return -1;
    memcpy(j->band + (size_t)j->band_rows * (size_t)j->stride, row, (size_t)j->stride);
    j->band_rows++;
    if (j->band_rows == BAND_ROWS)
        return flush_band(j);
    return 0;
}

static int page_end(void *job)
{
    escpos_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    if (flush_band(j))
        return -1;
    // Discard trailing blank rows instead of feeding blank paper.
    j->pending_blank = 0;
    j->open = false;
    static const uint8_t feed_cut[] = {0x1b, 0x64, 0x04, 0x1d, 0x56, 0x42, 0x00}; // ESC d 4 + GS V 66 0
    return send(j, feed_cut, sizeof(feed_cut));
}

static int job_end(void *job)
{
    escpos_job_t *j = job;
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
    int w = dots(d->papers[0].width, dpi);
    int h = dots(6000, dpi); // 60 mm test slip
    uint8_t *row = malloc((size_t)w);
    if (!row)
        return -1;
    void *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = page_begin(j, w, h, 1);
    int my = dots(d->margin_top, dpi);
    int mx = dots(d->margin_left, dpi);
    int pw = d->papers[0].width >= 7000 ? 576 : 384;
    if (mx + pw > w)
        pw = w - mx;
    for (int y = 0; y < h && !rc; ++y) {
        const uint8_t *px = NULL;
        if (y >= my + 16 && y < h - 24) {
            memset(row, 255, (size_t)w);
            int y1 = h - 24;
            for (int x = mx; x < mx + pw; ++x) {
                if (y < my + 24 || y >= y1 - 8 || x < mx + 8 || x >= mx + pw - 8)
                    row[x] = 0;
                else if (y > (my + y1) / 2 - 20 && y < (my + y1) / 2 + 20)
                    row[x] = (uint8_t)((x - mx) * 255 / pw);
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

const printer_driver_t thermal_escpos_80_driver = {
    .id = "thermal-escpos-80",
    .make_model = "Generic ESC/POS 80mm Receipt",
    .usb_mfg = "Jiabo",
    .usb_mdl = "GP-L80180I",
    .usb_vid = 0x8866, .usb_pid = 0x0100,  // Jiabo GP-L80180I (ESC/POS 80mm)
    .color = false,
    .scanner = false,
    .resolutions = {200, 203},
    .nresolutions = 2,
    .papers = paper_80,
    .npapers = 1,
    .margin_left = 400,
    .margin_right = 400,
    .margin_top = 200,
    .margin_bottom = 200,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};

const printer_driver_t thermal_escpos_58_driver = {
    .id = "thermal-escpos-58",
    .make_model = "Generic ESC/POS 58mm Receipt",
    .usb_mfg = "Generic",
    .usb_mdl = "ESC/POS 58mm",
    .color = false,
    .scanner = false,
    .resolutions = {200, 203},
    .nresolutions = 2,
    .papers = paper_58,
    .npapers = 1,
    .margin_left = 500,
    .margin_right = 500,
    .margin_top = 200,
    .margin_bottom = 200,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
