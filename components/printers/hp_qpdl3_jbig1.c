// HP Laser 107w / Laser MFP 136w (SPL / QPDL v3) monochrome driver.
// QPDL page header (0x09, version 3), 128-row 0x0C bands carrying chunks of
// one clean-room ITU-T T.82 JBIG1 stream (compression 0x13), footer 0x01 0x01.
#include "printer_driver.h"
#include "jbig1_enc.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define Q3_DPI 600
#define Q3_L0 128

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

typedef struct {
    printer_io_t io;
    int req_dpi, src_w, src_h, bpp, out_w, out_h, row_bytes, next_y;
    int out_y, band_row, band_index, pages;
    bool open, failed, end_job_sent;
    jbig1_enc_t jbig;
    int16_t *err_cur, *err_nxt;
    uint8_t *row;
    uint8_t *buf;
    size_t used, cap, band_start;
} q3_job_t;

static void put_be16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
}
static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static int raw_write(q3_job_t *j, const void *p, size_t n)
{
    if (!j->failed && n && j->io.write(j->io.ctx, p, n) < 0) j->failed = true;
    return j->failed ? -1 : 0;
}
static int buf_append(q3_job_t *j, const uint8_t *p, size_t n)
{
    if (j->failed) return -1;
    if (n > SIZE_MAX - j->used) { j->failed = true; return -1; }
    size_t need = j->used + n;
    if (need > j->cap) {
        size_t cap = j->cap ? j->cap : 65536u;
        while (cap < need) {
            if (cap > SIZE_MAX / 2u) { j->failed = true; return -1; }
            cap *= 2u;
        }
        uint8_t *nb = realloc(j->buf, cap);
        if (!nb) { j->failed = true; return -1; }
        j->buf = nb; j->cap = cap;
    }
    if (n) memcpy(j->buf + j->used, p, n);
    j->used += n;
    return 0;
}
static int jbig_emit(void *ctx, const uint8_t *p, size_t n)
{
    return buf_append(ctx, p, n) ? -1 : 0;
}

static int flush_band(q3_job_t *j)
{
    size_t len = j->used - j->band_start;
    if (!len && !j->band_row) return 0;
    uint8_t hdr[11] = {0};
    hdr[0] = 0x0c;
    hdr[1] = (uint8_t)j->band_index;
    put_be16(hdr + 2, (unsigned)j->out_w);
    put_be16(hdr + 4, (unsigned)(j->band_row ? j->band_row : 1));
    hdr[6] = 0x13; // QPDL v3 JBIG1 (ITU-T T.82) stream chunk
    put_be32(hdr + 7, (uint32_t)len + 4u);
    uint32_t sum = 0;
    for (size_t i = 0; i < len; i++) sum += j->buf[j->band_start + i];
    uint8_t crc[4];
    put_be32(crc, sum);
    if (raw_write(j, hdr, sizeof(hdr)) ||
        raw_write(j, j->buf + j->band_start, len) ||
        raw_write(j, crc, sizeof(crc)))
        return -1;
    j->band_start = j->used;
    j->band_row = 0;
    j->band_index++;
    return 0;
}

static int render_row(q3_job_t *j, const uint8_t *px)
{
    if (j->failed || (j->io.stopped && j->io.stopped(j->io.ctx))) return -1;
    memset(j->row, 0, (size_t)j->row_bytes);
    memset(j->err_nxt, 0, (size_t)(j->out_w + 2) * sizeof(int16_t));
    for (int x = 0; x < j->out_w; x++) {
        int lum = 255;
        if (px && x < j->src_w) {
            const uint8_t *p = px + (size_t)x * (size_t)j->bpp;
            lum = j->bpp == 1 ? p[0] :
                  (int)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
        }
        int val = lum + j->err_cur[x + 1];
        if (val < 0) val = 0;
        else if (val > 255) val = 255;
        bool black = val < 128;
        int qerr = val - (black ? 0 : 255);
        j->err_cur[x + 2] += (int16_t)((qerr * 7) / 16);
        j->err_nxt[x] += (int16_t)((qerr * 3) / 16);
        j->err_nxt[x + 1] += (int16_t)((qerr * 5) / 16);
        j->err_nxt[x + 2] += (int16_t)(qerr / 16);
        if (black) j->row[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
    }
    int16_t *tmp = j->err_cur; j->err_cur = j->err_nxt; j->err_nxt = tmp;
    if (jbig1_enc_row(&j->jbig, j->row)) return -1;
    j->out_y++;
    j->band_row++;
    if (j->band_row == Q3_L0) return flush_band(j);
    return 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    (void)d;
    if (!io || !io->write || (dpi != 300 && dpi != Q3_DPI) || paper < 0 || paper >= 2)
        return NULL;
    q3_job_t *j = calloc(1, sizeof(*j));
    if (!j) return NULL;
    j->io = *io; j->req_dpi = dpi;
    static const char banner[] =
        "\033%-12345X@PJL\n"
        "@PJL JOB NAME=\"OnePrint\"\n"
        "@PJL SET JOBNAME=\"OnePrint\"\n"
        "@PJL SET DUPLEX=OFF\n"
        "@PJL ENTER LANGUAGE = QPDL\r\n";
    if (raw_write(j, banner, sizeof(banner) - 1)) { free(j); return NULL; }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    q3_job_t *j = job;
    if (!j || j->open || j->failed || src_w < 1 || src_w > 10000 || src_h < 1 || src_h > 15000 ||
        (bpp != 1 && bpp != 3)) return -1;
    j->src_w = src_w; j->src_h = src_h; j->bpp = bpp; j->next_y = 0;
    j->out_w = (src_w + 7) & ~7;
    j->out_h = src_h;
    j->row_bytes = j->out_w / 8;
    j->row = malloc((size_t)j->row_bytes);
    j->err_cur = calloc((size_t)(j->out_w + 2), sizeof(int16_t));
    j->err_nxt = calloc((size_t)(j->out_w + 2), sizeof(int16_t));
    j->used = j->band_start = 0; j->band_row = j->band_index = 0;
    if (!j->row || !j->err_cur || !j->err_nxt ||
        jbig1_enc_init(&j->jbig, j->out_w, j->out_h, Q3_L0, jbig_emit, j) != 0)
        return -1;
    uint8_t bih[20];
    jbig1_enc_bih(&j->jbig, bih);
    if (buf_append(j, bih, sizeof(bih))) return -1;
    uint8_t hdr[17] = {0};
    hdr[0] = 0x09;
    hdr[1] = 3;       // QPDL v3 (formal HP Laser 107w / MFP 136w profile)
    hdr[2] = 0x01;    // A4 paper code
    hdr[9] = 0x00;    // simplex
    put_be16(hdr + 11, (unsigned)j->out_w);
    put_be16(hdr + 13, (unsigned)j->out_h);
    hdr[15] = (uint8_t)(j->req_dpi / 100);
    hdr[16] = (uint8_t)(j->req_dpi / 100);
    if (raw_write(j, hdr, sizeof(hdr))) return -1;
    j->open = true;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    q3_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h) return -1;
    j->next_y++;
    return render_row(j, px);
}

static void page_cleanup(q3_job_t *j)
{
    jbig1_enc_free(&j->jbig);
    free(j->row); j->row = NULL;
    free(j->err_cur); j->err_cur = NULL;
    free(j->err_nxt); j->err_nxt = NULL;
    free(j->buf); j->buf = NULL;
    j->used = j->cap = j->band_start = 0;
    j->band_row = 0;
}

static int page_end(void *job)
{
    q3_job_t *j = job;
    if (!j->open || j->failed) return -1;
    if (jbig1_enc_finish(&j->jbig, false) || flush_band(j)) return -1;
    static const uint8_t footer[2] = {0x01, 0x01};
    if (raw_write(j, footer, sizeof(footer))) return -1;
    j->pages++;
    j->open = false;
    page_cleanup(j);
    return 0;
}

static int job_end(void *job)
{
    q3_job_t *j = job;
    bool cancelled = j->io.stopped && j->io.stopped(j->io.ctx);
    if (!cancelled && j->open && page_end(j)) j->failed = true;
    if (!cancelled && !j->failed && j->pages && !j->end_job_sent) {
        static const char uel[] = "\033%-12345X";
        if (raw_write(j, uel, sizeof(uel) - 1)) j->failed = true;
        if (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0) j->failed = true;
        j->end_job_sent = true;
    }
    int rc = j->failed ? -1 : 0;
    page_cleanup(j);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    int w = dpi == 300 ? 2480 : 4960, h = dpi == 300 ? 3508 : 7016;
    uint8_t *row = malloc((size_t)w);
    if (!row) return -1;
    memset(row, 255, (size_t)w);
    for (int x = w / 4; x < 3 * w / 4; x++) row[x] = 0;
    q3_job_t *j = job_begin(d, io, dpi, 0);
    if (!j) { free(row); return -1; }
    int rc = page_begin(j, w, h, 1);
    for (int y = 0; !rc && y < h; y++) {
        rc = page_line(j, y, (y >= h / 4 && y < 3 * h / 4) ? row : NULL);
        if (io->progress && (y & 63) == 63)
            io->progress(io->ctx, y, h);
    }
    if (!rc) rc = page_end(j);
    int end = job_end(j);
    free(row);
    return rc || end ? -1 : 0;
}

const printer_driver_t hp_qpdl3_jbig1_driver = {
    .id = "hp-qpdl3-jbig1",
    .make_model = "HP Laser 107w / Laser MFP 136w (QPDL v3 JBIG1)",
    .usb_mfg = "HP", .usb_mdl = "Laser 107w",
    .usb_vid = 0x03f0, .usb_pid = 0x8c4a,
    .color = false, .scanner = false,
    .resolutions = {300, 600}, .nresolutions = 2,
    .papers = papers, .npapers = 2,
    .margin_left = 0, .margin_right = 0, .margin_top = 0, .margin_bottom = 0,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line,
    .page_end = page_end, .job_end = job_end, .test_page = test_page,
};
