// Generic PCL monochrome laser driver for Gutenprint's LaserJet II/III/4-6
// capability classes. PCL2 has no TIFF compression or blank-line removal;
// PCL3 and the model-6 class support both. PCL2/PCL3 end raster graphics with
// ESC*rB, while the model-6 class uses ESC*rC.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ROW_BYTES 640
#define MARGIN_PT 12
#define MARGIN_HMM 423
#define UEL "\033%-12345X"

extern const printer_driver_t generic_pcl2_driver, generic_pcl3_driver, generic_pcl6_driver;

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const int pcl_paper_codes[] = {26, 2};

typedef struct {
    printer_io_t io;
    int dpi, paper, margin, width, height, stride;
    int src_w, src_h, bpp, next_y, blank_run;
    bool open, failed, tiff, blankline, new_erg;
    uint8_t row[MAX_ROW_BYTES];
    uint8_t comp[MAX_ROW_BYTES * 4 / 3 + 64];
    uint8_t buf[4096];
    size_t used;
} pcl_legacy_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static int flush(pcl_legacy_job_t *j)
{
    if (!j->failed && j->used && j->io.write(j->io.ctx, j->buf, j->used) < 0)
        j->failed = true;
    j->used = 0;
    return j->failed ? -1 : 0;
}

static int append(pcl_legacy_job_t *j, const void *data, size_t size)
{
    if (j->failed)
        return -1;
    const uint8_t *p = data;
    while (size) {
        if (j->used == sizeof(j->buf) && flush(j))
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

static int text(pcl_legacy_job_t *j, const char *s)
{
    return append(j, s, strlen(s));
}

static unsigned repeat(const uint8_t *p, unsigned n)
{
    unsigned end = n < 128 ? n : 128;
    unsigned k = 1;
    while (k < end && p[k] == p[0])
        k++;
    return k;
}

static size_t packbits_row(const uint8_t *src, unsigned n, uint8_t *dst)
{
    size_t len = 0;
    for (unsigned x = 0; x < n;) {
        unsigned r = repeat(src + x, n - x);
        if (r > 1) {
            dst[len++] = (uint8_t)(257 - r);
            dst[len++] = src[x];
            x += r;
        } else {
            unsigned start = x++;
            while (x < n && x - start < 128 && repeat(src + x, n - x) == 1)
                x++;
            dst[len++] = (uint8_t)(x - start - 1);
            memcpy(dst + len, src + start, x - start);
            len += x - start;
        }
    }
    return len;
}

static int emit_row(pcl_legacy_job_t *j)
{
    size_t len = j->tiff ? packbits_row(j->row, (unsigned)j->stride, j->comp) : (size_t)j->stride;
    if (len > sizeof(j->comp))
        return -1;
    const uint8_t *data = j->tiff ? j->comp : j->row;
    char xfer[24];
    int n = snprintf(xfer, sizeof(xfer), "\033*b%uW", (unsigned)len);
    if (n < 0 || (size_t)n >= sizeof(xfer) || append(j, xfer, (size_t)n) || append(j, data, len))
        return -1;
    return 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    pcl_legacy_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->tiff = d == &generic_pcl3_driver || d == &generic_pcl6_driver;
    j->blankline = j->tiff;
    j->new_erg = d == &generic_pcl6_driver;
    j->margin = MARGIN_PT * dpi / 72;
    j->width = dots(d->papers[paper].width, dpi) - 2 * j->margin;
    j->height = dots(d->papers[paper].height, dpi) - 2 * j->margin;
    j->stride = (j->width + 7) / 8;
    int page_lines = (d->papers[paper].height * 72) / (2540 * 12);
    char hdr[320];
    int n = snprintf(hdr, sizeof(hdr),
                     "%s@PJL JOB NAME=\"ESP32 Print Bridge\"\r\n"
                     "@PJL ENTER LANGUAGE = PCL\r\n"
                     "\033E\033&l6D\033&k12H\033&l0O\033&l%dA\033&l%dP\033&l0L\033&l0E",
                     UEL, pcl_paper_codes[paper], page_lines);
    if (j->height < 1 || j->stride < 1 || j->stride > MAX_ROW_BYTES || n < 0 || (size_t)n >= sizeof(hdr) ||
        append(j, hdr, (size_t)n)) {
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    pcl_legacy_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    int left = (j->margin * 720) / j->dpi;
    int top = left;
    char cmd[160];
    int n = snprintf(cmd, sizeof(cmd),
                     "\033*t%dR\033*b%dM\033&a%dH\033&a%dV\033*r%dS\033*r%dT\033*r1A",
                     j->dpi, j->tiff ? 2 : 0, left, top, j->width, j->height);
    if (n < 0 || (size_t)n >= sizeof(cmd) || append(j, cmd, (size_t)n))
        return -1;
    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->blank_run = 0;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    static const uint8_t screen[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    pcl_legacy_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y < j->margin || y - j->margin >= j->height)
        return 0;
    memset(j->row, 0, (size_t)j->stride);
    bool has_ink = false;
    if (px) {
        for (int x = 0, sx = j->margin; x < j->width && sx < j->src_w; ++x, ++sx) {
            const uint8_t *p = px + sx * j->bpp;
            unsigned gray = j->bpp == 1 ? p[0] : (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8;
            if (gray < 8u + 16u * screen[y & 3][sx & 3]) {
                j->row[x / 8] |= (uint8_t)(0x80u >> (x & 7));
                has_ink = true;
            }
        }
    }
    if (!has_ink && j->blankline) {
        j->blank_run++;
        return 0;
    }
    if (j->blank_run > 0) {
        char ymove[24];
        int yn = snprintf(ymove, sizeof(ymove), "\033*b%dY", j->blank_run);
        if (yn < 0 || (size_t)yn >= sizeof(ymove) || append(j, ymove, (size_t)yn))
            return -1;
        j->blank_run = 0;
    }
    return emit_row(j);
}

static int page_end(void *job)
{
    pcl_legacy_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    j->open = false;
    return text(j, j->new_erg ? "\033*rC\033&l0H" : "\033*rB\033&l0H");
}

static int job_end(void *job)
{
    pcl_legacy_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed) {
        if (text(j, "\033E" UEL "@PJL EOJ NAME=\"ESP32 Print Bridge\"\r\n" UEL) || flush(j) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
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
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 255, (size_t)w);
            for (int x = w / 8; x < w - w / 8; ++x) {
                if (y < h / 4 + dpi / 16 || y >= 3 * h / 4 - dpi / 16 || x < w / 8 + dpi / 16 ||
                    x >= w - w / 8 - dpi / 16)
                    row[x] = 0;
                else if (y > h / 2 && y < h / 2 + dpi / 2)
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

const printer_driver_t generic_pcl2_driver = {
    .id = "generic-pcl2",
    .make_model = "Generic PCL2 Laser",
    .usb_mfg = "Generic",
    .usb_mdl = "PCL2 Laser",
    .color = false,
    .scanner = false,
    .resolutions = {300},
    .nresolutions = 1,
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

const printer_driver_t generic_pcl3_driver = {
    .id = "generic-pcl3",
    .make_model = "Generic PCL3 Laser",
    .usb_mfg = "Generic",
    .usb_mdl = "PCL3 Laser",
    .color = false,
    .scanner = false,
    .resolutions = {300},
    .nresolutions = 1,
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

// Gutenprint model="6" (LaserJet 4/5/6 class) monochrome path: PCL with
// TIFF/PackBits and blank-line removal, but old ESC&a positioning and
// new-style ESC*rC raster termination. This is deliberately separate from
// generic-pcl5e, which uses PCL5e positioning commands.
const printer_driver_t generic_pcl6_driver = {
    .id = "generic-pcl6",
    .make_model = "Generic PCL6-class Laser (legacy)",
    .usb_mfg = "Generic",
    .usb_mdl = "PCL6 Legacy Laser",
    .color = false,
    .scanner = false,
    .resolutions = {300, 600},
    .nresolutions = 2,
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
