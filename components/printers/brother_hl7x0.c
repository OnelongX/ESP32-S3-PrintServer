// Brother HL-720 / HL-730 compatibility driver.
// Derived from the wire format described by Ghostscript's gdevhl7x.c:
// @PJL ENTER LANGUAGE = HBP, @L resolution, @G compressed line blocks and
// @F form feed. It is monochrome only and accepts the full-page raster rows
// from the firmware's print path (the original driver's horizontal offset is
// applied before encoding).
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LETTER_WIDTH 5100
#define LEFT_MARGIN 30
#define ROW_MAX 768
#define BLOCK_MAX 1024

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

typedef struct {
    printer_io_t io;
    int dpi, paper;
    int src_w, src_h, bpp, next_y;
    int width_bytes, offset, line_width, rows;
    int block_len, block_cap;
    bool open, failed;
    uint8_t previous[ROW_MAX];
    uint8_t row[ROW_MAX];
    uint8_t scratch[ROW_MAX + 256];
    uint8_t block[BLOCK_MAX];
} hl7x0_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static int write_all(hl7x0_job_t *j, const void *data, size_t size)
{
    if (j->failed)
        return -1;
    if (size && j->io.write(j->io.ctx, data, size) < 0) {
        j->failed = true;
        return -1;
    }
    return 0;
}

static unsigned extend(uint8_t *out, unsigned value, unsigned limit)
{
    unsigned n = 0;
    if (value >= limit) {
        value -= limit;
        while (value >= 255) {
            out[n++] = 255;
            value -= 255;
        }
        out[n++] = (uint8_t)value;
    }
    return n;
}

// HBP row codec: command count, then literal/repeat edits relative to the
// previous raster row. This is the same codec used by the brlaser drivers.
static unsigned encode_line(hl7x0_job_t *j, const uint8_t *row)
{
    uint8_t *out = j->scratch;
    unsigned width = (unsigned)j->line_width, pos = 0, size = 1;
    while (pos < width && row && !row[pos])
        ++pos;
    if (!row || pos == width) {
        out[0] = 255;
        return 1;
    }
    out[0] = 0;
    pos = 0;
    const uint8_t *prev = j->previous;
    if (j->rows)
        while (width && prev[width - 1] == row[width - 1])
            --width;
    while (pos < width) {
        unsigned base = pos;
        if (j->rows)
            while (pos < width && row[pos] == prev[pos])
                ++pos;
        unsigned skip = pos - base, start = pos;
        ++out[0];
        bool literal_all = !j->rows || out[0] == 254;
        bool run = !literal_all && pos + 1 < width && row[pos] == row[pos + 1];
        if (literal_all)
            pos = width;
        else if (run) {
            while (pos < width && row[pos] == row[start])
                ++pos;
        } else {
            ++pos;
            while (pos < width) {
                if (pos + 1 < width && row[pos] == prev[pos] && row[pos + 1] == prev[pos + 1])
                    break;
                if (pos + 2 < width && row[pos] == row[pos + 1] && row[pos] == row[pos + 2] &&
                    (row[pos + 1] != prev[pos + 1] || row[pos + 2] != prev[pos + 2]))
                    break;
                ++pos;
            }
        }
        unsigned count = pos - start - (run ? 2 : 1), sm = run ? 3 : 15, cm = run ? 31 : 7;
        out[size++] = (run ? 128 : 0) | ((skip < sm ? skip : sm) << (run ? 5 : 3)) | (count < cm ? count : cm);
        size += extend(out + size, skip, sm);
        size += extend(out + size, count, cm);
        unsigned bytes = run ? 1 : pos - start;
        memcpy(out + size, row + start, bytes);
        size += bytes;
    }
    return size;
}

static int flush_block(hl7x0_job_t *j)
{
    if (!j->block_len)
        return 0;
    uint8_t head[5] = {'@', 'G', 0, (uint8_t)(j->block_len >> 8), (uint8_t)j->block_len};
    int rc = write_all(j, head, sizeof(head)) || write_all(j, j->block, (size_t)j->block_len) ? -1 : 0;
    j->block_len = 0;
    return rc;
}

static int append_line(hl7x0_job_t *j, unsigned size)
{
    if (size > sizeof(j->block) || size > sizeof(j->scratch))
        return -1;
    if (j->block_len + (int)size > j->block_cap && flush_block(j))
        return -1;
    if (j->block_len + (int)size > (int)sizeof(j->block))
        return -1;
    memcpy(j->block + j->block_len, j->scratch, size);
    j->block_len += (int)size;
    return 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    hl7x0_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->block_cap = ((156 * dpi / 150) * 5) / 4 + 8 + 30 - 5;
    static const uint8_t prefix[] = {
        0x1B, '%', '-', '1', '2', '3', '4', '5', 'X',
        '@', 'P', 'J', 'L', 0x0A,
        '@', 'P', 'J', 'L', ' ', 'E', 'N', 'T', 'E', 'R', ' ', 'L', 'A', 'N', 'G', 'U', 'A', 'G', 'E',
        ' ', '=', ' ', 'H', 'B', 'P', 0x0A,
        '@', 'L', 0,
    };
    uint8_t init[sizeof(prefix) + 1];
    memcpy(init, prefix, sizeof(prefix));
    init[sizeof(prefix)] = (uint8_t)(((600 / dpi) >> 1) | (((600 / dpi) >> 1) << 2));
    if (write_all(j, init, sizeof(init))) {
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    hl7x0_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    int bytes = (src_w + 7) / 8;
    int offset = ((LETTER_WIDTH * j->dpi / 600 - bytes * 8) + LEFT_MARGIN * 2 + 7) / 8;
    if (offset < 0)
        offset = 0;
    if (bytes + offset > ROW_MAX)
        return -1;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->rows = 0;
    j->width_bytes = bytes;
    j->offset = offset;
    j->line_width = bytes + offset;
    j->block_len = 0;
    memset(j->previous, 0, (size_t)j->line_width);
    memset(j->row, 0, (size_t)j->line_width);
    j->open = true;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    static const uint8_t screen[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    hl7x0_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    memset(j->row, 0, (size_t)j->line_width);
    if (px) {
        for (int x = 0; x < j->src_w; ++x) {
            const uint8_t *p = px + x * j->bpp;
            unsigned gray = j->bpp == 1 ? p[0] : (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8;
            if (gray < 8u + 16u * screen[y & 3][x & 3]) {
                int dot = j->offset * 8 + x;
                j->row[dot >> 3] |= (uint8_t)(0x80u >> (dot & 7));
            }
        }
    }
    unsigned size = encode_line(j, j->row);
    if (append_line(j, size))
        return -1;
    memcpy(j->previous, j->row, (size_t)j->line_width);
    j->rows++;
    return 0;
}

static int page_end(void *job)
{
    hl7x0_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    if (flush_block(j))
        return -1;
    static const uint8_t form_feed[] = {'@', 'G', 0, 0, 1, 0xFF, '@', 'F'};
    if (write_all(j, form_feed, sizeof(form_feed)))
        return -1;
    j->open = false;
    return 0;
}

static int job_end(void *job)
{
    hl7x0_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed) {
        static const uint8_t end[] = {'@', 'N', '@', 'N', '@', 'N', '@', 'N', '@', 'X'};
        if (write_all(j, end, sizeof(end)) || (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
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

const printer_driver_t brother_hl7x0_driver = {
    .id = "brother-hl7x0",
    .make_model = "Brother HL-720/730",
    .usb_mfg = "Brother",
    .usb_mdl = "HL-720",
    .color = false,
    .scanner = false,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = papers,
    .npapers = 2,
    // gdevhl7x's A4 margins: left, bottom, right, top in inches.
    .margin_left = 254,
    .margin_right = 178,
    .margin_top = 127,
    .margin_bottom = 381,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
