// Brother MFC-7470D: stream a Level 2 PostScript image to its BR-Script3 engine.
// One packed raster row plus a small output buffer; no full-page allocation.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ROW_BYTES 852  // ceil((7016 - 2 * 100) / 8), A4 landscape at 600 dpi
#define MARGIN_PT 12
#define MARGIN_HMM 423
#define UEL "\033%-12345X"

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const int paper_points[][2] = {{595, 842}, {612, 792}};

typedef struct {
    printer_io_t io;
    int paper, margin, sheet_w, sheet_h;
    int width, height, stride;
    int src_w, src_h, bpp, next_y, lines, pages;
    bool open, failed;
    uint8_t row[MAX_ROW_BYTES];
    uint8_t buf[4096];
    size_t used;
    uint32_t a85_word;
    unsigned a85_count, a85_col;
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

static int append(ps_job_t *j, const char *data, size_t size)
{
    if (j->failed || size > sizeof(j->buf))
        return -1;
    if (size > sizeof(j->buf) - j->used && flush(j))
        return -1;
    memcpy(j->buf + j->used, data, size);
    j->used += size;
    return 0;
}

static int text(ps_job_t *j, const char *s)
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

// Keep PostScript 7-bit clean, including over RAW/USB. A full ASCII85 group
// uses five printable bytes for four RLE bytes (ASCIIHex needed eight).
static int a85_emit(ps_job_t *j, unsigned count)
{
    uint32_t word = j->a85_word;
    char group[5];
    unsigned len;
    if (count == 4 && word == 0) {
        group[0] = 'z';
        len = 1;
    } else {
        for (int k = 4; k >= 0; k--) {
            group[k] = (char)('!' + word % 85u);
            word /= 85u;
        }
        len = count + 1;
    }
    j->a85_word = j->a85_count = 0;
    j->a85_col += len;
    if (append(j, group, len))
        return -1;
    if (j->a85_col >= 75) {
        j->a85_col = 0;
        return text(j, "\n");
    }
    return 0;
}

static int a85_byte(ps_job_t *j, uint8_t v)
{
    j->a85_word = (j->a85_word << 8) | v;
    return ++j->a85_count == 4 ? a85_emit(j, 4) : 0;
}

static int emit_row(ps_job_t *j)
{
    // RunLengthDecode: literal lengths 1..128, repeated bytes 2..128.
    const unsigned n = (unsigned)j->stride;
    for (unsigned x = 0; x < n;) {
        unsigned r = repeat(j->row + x, n - x);
        if (r > 1) {
            if (a85_byte(j, (uint8_t)(257 - r)) || a85_byte(j, j->row[x]))
                return -1;
            x += r;
        } else {
            unsigned start = x++;
            while (x < n && x - start < 128 && repeat(j->row + x, n - x) == 1)
                x++;
            if (a85_byte(j, (uint8_t)(x - start - 1)))
                return -1;
            for (unsigned k = start; k < x; ++k)
                if (a85_byte(j, j->row[k]))
                    return -1;
        }
    }
    j->lines++;
    return 0;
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
    j->sheet_w = dots(d->papers[paper].width, dpi);
    j->sheet_h = dots(d->papers[paper].height, dpi);
    if (j->sheet_w <= 2 * j->margin || (j->sheet_h - 2 * j->margin + 7) / 8 > MAX_ROW_BYTES ||
        text(j, UEL "@PJL JOB NAME=\"ESP32 Print Bridge\"\r\n@PJL ENTER LANGUAGE = POSTSCRIPT\r\n"
                "%!PS-Adobe-3.0\n%%LanguageLevel: 2\n%%DocumentData: Clean7Bit\n%%Pages: (atend)\n%%EndComments\n")) {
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
    // Keep incoming rows in scan order. PostScript maps portrait user space
    // to the source with x'=W*y, y'=H*x for a 90 degree counterclockwise turn.
    // Always derive from sheet geometry again for mixed-orientation jobs.
    bool landscape = src_w > src_h && src_w > j->sheet_w;
    j->width = (landscape ? j->sheet_h : j->sheet_w) - 2 * j->margin;
    j->height = (landscape ? j->sheet_w : j->sheet_h) - 2 * j->margin;
    j->stride = (j->width + 7) / 8;
    if (j->stride < 1 || j->stride > MAX_ROW_BYTES || j->height < 1)
        return -1;
    char matrix[80];
    if (landscape)
        snprintf(matrix, sizeof matrix, "0 %d %d 0 0 0", j->height, j->width);
    else
        snprintf(matrix, sizeof matrix, "%d 0 0 -%d 0 %d", j->width, j->height, j->height);
    char head[640];
    int n = snprintf(head, sizeof(head),
        "%%%%Page: %d %d\n<< /PageSize [%d %d] /Duplex false >> setpagedevice\n"
        "gsave\n%d %d translate\n%d %d scale\n/DeviceGray setcolorspace\n"
        "6 dict begin\n"
        "{ /a85 currentfile /ASCII85Decode filter def\n"
        "  /rl a85 /RunLengthDecode filter def\n"
        "  << /ImageType 1 /Width %d /Height %d /BitsPerComponent 1 /Decode [0 1]\n"
        "     /ImageMatrix [%s] /DataSource rl >> image\n"
        "  rl closefile a85 flushfile\n"
        "} exec\n", j->pages + 1, j->pages + 1, w, h, MARGIN_PT, MARGIN_PT,
        w - 2 * MARGIN_PT, h - 2 * MARGIN_PT, j->width, j->height, matrix);
    if (n < 0 || (size_t)n >= sizeof(head) || append(j, head, (size_t)n))
        return -1;
    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = j->lines = 0;
    j->a85_word = j->a85_count = j->a85_col = 0;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    static const uint8_t screen[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    ps_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y < j->margin || y - j->margin >= j->height)
        return 0;
    memset(j->row, 0xff, (size_t)j->stride);
    if (px) {
        for (int x = 0, sx = j->margin; x < j->width && sx < j->src_w; ++x, ++sx) {
            const uint8_t *p = px + sx * j->bpp;
            unsigned gray = j->bpp == 1 ? p[0] : (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8;
            // AirPrint can send photographs as W8 (one channel). Lift
            // midtones for gray and RGB alike; black and white stay put.
            unsigned inv = 255u - gray;
            gray = 255u - (inv * inv + 127u) / 255u;
            if (gray < 8u + 16u * screen[y & 3][sx & 3])
                j->row[x / 8] &= (uint8_t)~(0x80u >> (x & 7));
        }
    }
    return emit_row(j);
}

static int page_end(void *job)
{
    ps_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    memset(j->row, 0xff, (size_t)j->stride);
    while (j->lines < j->height)
        if (emit_row(j))
            return -1;
    if (a85_byte(j, 128))  // RunLengthDecode end-of-data byte
        return -1;
    if (j->a85_count) {
        j->a85_word <<= 8 * (4 - j->a85_count);
        if (a85_emit(j, j->a85_count))
            return -1;
    }
    j->open = false;
    j->pages++;
    return text(j, "~>\nend\ngrestore\nshowpage\n");
}

static int job_end(void *job)
{
    ps_job_t *j = job;
    // A truncated image can't be left in the interpreter; finish it with white
    // rows on a recoverable stop. On a failed sink the platform resets USB.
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

const printer_driver_t brother_7470d_driver = {
    .id = "brother-mfc7470d", .make_model = "Brother MFC-7470D",
    .usb_mfg = "Brother", .usb_mdl = "MFC-7470D", .usb_vid = 0x04f9, .usb_pid = 0x0271,
    .color = false, .scanner = true, .landscape_raster = true,
    .resolutions = {300, 600}, .nresolutions = 2,
    .papers = papers, .npapers = 2,
    .margin_left = MARGIN_HMM, .margin_right = MARGIN_HMM,
    .margin_top = MARGIN_HMM, .margin_bottom = MARGIN_HMM,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line, .page_end = page_end, .job_end = job_end,
    .test_page = test_page,
};
