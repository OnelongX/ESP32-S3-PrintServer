// Generic Epson ESC/P-R (ESC/P Raster) inkjet printer driver.
// Streams REMOTE1 job wrapper + ESCPR job/quality headers + PackBits-RLE RGB lines (dsnd).
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARGIN_HMM 300

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
    {"4x6", "na_index-4x6_4x6in", 10160, 15240},
};

typedef struct {
    printer_io_t io;
    int dpi, paper, paper_w, paper_h, margin, print_w, print_h;
    int src_w, src_h, bpp, next_y, page_no;
    bool open, failed, l1110;
    uint8_t *row_rgb;
    uint8_t *rle_buf;
    size_t row_bytes, rle_cap;
    uint8_t buf[4096];
    size_t used;
} escpr_job_t;

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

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

static int out_flush(escpr_job_t *j)
{
    if (!j->failed && j->used && j->io.write(j->io.ctx, j->buf, j->used) < 0)
        j->failed = true;
    j->used = 0;
    return j->failed ? -1 : 0;
}

static int out_append(escpr_job_t *j, const void *data, size_t size)
{
    if (j->failed)
        return -1;
    const uint8_t *p = data;
    while (size) {
        if (j->used == sizeof(j->buf) && out_flush(j))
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

static int remote1_cmd(escpr_job_t *j, const char cmd[2], const void *data, size_t len)
{
    uint8_t hdr[5];
    hdr[0] = (uint8_t)cmd[0];
    hdr[1] = (uint8_t)cmd[1];
    put_le16(hdr + 2, (uint16_t)(len + 1));
    hdr[4] = 0x00;
    return out_append(j, hdr, sizeof(hdr)) || (len && out_append(j, data, len)) ? -1 : 0;
}

static int escpr_cmd(escpr_job_t *j, uint8_t cls, const char op[4], const void *data, size_t len)
{
    uint8_t hdr[10];
    hdr[0] = 0x1b;
    hdr[1] = cls;
    put_le32(hdr + 2, (uint32_t)len);
    memcpy(hdr + 6, op, 4);
    return out_append(j, hdr, sizeof(hdr)) || (len && out_append(j, data, len)) ? -1 : 0;
}

static bool px3_eq(const uint8_t *a, const uint8_t *b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

// PackBits-style RLE in 3-byte RGB pixel units:
// control 0x00..0x7F => literal (c + 1) pixels; 0x81..0xFF => repeat (257 - c) pixels. Never emits 0x80.
static size_t rle_encode_rgb(const uint8_t *src, int npix, uint8_t *dst)
{
    size_t out = 0;
    for (int x = 0; x < npix;) {
        int max_run = npix - x;
        if (max_run > 128)
            max_run = 128;
        int run = 1;
        const uint8_t *p = src + (size_t)x * 3u;
        while (run < max_run && px3_eq(p, p + (size_t)run * 3u))
            run++;
        if (run >= 2) {
            dst[out++] = (uint8_t)(257 - run);
            dst[out++] = p[0];
            dst[out++] = p[1];
            dst[out++] = p[2];
            x += run;
        } else {
            int lit = 1;
            while (lit < max_run) {
                const uint8_t *q = src + (size_t)(x + lit) * 3u;
                if (x + lit + 1 < npix && px3_eq(q, q + 3))
                    break;
                lit++;
            }
            dst[out++] = (uint8_t)(lit - 1);
            memcpy(dst + out, p, (size_t)lit * 3u);
            out += (size_t)lit * 3u;
            x += lit;
        }
    }
    return out;
}

static bool row_all_white(const uint8_t *buf, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (buf[i] != 0xff)
            return false;
    return true;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    escpr_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->l1110 = !strcmp(d->id, "epson-l1110-escpr");
    j->paper_w = (d->papers[paper].width * dpi + 2539) / 2540;
    j->paper_h = (d->papers[paper].height * dpi + 2539) / 2540;
    j->margin = (MARGIN_HMM * dpi) / 2540;
    // ESC/P-R L1110 Series uses the same 360 dpi engine grid for both
    // 300 dpi mobile jobs and native raster. A4 matches the Epson PPD output.
    if (j->l1110) {
        j->paper_w = paper == 0 ? 2976 : 3060;
        j->paper_h = paper == 0 ? 4209 : 3960;
        j->margin = 42;
    }
    j->print_w = j->paper_w - 2 * j->margin;
    j->print_h = j->paper_h - 2 * j->margin;
    if (j->print_w < 1 || j->print_h < 1 || (size_t)j->print_w * 3u > 0xFFFFu) {
        free(j);
        return NULL;
    }

    j->row_bytes = (size_t)j->print_w * 3u;
    j->rle_cap = j->row_bytes + ((size_t)j->print_w / 128u + 4u) * 2u;
    j->row_rgb = malloc(j->row_bytes);
    j->rle_buf = malloc(j->rle_cap);
    if (!j->row_rgb || !j->rle_buf) {
        free(j->row_rgb);
        free(j->rle_buf);
        free(j);
        return NULL;
    }

    static const char ejl_exit[] = "\x00\x00\x00\x1b\x01@EJL 1284.4\n@EJL     \n";
    static const uint8_t esc_init[2] = {0x1b, '@'};
    static const char remote_enter[] = "\x1b(R\x08\x00\x00REMOTE1";
    static const uint8_t remote_exit[4] = {0x1b, 0x00, 0x00, 0x00};
    // ESC ( R, little-endian length 6, NUL + ESCPR. Keep 'E' out of any hex escape.
    static const uint8_t escpr_enter[] = {0x1b, '(', 'R', 6, 0, 0, 'E', 'S', 'C', 'P', 'R'};
    static const uint8_t js_data[3] = {0x00, 0x00, 0x00};
    static const char jh_data[] = "\x00\x00\x00\x00\x01" "AirPrint";
    static const uint8_t hd_data[2] = {0x03, 0x04};
    static const uint8_t pp_data[2] = {0x01, 0xff};

    uint8_t setq[9] = {0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint8_t setj[22];
    put_be32(setj + 0, (uint32_t)j->paper_w);
    put_be32(setj + 4, (uint32_t)j->paper_h);
    put_be16(setj + 8, (uint16_t)j->margin);
    put_be16(setj + 10, (uint16_t)j->margin);
    put_be32(setj + 12, (uint32_t)j->print_w);
    put_be32(setj + 16, (uint32_t)j->print_h);
    setj[20] = (j->l1110 || dpi == 360) ? 0 : 2;
    setj[21] = 0; // bidirectional

    static const uint8_t us5[] = {5, 0}, us8[] = {8, 0}, seti[10] = {0};
    if (out_append(j, ejl_exit, sizeof(ejl_exit) - 1) || out_append(j, esc_init, sizeof(esc_init)) ||
        out_append(j, remote_enter, sizeof(remote_enter) - 1) ||
        remote1_cmd(j, "JS", js_data, sizeof(js_data)) ||
        remote1_cmd(j, "JH", jh_data, sizeof(jh_data) - 1) ||
        remote1_cmd(j, "HD", hd_data, sizeof(hd_data)) ||
        remote1_cmd(j, "PP", pp_data, sizeof(pp_data)) ||
        (j->l1110 && (remote1_cmd(j, "US", us5, sizeof us5) || remote1_cmd(j, "US", us8, sizeof us8))) ||
        out_append(j, remote_exit, sizeof(remote_exit)) ||
        out_append(j, escpr_enter, sizeof(escpr_enter)) ||
        escpr_cmd(j, 'q', "setq", setq, sizeof(setq)) ||
        (j->l1110 && escpr_cmd(j, 'q', "seti", seti, sizeof seti)) ||
        escpr_cmd(j, 'j', "setj", setj, sizeof(setj))) {
        free(j->row_rgb);
        free(j->rle_buf);
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    escpr_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    j->page_no++;
    uint8_t pnum = (uint8_t)(j->page_no > 99 ? 99 : j->page_no);
    if (j->l1110) pnum = 0;
    if (escpr_cmd(j, 'p', "sttp", NULL, 0) || escpr_cmd(j, 'p', "setn", &pnum, 1))
        return -1;
    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    escpr_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    int first = y, end = y + 1;
    if (j->l1110 && j->dpi == 300) {
        first = (y * 6 + 4) / 5;
        end = ((y + 1) * 6 + 4) / 5;
    }
    if (!px || end <= j->margin || first >= j->margin + j->print_h)
        return 0;
    if (first < j->margin) first = j->margin;
    if (end > j->margin + j->print_h) end = j->margin + j->print_h;

    memset(j->row_rgb, 0xff, j->row_bytes);
    if (j->l1110 && j->dpi == 300) {
        for (int x = 0; x < j->print_w; ++x) {
            int sx = (x + j->margin) * 5 / 6;
            if (sx >= j->src_w) break;
            if (j->bpp == 3) memcpy(j->row_rgb + 3*x, px + 3*sx, 3);
            else memset(j->row_rgb + 3*x, px[sx], 3);
        }
    } else if (j->src_w > j->margin) {
        int copy_w = j->src_w - j->margin;
        if (copy_w > j->print_w)
            copy_w = j->print_w;
        if (j->bpp == 3) {
            memcpy(j->row_rgb, px + (size_t)j->margin * 3u, (size_t)copy_w * 3u);
        } else {
            const uint8_t *s = px + j->margin;
            for (int x = 0; x < copy_w; x++) {
                uint8_t g = s[x];
                j->row_rgb[x * 3 + 0] = g;
                j->row_rgb[x * 3 + 1] = g;
                j->row_rgb[x * 3 + 2] = g;
            }
        }
    }
    if (row_all_white(j->row_rgb, j->row_bytes))
        return 0;

    size_t rle_len = rle_encode_rgb(j->row_rgb, j->print_w, j->rle_buf);
    bool use_rle = (rle_len < j->row_bytes && rle_len <= 0xFFFFu);
    const uint8_t *payload = use_rle ? j->rle_buf : j->row_rgb;
    size_t plen = use_rle ? rle_len : j->row_bytes;

    uint8_t dsnd_hdr[17];
    dsnd_hdr[0] = 0x1b;
    dsnd_hdr[1] = 'd';
    put_le32(dsnd_hdr + 2, (uint32_t)(7 + plen));
    memcpy(dsnd_hdr + 6, "dsnd", 4);
    put_be16(dsnd_hdr + 10, 0);

    dsnd_hdr[14] = use_rle ? 1 : 0;
    put_be16(dsnd_hdr + 15, (uint16_t)plen);

    for (int row = first; row < end; ++row) {
        put_be16(dsnd_hdr + 12, (uint16_t)(row - j->margin));
        if (out_append(j, dsnd_hdr, sizeof dsnd_hdr) || out_append(j, payload, plen))
            return -1;
    }
    return 0;
}

static int page_end(void *job)
{
    escpr_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    uint8_t rem = 0x00;
    j->open = false;
    return escpr_cmd(j, 'p', "endp", &rem, 1);
}

static int job_end(void *job)
{
    escpr_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed && j->page_no > 0) {
        static const uint8_t esc_init[2] = {0x1b, '@'};
        static const char remote_enter[] = "\x1b(R\x08\x00\x00REMOTE1";
        static const uint8_t remote_exit[4] = {0x1b, 0x00, 0x00, 0x00};
        if (escpr_cmd(j, 'j', "endj", NULL, 0) || out_append(j, esc_init, sizeof(esc_init)) ||
            out_append(j, remote_enter, sizeof(remote_enter) - 1) ||
            (!j->l1110 && remote1_cmd(j, "LD", NULL, 0)) || remote1_cmd(j, "JE", NULL, 0) ||
            out_append(j, remote_exit, sizeof(remote_exit)) || out_flush(j) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    free(j->row_rgb);
    free(j->rle_buf);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = (d->papers[0].width * dpi + 2539) / 2540;
    int h = (d->papers[0].height * dpi + 2539) / 2540;
    uint8_t *row = malloc((size_t)w * 3u);
    if (!row)
        return -1;
    void *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = page_begin(j, w, h, 3);
    for (int y = 0; y < h && !rc; y++) {
        const uint8_t *px = NULL;
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 0xff, (size_t)w * 3u);
            for (int x = w / 8; x < w - w / 8; x++) {
                uint8_t r = 255, g = 255, b = 255;
                if (y < h / 4 + 10 || y >= 3 * h / 4 - 10 || x < w / 8 + 10 || x >= w - w / 8 - 10) {
                    r = g = b = 0;
                } else if (y > h / 2 && y < h / 2 + dpi / 3) {
                    r = (uint8_t)((x - w / 8) * 255 / (w - 2 * (w / 8)));
                    g = 64;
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

const printer_driver_t epson_l1110_driver = {
    .id = "epson-l1110-escpr",
    .make_model = "Epson L1110 Series (ESC/P-R)",
    .usb_mfg = "EPSON", .usb_mdl = "L1110 Series",
    .color = true, .resolutions = {300, 360}, .nresolutions = 2,
    .papers = papers, .npapers = 2,
    .margin_left = MARGIN_HMM, .margin_right = MARGIN_HMM,
    .margin_top = MARGIN_HMM, .margin_bottom = MARGIN_HMM,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line,
    .page_end = page_end, .job_end = job_end, .test_page = test_page,
};

const printer_driver_t epson_escpr_driver = {
    .id = "epson-escpr",
    .make_model = "Epson ESC/P-R Inkjet",
    .usb_mfg = "EPSON",
    .usb_mdl = "ESC/P-R Inkjet",
    .color = true,
    .scanner = false,
    .resolutions = {300, 360},
    .nresolutions = 2,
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
