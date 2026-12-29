// Generic Level 2 PostScript network/USB printer driver (color + monochrome).
// Streams 8-bit Grayscale (/DeviceGray) or RGB (/DeviceRGB) rows via
// /RunLengthDecode + /ASCIIHexDecode with one heap-allocated row buffer.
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
    {"A3", "iso_a3_297x420mm", 29700, 42000},
};
static const int paper_points[][2] = {{595, 842}, {612, 792}, {842, 1191}};

typedef struct {
    printer_io_t io;
    int paper, margin, width, height;
    int src_w, src_h, bpp, next_y, lines, pages;
    bool open, failed;
    uint8_t *row;
    size_t row_bytes;
    uint8_t buf[4096];
    size_t used;
} ps_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static int flush(ps_job_t *j)
{
    if (!j->failed && j->used && j->io.write(j->io.ctx, j->buf, j->used) < 0)
        j->failed = true;
    j->used = 0;
    return j->failed ? -1 : 0;
}

static int append(ps_job_t *j, const void *data, size_t size)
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

static int text(ps_job_t *j, const char *s)
{
    return append(j, s, strlen(s));
}

static int append_hex(ps_job_t *j, uint8_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    char pair[2] = {hex[v >> 4], hex[v & 15]};
    return append(j, pair, sizeof(pair));
}

static size_t repeat(const uint8_t *p, size_t n)
{
    size_t end = n < 128 ? n : 128;
    size_t k = 1;
    while (k < end && p[k] == p[0])
        k++;
    return k;
}

static int emit_row(ps_job_t *j)
{
    const size_t n = j->row_bytes;
    for (size_t x = 0; x < n;) {
        size_t r = repeat(j->row + x, n - x);
        if (r > 1) {
            if (append_hex(j, (uint8_t)(257 - r)) || append_hex(j, j->row[x]))
                return -1;
            x += r;
        } else {
            size_t start = x++;
            while (x < n && x - start < 128 && repeat(j->row + x, n - x) == 1)
                x++;
            if (append_hex(j, (uint8_t)(x - start - 1)))
                return -1;
            for (size_t k = start; k < x; ++k) {
                if (append_hex(j, j->row[k]))
                    return -1;
            }
        }
    }
    j->lines++;
    return append(j, "\n", 1);
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    ps_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->paper = paper;
    j->margin = MARGIN_PT * dpi / 72;
    j->width = dots(d->papers[paper].width, dpi) - 2 * j->margin;
    j->height = dots(d->papers[paper].height, dpi) - 2 * j->margin;
    if (j->width < 1 || j->height < 1) {
        free(j);
        return NULL;
    }
    j->row = malloc((size_t)j->width * 3);
    if (!j->row ||
        text(j, UEL "@PJL JOB NAME=\"ESP32 Print Bridge\"\r\n@PJL ENTER LANGUAGE = POSTSCRIPT\r\n"
                "%!PS-Adobe-3.0\n%%LanguageLevel: 2\n%%Pages: (atend)\n%%EndComments\n")) {
        free(j->row);
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    ps_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    int w = paper_points[j->paper][0], h = paper_points[j->paper][1];
    const char *cs = bpp == 3 ? "/DeviceRGB" : "/DeviceGray";
    const char *dec = bpp == 3 ? "[0 1 0 1 0 1]" : "[0 1]";
    const char *duplex_cmd =
        j->io.sides == 1 ? "/Duplex true /Tumble false"
        : j->io.sides == 2 ? "/Duplex true /Tumble true"
                           : "/Duplex false";
    char head[720];
    int n = snprintf(head, sizeof(head),
                     "%%%%Page: %d %d\n<< /PageSize [%d %d] %s >> setpagedevice\n"
                     "gsave\n%d %d translate\n%d %d scale\n%s setcolorspace\n"
                     "6 dict begin\n"
                     "{ /hx currentfile /ASCIIHexDecode filter def\n"
                     "  /rl hx /RunLengthDecode filter def\n"
                     "  << /ImageType 1 /Width %d /Height %d /BitsPerComponent 8 /Decode %s\n"
                     "     /ImageMatrix [%d 0 0 -%d 0 %d] /DataSource rl >> image\n"
                     "  rl closefile hx flushfile\n"
                     "} exec\n",
                     j->pages + 1, j->pages + 1, w, h, duplex_cmd, MARGIN_PT, MARGIN_PT, w - 2 * MARGIN_PT, h - 2 * MARGIN_PT, cs,
                     j->width, j->height, dec, j->width, j->height, j->height);
    if (n < 0 || (size_t)n >= sizeof(head) || append(j, head, (size_t)n))
        return -1;
    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->row_bytes = (size_t)j->width * (size_t)bpp;
    j->next_y = j->lines = 0;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    ps_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y < j->margin || y - j->margin >= j->height)
        return 0;
    memset(j->row, 0xff, j->row_bytes);
    if (px && j->src_w > j->margin) {
        int copy_w = j->src_w - j->margin;
        if (copy_w > j->width)
            copy_w = j->width;
        memcpy(j->row, px + (size_t)j->margin * (size_t)j->bpp, (size_t)copy_w * (size_t)j->bpp);
    }
    return emit_row(j);
}

static int page_end(void *job)
{
    ps_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    memset(j->row, 0xff, j->row_bytes);
    while (j->lines < j->height)
        if (emit_row(j))
            return -1;
    j->open = false;
    j->pages++;
    return text(j, "80>\nend\ngrestore\nshowpage\n");
}

static int job_end(void *job)
{
    ps_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed && j->pages) {
        char tail[128];
        int n = snprintf(tail, sizeof(tail), "%%%%Trailer\n%%%%Pages: %d\n%%%%EOF\n", j->pages);
        if (n < 0 || (size_t)n >= sizeof(tail) || append(j, tail, (size_t)n) ||
            text(j, UEL "@PJL EOJ NAME=\"ESP32 Print Bridge\"\r\n" UEL) || flush(j) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    free(j->row);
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
    for (int y = 0; y < h && !rc; ++y) {
        const uint8_t *px = NULL;
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 255, (size_t)w * 3);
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

const printer_driver_t generic_ps_driver = {
    .id = "generic-ps",
    .make_model = "Generic PostScript Printer",
    .usb_mfg = "Generic",
    .usb_mdl = "PostScript Printer",
    .duplex = DUPLEX_NORMAL,
    .color = true,
    .scanner = false,
    .resolutions = {150, 300, 600},
    .nresolutions = 3,
    .papers = papers,
    .npapers = 3,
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
