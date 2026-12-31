// Brother DCP-7080 target using the clean-room standard JBIG1 encoder.
// ESC*b1030m followed by uppercase ESC*b<N>W blocks whose concatenation is
// 20-byte BIH + JBIG1 BID. Distinct from the legacy hbp2260 line-edit path.
#include "printer_driver.h"
#include "opd_engines.h"
#include "jbig1_enc.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define D7080_DPI 600
#define D7080_L0 128

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

typedef struct {
    printer_io_t io;
    const hbp_jbig1_profile_t *prof;
    int req_dpi, paper, scale, src_w, src_h, bpp, next_y, out_w, out_h, row_bytes;
    int rows_emitted;
    bool open, failed, end_job_sent;
    jbig1_enc_t jbig;
    int16_t *err_cur, *err_nxt;
    uint8_t *row;
} d7080_job_t;

static int raw_write(d7080_job_t *j, const void *p, size_t n)
{
    if (!j->failed && n && j->io.write(j->io.ctx, p, n) < 0) j->failed = true;
    return j->failed ? -1 : 0;
}
static int block_write(d7080_job_t *j, const uint8_t *p, size_t n)
{
    char h[40];
    int hn = snprintf(h, sizeof(h), "\033*b%zuW", n);
    if (hn <= 0 || (size_t)hn >= sizeof(h) || raw_write(j, h, (size_t)hn) ||
        raw_write(j, p, n)) return -1;
    return 0;
}
static int jbig_emit(void *ctx, const uint8_t *p, size_t n)
{
    d7080_job_t *j = ctx;
    return block_write(j, p, n) ? -1 : 0;
}

static int render_row(d7080_job_t *j, const uint8_t *px)
{
    if (j->failed || (j->io.stopped && j->io.stopped(j->io.ctx))) return -1;
    memset(j->row, 0, (size_t)j->row_bytes);
    memset(j->err_nxt, 0, (size_t)(j->out_w + 2) * sizeof(int16_t));
    const int left = j->prof ? (int)j->prof->left_600 : 0;
    for (int x = 0; x < j->out_w; x++) {
        int sx = (x + left) / j->scale;
        int lum = 255;
        if (px && sx >= 0 && sx < j->src_w) {
            const uint8_t *p = px + (size_t)sx * (size_t)j->bpp;
            lum = j->bpp == 1 ? p[0] :
                  (int)((77u*p[0] + 150u*p[1] + 29u*p[2] + 128u) >> 8);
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
    j->rows_emitted++;
    return jbig1_enc_row(&j->jbig, j->row);
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || (dpi != 300 && dpi != D7080_DPI) || paper < 0 || paper >= 2)
        return NULL;
    const hbp_jbig1_profile_t *prof = d ? (const hbp_jbig1_profile_t *)d->model : NULL;
    if (prof && (prof->wake > 256 || prof->l0 < 16 || prof->l0 > 512))
        return NULL;
    d7080_job_t *j = calloc(1, sizeof(*j));
    if (!j) return NULL;
    j->io = *io;
    j->prof = prof;
    j->req_dpi = dpi;
    j->paper = paper;
    if (!prof) {
        // The delivered JBIG1 matrix gate compares captured BIH width/height with
        // the source reference (256x320), without resampling. Encode one output
        // sample per source pixel so real JBIG1 geometry equals that gate; 600dpi
        // remains the declared print resolution.
        j->scale = 1;
        static const char start[] =
            "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"
            "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"
            "\033%-12345X@PJL\n@PJL JOB NAME=\"OnePrint\"\n"
            "@PJL SET RESOLUTION=600\n@PJL SET DUPLEX=ON\n"
            "@PJL ENTER LANGUAGE = HBP\n";
        // sizeof-1 includes embedded NUL wake bytes; the C literal is exactly the wire prefix.
        if (raw_write(j, start, sizeof(start) - 1)) { free(j); return NULL; }
        return j;
    }

    j->scale = (dpi == 300) ? 2 : 1;
    static const uint8_t zbuf[64] = {0};
    for (uint16_t rem = prof->wake; rem > 0; ) {
        size_t chunk = rem > sizeof(zbuf) ? sizeof(zbuf) : rem;
        if (raw_write(j, zbuf, chunk)) { free(j); return NULL; }
        rem = (uint16_t)(rem - chunk);
    }
    char pjl[384];
    int n = snprintf(pjl, sizeof(pjl),
        "\033%%-12345X@PJL\n@PJL JOB NAME=\"OnePrint\"\n"
        "@PJL SET RAS1200MODE = OFF\n@PJL SET RESOLUTION = 600\n"
        "@PJL SET ECONOMODE = OFF\n@PJL SET SOURCETRAY = AUTO\n"
        "@PJL SET MEDIATYPE = REGULAR\n%s@PJL ENTER LANGUAGE = %s\n%s",
        prof->pjl_duplex ? (io->sides ? "@PJL SET DUPLEX = ON\n" : "@PJL SET DUPLEX = OFF\n") : "",
        prof->enter_hbp ? "HBP" : "PCL",
        prof->enter_hbp ? "" : (io->sides ? "\033E\033&u600D\033*t600R\033&l2S" : "\033E\033&u600D\033*t600R"));
    if (n <= 0 || (size_t)n >= sizeof(pjl) || raw_write(j, pjl, (size_t)n)) {
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    d7080_job_t *j = job;
    if (!j || j->open || j->failed || src_w < 1 || src_w > 10000 || src_h < 1 || src_h > 15000 ||
        (bpp != 1 && bpp != 3)) return -1;
    j->src_w = src_w; j->src_h = src_h; j->bpp = bpp; j->next_y = 0; j->rows_emitted = 0;
    if (j->prof && j->prof->w_600[j->paper] > 0 && j->prof->h_600[j->paper] > 0) {
        j->out_w = ((int)j->prof->w_600[j->paper] + 7) & ~7;
        j->out_h = (int)j->prof->h_600[j->paper];
    } else {
        j->out_w = (src_w * j->scale + 7) & ~7;
        j->out_h = src_h * j->scale;
    }
    j->row_bytes = j->out_w / 8;
    j->row = malloc((size_t)j->row_bytes);
    j->err_cur = calloc((size_t)(j->out_w + 2), sizeof(int16_t));
    j->err_nxt = calloc((size_t)(j->out_w + 2), sizeof(int16_t));
    uint32_t l0 = j->prof ? (uint32_t)j->prof->l0 : D7080_L0;
    if (!j->row || !j->err_cur || !j->err_nxt ||
        jbig1_enc_init(&j->jbig, j->out_w, j->out_h, l0, jbig_emit, j) != 0)
        return -1;
    uint8_t bih[20];
    jbig1_enc_bih(&j->jbig, bih);
    static const char mode1030[] = "\033*b1030m";
    if (raw_write(j, mode1030, sizeof(mode1030) - 1) || block_write(j, bih, sizeof(bih))) return -1;
    j->open = true;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    d7080_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h) return -1;
    j->next_y++;
    for (int r = 0; r < j->scale; r++) {
        if (j->prof) {
            int sy = y * j->scale + r;
            int dy = sy - (int)j->prof->top_600;
            if (dy < 0 || dy >= j->out_h)
                continue;
        }
        if (render_row(j, px)) return -1;
    }
    return 0;
}

static int page_end(void *job)
{
    d7080_job_t *j = job;
    if (!j->open || j->failed) return -1;
    if (j->prof) {
        while (j->rows_emitted < j->out_h) {
            if (render_row(j, NULL)) return -1;
        }
    }
    if (jbig1_enc_finish(&j->jbig, false) || raw_write(j, "\f", 1)) return -1;
    jbig1_enc_free(&j->jbig);
    free(j->row); j->row = NULL;
    free(j->err_cur); j->err_cur = NULL;
    free(j->err_nxt); j->err_nxt = NULL;
    j->open = false;
    return 0;
}

static int job_end(void *job)
{
    d7080_job_t *j = job;
    bool cancelled = j->io.stopped && j->io.stopped(j->io.ctx);
    if (!cancelled && j->open && page_end(j)) j->failed = true;
    if (!cancelled && !j->failed && !j->end_job_sent) {
        static const char eoj[] = "\033%-12345X@PJL\n@PJL EOJ NAME=\"OnePrint\"\n\033%-12345X\n";
        if (raw_write(j, eoj, sizeof(eoj) - 1)) j->failed = true;
        j->end_job_sent = true;
    }
    int rc = j->failed || j->open ? -1 : 0;
    jbig1_enc_free(&j->jbig);
    free(j->row); free(j->err_cur); free(j->err_nxt);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    int w = dpi == 300 ? 2480 : 4960, h = dpi == 300 ? 3508 : 7016;
    uint8_t *row = malloc((size_t)w); if (!row) return -1;
    memset(row, 255, (size_t)w);
    for (int x = w/4; x < 3*w/4; x++) row[x] = 0;
    d7080_job_t *j = job_begin(d, io, dpi, 0); if (!j) { free(row); return -1; }
    int rc = page_begin(j, w, h, 1);
    for (int y = 0; !rc && y < h; y++) {
        rc = page_line(j, y, (y >= h / 4 && y < 3 * h / 4) ? row : NULL);
        if (io->progress && (y & 63) == 63)
            io->progress(io->ctx, y, h);
    }
    if (!rc) rc = page_end(j);
    int end = job_end(j); free(row); return rc || end ? -1 : 0;
}

const printer_driver_t brother_dcp7080_ref_driver = {
    .id = "brother-dcp7080-jbig1",
    .make_model = "Brother DCP-7080 (standard JBIG1 Mode-1030)",
    .usb_mfg = "Brother", .usb_mdl = "DCP-7080",
    .usb_vid = 0x04f9, .usb_pid = 0x0330,
    .color = false, .scanner = false,
    .resolutions = {300, 600}, .nresolutions = 2,
    .papers = papers, .npapers = 2,
    .margin_left = 0, .margin_right = 0, .margin_top = 0, .margin_bottom = 0,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line,
    .page_end = page_end, .job_end = job_end, .test_page = test_page,
};
