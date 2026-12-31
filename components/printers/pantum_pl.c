// Pantum PL-language GDI monochrome laser printer driver (P2506 / P2510 / P2516 / M6506).
// Clean-room MIT C implementation of @PJL ENTER LANGUAGE=PL + 0x0b checksummed records
// (0x1f/0x11/0x15/0x12/0x13/0x19/0x0c/0x1a/0x18/0x17) and 256-row JBIG1 bands at 600 dpi.
#include "printer_driver.h"
#include "jbig1_enc.h"
#include "opd_engines.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DPI 600
#define BAND_ROWS 256
#define UEL "\033%-12345X"

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

// Geometry for Pantum PL 600 dpi: A4 code=1 (4736x6780), Letter code=2 (4864x6364).
static const struct {
    uint8_t code;
    int width, height, left, top;
} pl_geom[2] = {
    {1, 4736, 6780, 112, 118},
    {2, 4864, 6364, 118, 118},
};

typedef struct {
    printer_io_t io;
    int paper, scale, width, height, left, top, stride;
    int src_w, src_h, bpp, next_y, y, pages;
    uint64_t black_pixels;
    bool open, failed;
    uint8_t *bitmap;
    int16_t *err, *next;
    uint8_t *band;
    size_t band_len, band_cap;
    jbig1_enc_t enc;
} pl_job_t;

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void pl_init_rec(uint8_t *b, size_t n, uint8_t opcode)
{
    memset(b, 0, n);
    b[0] = 0x0b;
    b[1] = (uint8_t)n;
    b[2] = opcode;
}

static void pl_checksum(uint8_t *b, size_t n)
{
    uint8_t sum = 0;
    for (size_t i = 0; i + 1 < n; i++)
        sum = (uint8_t)(sum + b[i]);
    b[n - 1] = (uint8_t)(0u - sum);
}

static int send_raw(pl_job_t *j, const void *d, size_t n)
{
    if (!j->failed && n && j->io.write(j->io.ctx, d, n) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int send_ins00(pl_job_t *j)
{
    static const uint8_t z[2] = {0, 0};
    return send_raw(j, z, sizeof(z));
}

static int band_emit(void *ctx, const uint8_t *d, size_t n)
{
    pl_job_t *j = ctx;
    if (j->band_len + n > j->band_cap) {
        size_t cap = j->band_cap ? j->band_cap * 2 : 32768;
        while (cap < j->band_len + n)
            cap *= 2;
        uint8_t *q = realloc(j->band, cap);
        if (!q) {
            if (j->io.note)
                j->io.note(j->io.ctx, "out-of-memory", 0, 0);
            j->failed = true;
            return -1;
        }
        j->band = q;
        j->band_cap = cap;
    }
    memcpy(j->band + j->band_len, d, n);
    j->band_len += n;
    return 0;
}

static void free_job(pl_job_t *j)
{
    free(j->bitmap);
    free(j->err);
    free(j->next);
    free(j->band);
    free(j);
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper > 1)
        return NULL;
    int scale = dpi == 600 ? 1 : (dpi == 300 ? 2 : 0);
    if (!scale)
        return NULL;
    pl_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    const opd_pantum_pl_t *m = d->model;
    j->io = *io;
    j->paper = paper;
    j->scale = scale;
    if (m) {
        j->width = m->width[paper];
        j->height = m->height[paper];
        j->left = m->left[paper];
        j->top = m->top[paper];
    } else {
        j->width = pl_geom[paper].width;
        j->height = pl_geom[paper].height;
        j->left = pl_geom[paper].left;
        j->top = pl_geom[paper].top;
    }
    j->stride = j->width / 8;
    j->bitmap = malloc((size_t)j->stride * (size_t)j->height);
    j->err = calloc((size_t)j->width + 2, sizeof(int16_t));
    j->next = calloc((size_t)j->width + 2, sizeof(int16_t));
    if (!j->bitmap || !j->err || !j->next) {
        free_job(j);
        return NULL;
    }

    static const char pjl[] =
        UEL "@PJL\r\n"
        "@PJL JOBTIME=00:00:01:01:2026\r\n"
        "@PJL JOBOWNER=OnePrint\r\n"
        "@PJL ENTER LANGUAGE=PL\r\n";
    uint8_t setup[5], job[9], dens[5];
    pl_init_rec(setup, sizeof(setup), 0x1f);
    pl_checksum(setup, sizeof(setup));

    pl_init_rec(job, sizeof(job), 0x11);
    job[3] = 0x10;
    job[4] = 0x01;
    pl_checksum(job, sizeof(job));

    pl_init_rec(dens, sizeof(dens), 0x15);
    dens[3] = m ? m->density : 2; // Normal density
    pl_checksum(dens, sizeof(dens));

    if (send_raw(j, pjl, sizeof(pjl) - 1) ||
        send_ins00(j) || send_raw(j, setup, sizeof(setup)) ||
        send_ins00(j) || send_raw(j, job, sizeof(job)) ||
        send_ins00(j) || send_raw(j, dens, sizeof(dens))) {
        free_job(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    pl_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = j->y = 0;
    j->black_pixels = 0;
    memset(j->bitmap, 0, (size_t)j->stride * (size_t)j->height);
    memset(j->err, 0, (size_t)(j->width + 2) * sizeof(int16_t));
    j->open = true;
    return 0;
}

static void pl_dither_row(pl_job_t *j, int py, const uint8_t *px)
{
    if (!px) {
        memset(j->err, 0, (size_t)(j->width + 2) * sizeof(int16_t));
        j->y = py + 1;
        return;
    }

    uint8_t *dst = j->bitmap + (size_t)py * (size_t)j->stride;
    memset(j->next, 0, (size_t)(j->width + 2) * sizeof(int16_t));
    for (int x = 0; x < j->width; x++) {
        int g = 255;
        int sx = j->scale == 1 ? (x + j->left) : ((x + j->left) >> 1);
        if (sx < j->src_w) {
            const uint8_t *s = px + (size_t)sx * (size_t)j->bpp;
            g = j->bpp == 1 ? s[0] : (int)((77u * s[0] + 150u * s[1] + 29u * s[2] + 128u) >> 8);
        }
        int v = g + j->err[x + 1];
        v = v < 0 ? 0 : v > 255 ? 255 : v;
        const bool black = v < 128;
        const int e = black ? v : v - 255;
        j->err[x + 2] = (int16_t)(j->err[x + 2] + e * 7 / 16);
        j->next[x] = (int16_t)(j->next[x] + e * 3 / 16);
        j->next[x + 1] = (int16_t)(j->next[x + 1] + e * 5 / 16);
        j->next[x + 2] = (int16_t)(j->next[x + 2] + e / 16);
        if (black) {
            dst[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
            j->black_pixels++;
        }
    }
    int16_t *t = j->err;
    j->err = j->next;
    j->next = t;
    j->y = py + 1;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    pl_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    for (int sub = 0; sub < j->scale; sub++) {
        int py = y * j->scale + sub - j->top;
        if (py < 0 || py >= j->height)
            continue;
        pl_dither_row(j, py, px);
    }
    return 0;
}

static int page_end(void *job)
{
    pl_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    j->open = false;

    uint16_t quot = (uint16_t)(j->black_pixels / 1000u);
    uint8_t page[18], custom[12], cov[7], summary[18], end_rec[4];
    pl_init_rec(page, sizeof(page), 0x12);
    page[3] = pl_geom[j->paper].code;
    page[4] = 0;  // Plain paper
    page[5] = 60; // 600 dpi X
    page[6] = 60; // 600 dpi Y
    page[7] = 0;  // Auto tray
    put_le16(page + 9, 1);
    put_le16(page + 15, (uint16_t)(j->pages + 1));
    pl_checksum(page, sizeof(page));

    pl_init_rec(custom, sizeof(custom), 0x13);
    pl_checksum(custom, sizeof(custom));

    pl_init_rec(cov, sizeof(cov), 0x19);
    cov[3] = (uint8_t)(quot & 0x3fu);
    cov[4] = (uint8_t)((quot >> 6) & 0x3fu);
    cov[5] = (uint8_t)((quot >> 12) & 0x0fu);
    pl_checksum(cov, sizeof(cov));

    pl_init_rec(summary, sizeof(summary), 0x0c);
    summary[4] = 0x20;
    put_le16(summary + 5, (uint16_t)j->width);
    put_le16(summary + 7, (uint16_t)j->height);
    pl_checksum(summary, sizeof(summary));

    if (send_ins00(j) || (j->pages == 0 && send_ins00(j)) ||
        send_raw(j, page, sizeof(page)) ||
        send_ins00(j) || send_raw(j, custom, sizeof(custom)) ||
        send_ins00(j) || send_raw(j, cov, sizeof(cov)) ||
        send_ins00(j) || send_raw(j, summary, sizeof(summary)))
        return -1;

    uint32_t band_idx = 0;
    for (int by = 0; by < j->height; by += BAND_ROWS, band_idx++) {
        int bh = j->height - by < BAND_ROWS ? j->height - by : BAND_ROWS;
        jbig1_enc_t *enc = &j->enc;
        j->band_len = 0;
        if (jbig1_enc_init(enc, j->width, bh, (uint32_t)bh, band_emit, j))
            return -1;
        int rc = 0;
        for (int r = 0; r < bh && !rc; r++)
            rc = jbig1_enc_row(enc, j->bitmap + (size_t)(by + r) * (size_t)j->stride);
        if (!rc)
            rc = jbig1_enc_finish(enc, false);
        jbig1_enc_free(enc);
        if (rc || j->band_len == 0)
            return -1;

        uint8_t bhdr[48];
        pl_init_rec(bhdr, sizeof(bhdr), 0x1a);
        bhdr[5] = 1; // 1 plane
        put_le32(bhdr + 7, (uint32_t)j->width);
        put_le32(bhdr + 11, (uint32_t)bh);
        put_le32(bhdr + 15, (uint32_t)bh);
        bhdr[21] = 0x03; // ILEAVE | SMID
        bhdr[22] = 0x58; // LRLTWO | TPDON | TPBON
        put_le32(bhdr + 23, (uint32_t)j->band_len);
        put_le32(bhdr + 27, (uint32_t)j->band_len);
        put_le32(bhdr + 35, band_idx << 8);
        bhdr[39] = 3;
        pl_checksum(bhdr, sizeof(bhdr));
        if (send_raw(j, bhdr, sizeof(bhdr)) || send_raw(j, j->band, j->band_len))
            return -1;
    }

    pl_init_rec(end_rec, sizeof(end_rec), 0x18);
    pl_checksum(end_rec, sizeof(end_rec));
    if (send_ins00(j) || send_raw(j, end_rec, sizeof(end_rec)))
        return -1;
    j->pages++;
    return 0;
}

static int job_end(void *job)
{
    pl_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed && j->pages > 0) {
        uint8_t rst[4];
        pl_init_rec(rst, sizeof(rst), 0x17);
        pl_checksum(rst, sizeof(rst));
        static const char eoj[] = UEL "@PJL\r\n@PJL EOJ\r\n" UEL "\r\n";
        if (send_raw(j, rst, sizeof(rst)) || send_raw(j, eoj, sizeof(eoj) - 1) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int r = j->failed ? -1 : 0;
    free_job(j);
    return r;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    const int w = dpi == 300 ? 2480 : 4960, h = dpi == 300 ? 3508 : 7016;
    uint8_t *row = malloc((size_t)w);
    void *j = row ? job_begin(d, io, dpi, 0) : NULL;
    int r = j ? page_begin(j, w, h, 1) : -1;
    for (int y = 0; y < h && !r; y++) {
        const bool frame = y > h / 4 && y < h * 3 / 4;
        for (int x = 0; x < w && frame; x++)
            row[x] = x < w / 8 || x >= w * 7 / 8 ? 255 : (uint8_t)((x - w / 8) * 255 / (w * 3 / 4));
        r = page_line(j, y, frame ? row : NULL);
        if (io->progress && (y & 63) == 0)
            io->progress(io->ctx, y, h);
    }
    if (!r)
        r = page_end(j);
    if (j && job_end(j))
        r = -1;
    free(row);
    return r;
}

const printer_driver_t pantum_pl_driver = {
    .id = "pantum-pl",
    .make_model = "Pantum P2506 / P2510 / M6506 Series (PL)",
    .usb_mfg = "Pantum",
    .usb_mdl = "P2510 series",
    .color = false,
    .scanner = false,
    .resolutions = {DPI},
    .nresolutions = 1,
    .papers = papers,
    .npapers = 2,
    .margin_left = 474,
    .margin_right = 474,
    .margin_top = 500,
    .margin_bottom = 500,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
