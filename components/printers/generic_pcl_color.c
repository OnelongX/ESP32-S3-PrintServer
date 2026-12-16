// Generic PCL color laser driver (RGB raster, PCL color-laser init sequence).
// This follows Gutenprint's PCL_COLOR_RGB model 50001/50002 path: ESC&a
// positioning, TIFF/PackBits row compression, blank-line removal and the
// color-laser palette initialization. It accepts 8-bit RGB raster rows.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARGIN_PT 12
#define MARGIN_HMM 423
#define UEL "\033%-12345X"

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const int pcl_paper_codes[] = {26, 2};

static const char color_init[] =
    "\033*v6W\x00\x03\x08\x08\x08\x08"
    "\033*t3J"
    "\033*o3W\x06\x04\x06"
    "\033*v255A\033*v255B\033*v255C\033*v0I"
    "\033*v255A\033*v0B\033*v0C\033*v6I"
    "\033*v0A\033*v255B\033*v0C\033*v5I"
    "\033*v0A\033*v0B\033*v255C\033*v4I"
    "\033*v255A\033*v255B\033*v0C\033*v3I"
    "\033*v255A\033*v0B\033*v255C\033*v2I"
    "\033*v0A\033*v255B\033*v255C\033*v1I"
    "\033*v0A\033*v0B\033*v0C\033*v7I"
    "\033*v7S";

typedef struct {
    printer_io_t io;
    int dpi, paper, margin, width, height, row_bytes;
    int src_w, src_h, bpp, next_y, blank_run;
    bool open, failed;
    uint8_t *row, *comp;
    int comp_cap;
    uint8_t buf[4096];
    size_t used;
} pcl_color_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static int flush(pcl_color_job_t *j)
{
    if (!j->failed && j->used && j->io.write(j->io.ctx, j->buf, j->used) < 0)
        j->failed = true;
    j->used = 0;
    return j->failed ? -1 : 0;
}

static int append(pcl_color_job_t *j, const void *data, size_t size)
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

static int text(pcl_color_job_t *j, const char *s)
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

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    pcl_color_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->margin = MARGIN_PT * dpi / 72;
    j->width = dots(d->papers[paper].width, dpi) - 2 * j->margin;
    j->height = dots(d->papers[paper].height, dpi) - 2 * j->margin;
    j->row_bytes = j->width * 3;
    j->comp_cap = j->row_bytes * 4 / 3 + 256;
    if (j->height < 1 || j->width < 1 || j->row_bytes > 65000) {
        free(j);
        return NULL;
    }
    j->row = malloc((size_t)j->row_bytes);
    j->comp = malloc((size_t)j->comp_cap);
    if (!j->row || !j->comp) {
        free(j->row);
        free(j->comp);
        free(j);
        return NULL;
    }
    int page_lines = (d->papers[paper].height * 72) / (2540 * 12);
    char hdr[320];
    int n = snprintf(hdr, sizeof(hdr),
                     "%s@PJL JOB NAME=\"ESP32 Print Bridge\"\r\n"
                     "@PJL ENTER LANGUAGE = PCL\r\n"
                     "\033E\033&l6D\033&k12H\033&l0O\033&l%dA\033&l%dP\033&l0L\033&l0E\033&l0M",
                     UEL, pcl_paper_codes[paper], page_lines);
    if (n < 0 || (size_t)n >= sizeof(hdr) || append(j, hdr, (size_t)n)) {
        free(j->row);
        free(j->comp);
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    pcl_color_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    int left = (j->margin * 720) / j->dpi;
    char cmd[192];
    int n = snprintf(cmd, sizeof(cmd),
                     "\033*t%dR\033*b2M\033&a%dH\033&a%dV\033*r%dS\033*r%dT",
                     j->dpi, left, left, j->width, j->height);
    if (n < 0 || (size_t)n >= sizeof(cmd) || append(j, cmd, (size_t)n) ||
        append(j, color_init, sizeof(color_init) - 1) || text(j, "\033*r1A"))
        return -1;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->blank_run = 0;
    j->open = true;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    pcl_color_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y < j->margin || y - j->margin >= j->height)
        return 0;
    memset(j->row, 0xFF, (size_t)j->row_bytes);
    bool has_ink = false;
    if (px) {
        int copy_w = j->src_w - j->margin;
        if (copy_w > j->width)
            copy_w = j->width;
        if (copy_w > 0) {
            const uint8_t *src = px + (size_t)j->margin * (size_t)j->bpp;
            if (j->bpp == 3) {
                memcpy(j->row, src, (size_t)copy_w * 3);
                for (int i = 0; i < copy_w * 3; ++i)
                    if (j->row[i] != 0xFF) {
                        has_ink = true;
                        break;
                    }
            } else {
                for (int x = 0; x < copy_w; ++x) {
                    j->row[x * 3] = j->row[x * 3 + 1] = j->row[x * 3 + 2] = src[x];
                    if (src[x] != 0xFF)
                        has_ink = true;
                }
            }
        }
    }
    if (!has_ink) {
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
    size_t clen = packbits_row(j->row, (unsigned)j->row_bytes, j->comp);
    if (clen > (size_t)j->comp_cap)
        return -1;
    char xfer[24];
    int xn = snprintf(xfer, sizeof(xfer), "\033*b%uW", (unsigned)clen);
    if (xn < 0 || (size_t)xn >= sizeof(xfer) || append(j, xfer, (size_t)xn) || append(j, j->comp, clen))
        return -1;
    return 0;
}

static int page_end(void *job)
{
    pcl_color_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    j->open = false;
    return text(j, "\033*rC\033&l0H");
}

static int job_end(void *job)
{
    pcl_color_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed) {
        if (text(j, "\033E" UEL "@PJL EOJ NAME=\"ESP32 Print Bridge\"\r\n" UEL) || flush(j) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    free(j->row);
    free(j->comp);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = dots(d->papers[0].width, dpi), h = dots(d->papers[0].height, dpi);
    uint8_t *row = malloc((size_t)w * 3);
    if (!row)
        return -1;
    void *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = page_begin(j, w, h, 3);
    static const uint8_t bars[6][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {0, 255, 255}, {255, 0, 255}, {255, 255, 0}};
    for (int y = 0; y < h && !rc; ++y) {
        const uint8_t *px = NULL;
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 255, (size_t)w * 3);
            for (int x = w / 8; x < w - w / 8; ++x) {
                if (y < h / 4 + dpi / 16 || y >= 3 * h / 4 - dpi / 16 || x < w / 8 + dpi / 16 ||
                    x >= w - w / 8 - dpi / 16) {
                    row[x * 3] = row[x * 3 + 1] = row[x * 3 + 2] = 0;
                } else if (y >= h / 2 && y < 3 * h / 4 - dpi / 16) {
                    int bar = (x - (w / 8 + dpi / 16)) * 6 / (w - 2 * (w / 8 + dpi / 16));
                    if (bar >= 0 && bar < 6) {
                        row[x * 3] = bars[bar][0];
                        row[x * 3 + 1] = bars[bar][1];
                        row[x * 3 + 2] = bars[bar][2];
                    }
                }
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

const printer_driver_t generic_pcl_color_driver = {
    .id = "generic-pcl-color",
    .make_model = "Generic PCL Color Laser",
    .usb_mfg = "Generic",
    .usb_mdl = "PCL Color Laser",
    .color = true,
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
