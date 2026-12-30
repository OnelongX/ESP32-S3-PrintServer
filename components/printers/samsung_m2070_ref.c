// Samsung Xpress M2070 target on the 2026-12-22 USB HIL reference protocol.
// QPDL v2 page 0x09 -> bands 0x0C (compression 0x11) -> page end 0x01 0x01.
// The reference persona uses standard TIFF PackBits per scan row and a
// big-endian plain sum CRC.  The legacy generic_spl2 driver is untouched.
#include "printer_driver.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REF_DPI 600
#define REF_BAND_ROWS 128
#define REF_UEL "\033%-12345X"

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

typedef struct {
    printer_io_t io;
    int req_dpi, scale, paper, pages;
    int src_w, src_h, bpp, next_y;
    int out_w, out_h, row_bytes, out_y, band_row;
    bool open, failed;
    int16_t *err_cur, *err_nxt;
    uint8_t *row, *band;
    size_t band_used, band_cap, row_cap;
} ref_job_t;

static void be16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static int write_raw(ref_job_t *j, const void *p, size_t n)
{
    if (!j->failed && n && j->io.write(j->io.ctx, p, n) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

// TIFF/PackBits: literal control 0..127 => n+1 bytes; 257-n => repeat byte.
static size_t pack_row(const uint8_t *row, int n, uint8_t *out)
{
    int x = 0;
    size_t k = 0;
    while (x < n) {
        int run = 1;
        while (x + run < n && run < 128 && row[x + run] == row[x]) run++;
        if (run >= 3) {
            out[k++] = (uint8_t)(257 - run);
            out[k++] = row[x];
            x += run;
            continue;
        }
        int start = x, lit = 0;
        while (x < n && lit < 128) {
            if (x + 2 < n && row[x] == row[x + 1] && row[x] == row[x + 2]) break;
            x++; lit++;
        }
        if (!lit) {
            out[k++] = 0;
            out[k++] = row[x++];
        } else {
            out[k++] = (uint8_t)(lit - 1);
            memcpy(out + k, row + start, (size_t)lit);
            k += (size_t)lit;
        }
    }
    return k;
}

static int flush_band(ref_job_t *j)
{
    if (!j->band_row) return 0;
    if (j->band_used > 0xffffffffu - 4u) return -1;
    uint8_t hdr[11] = {0};
    hdr[0] = 0x0c;
    hdr[1] = 0;                         // band index is informational here
    be16(hdr + 2, (unsigned)j->out_w);
    be16(hdr + 4, (unsigned)j->band_row);
    hdr[6] = 0x11;                      // standard PackBits reference format
    be32(hdr + 7, (uint32_t)j->band_used + 4u);
    uint32_t sum = 0;
    for (size_t i = 0; i < j->band_used; i++) sum += j->band[i];
    uint8_t crc[4];
    be32(crc, sum);
    if (write_raw(j, hdr, sizeof(hdr)) || write_raw(j, j->band, j->band_used) ||
        write_raw(j, crc, sizeof(crc)))
        return -1;
    j->band_used = 0;
    j->band_row = 0;
    return 0;
}

static int render_row(ref_job_t *j, const uint8_t *px)
{
    if (j->failed || (j->io.stopped && j->io.stopped(j->io.ctx))) return -1;
    memset(j->row, 0, (size_t)j->row_bytes);
    memset(j->err_nxt, 0, (size_t)(j->out_w + 2) * sizeof(int16_t));
    for (int x = 0; x < j->out_w; x++) {
        int sx = x / j->scale;
        int lum = 255;
        if (px && sx < j->src_w) {
            const uint8_t *p = px + (size_t)sx * (size_t)j->bpp;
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
    int16_t *tmp = j->err_cur;
    j->err_cur = j->err_nxt;
    j->err_nxt = tmp;

    // Header + literal escape worst case fit comfortably in 2*row_bytes+16.
    size_t used = pack_row(j->row, j->row_bytes, j->band + j->band_used);
    j->band_used += used;
    j->out_y++;
    j->band_row++;
    if (j->band_row == REF_BAND_ROWS) return flush_band(j);
    return 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    (void)d;
    if (!io || !io->write || (dpi != 300 && dpi != REF_DPI) || paper < 0 || paper >= 2)
        return NULL;
    ref_job_t *j = calloc(1, sizeof(*j));
    if (!j) return NULL;
    j->io = *io;
    j->req_dpi = dpi;
    j->scale = REF_DPI / dpi;
    j->paper = paper;
    static const char banner[] = REF_UEL "@PJL ENTER LANGUAGE = QPDL\r\n";
    if (write_raw(j, banner, sizeof(banner) - 1)) { free(j); return NULL; }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    ref_job_t *j = job;
    if (!j || j->open || j->failed || src_w < 1 || src_w > 10000 || src_h < 1 || src_h > 20000 ||
        (bpp != 1 && bpp != 3))
        return -1;
    j->src_w = src_w; j->src_h = src_h; j->bpp = bpp; j->next_y = 0;
    j->out_w = src_w * j->scale;
    j->out_h = src_h * j->scale;
    j->row_bytes = (j->out_w + 7) / 8;
    j->row_cap = (size_t)j->row_bytes * 2u + 16u;
    j->band_cap = j->row_cap * REF_BAND_ROWS;
    j->row = malloc((size_t)j->row_bytes);
    j->band = malloc(j->band_cap);
    j->err_cur = calloc((size_t)(j->out_w + 2), sizeof(int16_t));
    j->err_nxt = calloc((size_t)(j->out_w + 2), sizeof(int16_t));
    if (!j->row || !j->band || !j->err_cur || !j->err_nxt) {
        free(j->row); free(j->band); free(j->err_cur); free(j->err_nxt);
        j->row = j->band = NULL; j->err_cur = j->err_nxt = NULL;
        return -1;
    }
    uint8_t hdr[17] = {0};
    hdr[0] = 0x09; hdr[1] = 2; // QPDL v2, as allowed by the formal M2070 target
    hdr[2] = 0x01;
    hdr[9] = 0;                // target checklist: A4 simplex
    be16(hdr + 11, (unsigned)j->out_w);
    be16(hdr + 13, (unsigned)j->out_h);
    hdr[15] = 6; hdr[16] = 6; // 600 dpi x/y
    if (write_raw(j, hdr, sizeof(hdr))) return -1;
    j->band_used = 0; j->band_row = 0; j->out_y = 0;
    j->open = true;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    ref_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h) return -1;
    j->next_y++;
    for (int r = 0; r < j->scale; r++)
        if (render_row(j, px)) return -1;
    return 0;
}

static int page_end(void *job)
{
    ref_job_t *j = job;
    if (!j->open || j->failed) return -1;
    if (flush_band(j)) return -1;
    static const uint8_t footer[2] = {0x01, 0x01};
    if (write_raw(j, footer, sizeof(footer))) return -1;
    j->pages++;
    j->open = false;
    free(j->row); free(j->band); free(j->err_cur); free(j->err_nxt);
    j->row = j->band = NULL; j->err_cur = j->err_nxt = NULL;
    return 0;
}

static int job_end(void *job)
{
    ref_job_t *j = job;
    bool cancelled = j->io.stopped && j->io.stopped(j->io.ctx);
    if (!cancelled && j->open && page_end(j)) j->failed = true;
    if (!cancelled && !j->failed && j->pages &&
        (write_raw(j, REF_UEL, sizeof(REF_UEL) - 1) ||
         (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))) j->failed = true;
    int rc = j->failed ? -1 : 0;
    free(j->row); free(j->band); free(j->err_cur); free(j->err_nxt);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)d; (void)label;
    int w = dpi == 300 ? 2480 : 4960;
    int h = dpi == 300 ? 3508 : 7016;
    uint8_t *row = NULL;
    ref_job_t *j = job_begin(d, io, dpi, 0);
    if (!j) return -1;
    row = malloc((size_t)w);
    int rc = row ? page_begin(j, w, h, 1) : -1;
    if (!rc) memset(row, 255, (size_t)w);
    for (int y = 0; !rc && y < h; y++) {
        rc = page_line(j, y, y == h / 2 ? row : NULL);
        if (io->progress && (y & 63) == 63)
            io->progress(io->ctx, y, h);
    }
    if (!rc) rc = page_end(j);
    free(row);
    int end = job_end(j);
    return rc || end ? -1 : 0;
}

const printer_driver_t samsung_m2070_ref_driver = {
    .id = "samsung-m2070-ref",
    .make_model = "Samsung Xpress M2070 (QPDL v2)",
    .usb_mfg = "Samsung", .usb_mdl = "M2070 Series",
    .usb_vid = 0x04e8, .usb_pid = 0x3469,
    .color = false, .scanner = false,
    .resolutions = {300, 600}, .nresolutions = 2,
    .papers = papers, .npapers = 2,
    .margin_left = 423, .margin_right = 423, .margin_top = 423, .margin_bottom = 423,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line,
    .page_end = page_end, .job_end = job_end, .test_page = test_page,
};

// Same verified reference QPDL v2 encoder, separate exact identities for the
// other two target formal profiles. Do not fall through to legacy generic.
const printer_driver_t samsung_ml2160_ref_driver = {
    .id = "samsung-ml2160-ref",
    .make_model = "Samsung ML-2160 Series (QPDL v2)",
    .usb_mfg = "Samsung", .usb_mdl = "ML-2160 Series",
    .usb_vid = 0x04e8, .usb_pid = 0x330f,
    .color = false, .scanner = false,
    .resolutions = {300, 600}, .nresolutions = 2,
    .papers = papers, .npapers = 2,
    .margin_left = 423, .margin_right = 423, .margin_top = 423, .margin_bottom = 423,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line,
    .page_end = page_end, .job_end = job_end, .test_page = test_page,
};

const printer_driver_t samsung_scx3400_ref_driver = {
    .id = "samsung-scx3400-ref",
    .make_model = "Samsung SCX-3400 Series (QPDL v2)",
    .usb_mfg = "Samsung", .usb_mdl = "SCX-3400 Series",
    .usb_vid = 0x04e8, .usb_pid = 0x344f,
    .color = false, .scanner = false,
    .resolutions = {300, 600}, .nresolutions = 2,
    .papers = papers, .npapers = 2,
    .margin_left = 423, .margin_right = 423, .margin_top = 423, .margin_bottom = 423,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line,
    .page_end = page_end, .job_end = job_end, .test_page = test_page,
};
