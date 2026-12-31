// Epson ESC/P2 (ESCPL2,BDC,D4) 4-color CMYK streaming inkjet printer driver.
// Targets legacy Epson L-series inkjets without ESC/P-R (L130/L132/L220/L222/
// L310/L313/L360/L365 and generic CMD:ESCPL2 printers).
// Uses constant O(row) RAM, IEEE 1284.4 D4 exit framing, printer MicroWeave
// (ESC (i 1), 4x4 Bayer ordered CMYK halftoning with GCR, and PackBits-RLE ESC i
// color planes (0=K, 1=M, 2=C, 4=Y).
#include "printer_driver.h"
#include "opd_engines.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARGIN_HMM 300

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
    {"4x6", "na_index-4x6_4x6in", 10160, 15240},
};

// Standard 4x4 Bayer ordered-dither threshold matrix (0..15 mapped to 1..255).
static const uint8_t bayer4[4][4] = {
    {  8, 136,  40, 168},
    {200,  72, 232, 104},
    { 56, 184,  24, 152},
    {248, 120, 216,  88},
};

// Plane emission order matching Epson ESC i color indices (1, 4, or 6 channels).
static const uint8_t plane_color[6] = {
    0x00, // Black (K)
    0x01, // Magenta (M)
    0x02, // Cyan (C)
    0x04, // Yellow (Y)
    0x11, // Light Magenta (m) - 6-color photo (L800/L805/L1800/R230)
    0x12, // Light Cyan (c)
};

static const escp2_profile_t default_escp2_profile = {
    .channels = 4,
    .microweave = 1,
    .dot_size = 0,
    .esc_k_mode = 0,
    .d4_exit = 1,
    .margin_hmm = MARGIN_HMM,
};

typedef struct {
    printer_io_t io;
    escp2_profile_t prof;
    int in_dpi, dpi, paper, paper_w, paper_h, margin, print_w, print_h;
    int src_w, src_h, bpp, next_y, last_emitted_y, page_no;
    size_t row_bytes, rle_cap;
    bool open, failed;
    uint8_t *planes[6];
    uint8_t *rle_buf;
    uint8_t buf[4096];
    size_t used;
} escp2_job_t;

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

static int out_flush(escp2_job_t *j)
{
    if (!j->failed && j->used && j->io.write(j->io.ctx, j->buf, j->used) < 0)
        j->failed = true;
    j->used = 0;
    return j->failed ? -1 : 0;
}

static int out_append(escp2_job_t *j, const void *data, size_t size)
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

static int esc_paren(escp2_job_t *j, uint8_t cmd, const void *args, uint16_t len)
{
    // Format: ESC '(' cmd <len_lo> <len_hi> <args...>
    uint8_t full[5] = {0x1b, '(', cmd, (uint8_t)len, (uint8_t)(len >> 8)};
    return out_append(j, full, sizeof(full)) || (len && out_append(j, args, len)) ? -1 : 0;
}

// TIFF PackBits RLE encoder (ESC i COMPRESS=1).
static size_t packbits_encode(const uint8_t *src, size_t len, uint8_t *dst)
{
    size_t out = 0, i = 0;
    while (i < len) {
        size_t max_run = len - i;
        if (max_run > 128)
            max_run = 128;
        size_t run = 1;
        while (run < max_run && src[i + run] == src[i])
            run++;
        if (run >= 3) {
            dst[out++] = (uint8_t)(257u - run);
            dst[out++] = src[i];
            i += run;
        } else {
            size_t lit = 1;
            while (lit < max_run) {
                if (i + lit + 2 < len && src[i + lit] == src[i + lit + 1] &&
                    src[i + lit] == src[i + lit + 2])
                    break;
                lit++;
            }
            dst[out++] = (uint8_t)(lit - 1u);
            memcpy(dst + out, src + i, lit);
            out += lit;
            i += lit;
        }
    }
    return out;
}

static bool plane_empty(const uint8_t *buf, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (buf[i])
            return false;
    return true;
}

static int emit_page_setup(escp2_job_t *j)
{
    const uint8_t esc_init[2] = {0x1b, '@'};
    const uint8_t gfx_on[1] = {0x01};
    const uint8_t unit_val = (uint8_t)(1440 / j->dpi); // 4 at 360 dpi, 2 at 720 dpi
    uint8_t units[5] = {unit_val, unit_val, unit_val, 0, 0};
    put_le16(units + 3, 1440);

    const uint8_t color_mode[2] = {0x00, j->prof.channels == 1 && !j->prof.esc_k_mode ? 0x01 : j->prof.esc_k_mode};
    const uint8_t microweave[1] = {j->prof.microweave};
    const uint8_t dotsize[2] = {0x00, j->prof.dot_size};

    uint8_t page_len[4];
    put_le32(page_len, (uint32_t)j->paper_h);

    uint8_t margins[8];
    put_le32(margins + 0, (uint32_t)j->margin);
    put_le32(margins + 4, (uint32_t)j->print_h);

    uint8_t paper_dim[8];
    put_le32(paper_dim + 0, (uint32_t)j->paper_w);
    put_le32(paper_dim + 4, (uint32_t)j->print_h);

    uint8_t spacing[4];
    put_le16(spacing + 0, 14400);
    spacing[2] = (uint8_t)(14400 / j->dpi); // 40 at 360 dpi, 20 at 720 dpi
    spacing[3] = (uint8_t)(14400 / j->dpi);

    uint8_t vpos[4];
    put_le32(vpos, 0);

    return out_append(j, esc_init, sizeof(esc_init)) ||
           esc_paren(j, 'G', gfx_on, sizeof(gfx_on)) ||
           esc_paren(j, 'U', units, sizeof(units)) ||
           esc_paren(j, 'K', color_mode, sizeof(color_mode)) ||
           esc_paren(j, 'i', microweave, sizeof(microweave)) ||
           esc_paren(j, 'e', dotsize, sizeof(dotsize)) ||
           esc_paren(j, 'C', page_len, sizeof(page_len)) ||
           esc_paren(j, 'c', margins, sizeof(margins)) ||
           esc_paren(j, 'S', paper_dim, sizeof(paper_dim)) ||
           esc_paren(j, 'D', spacing, sizeof(spacing)) ||
           esc_paren(j, 'V', vpos, sizeof(vpos))
               ? -1
               : 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    const escp2_profile_t *prof = d->model ? (const escp2_profile_t *)d->model : &default_escp2_profile;
    if (prof->channels != 1 && prof->channels != 4 && prof->channels != 6)
        return NULL;
    escp2_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    // ESC/P2 base unit is 1440 dpi (360 = /4, 720 = /2). Resample 300 -> 360
    // and 600 -> 720 (exact 6:5 ratio) so AirPrint, Mopria, Workbench and
    // remote print clients that require 300/600 dpi work natively.
    int hw_dpi = dpi == 300 ? 360 : dpi == 600 ? 720 : dpi;
    j->io = *io;
    j->prof = *prof;
    j->in_dpi = dpi;
    j->dpi = hw_dpi;
    j->paper = paper;
    j->paper_w = (d->papers[paper].width * hw_dpi + 2539) / 2540;
    j->paper_h = (d->papers[paper].height * hw_dpi + 2539) / 2540;
    j->margin = ((int)prof->margin_hmm * hw_dpi) / 2540;
    j->print_w = j->paper_w - 2 * j->margin;
    j->print_h = j->paper_h - 2 * j->margin;
    if (j->print_w < 1 || j->print_h < 1 || j->print_w > 16384) {
        free(j);
        return NULL;
    }

    j->row_bytes = (size_t)(j->print_w + 7) / 8u;
    j->rle_cap = j->row_bytes + (j->row_bytes / 128u) + 8u;
    for (int p = 0; p < (int)j->prof.channels; p++) {
        j->planes[p] = malloc(j->row_bytes);
        if (!j->planes[p])
            goto oom;
    }
    j->rle_buf = malloc(j->rle_cap);
    if (!j->rle_buf)
        goto oom;

    // Exit IEEE 1284.4 (D4) packet mode before raw ESC/P2 commands.
    if (j->prof.d4_exit) {
        static const char ejl_exit[] = "\x00\x00\x00\x1b\x01@EJL 1284.4\n@EJL     \n";
        if (out_append(j, ejl_exit, sizeof(ejl_exit) - 1))
            goto oom;
    }
    return j;

oom:
    for (int p = 0; p < 6; p++)
        free(j->planes[p]);
    free(j->rle_buf);
    free(j);
    return NULL;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    escp2_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 ||
        (bpp != 1 && bpp != 3))
        return -1;
    if (emit_page_setup(j))
        return -1;
    j->page_no++;
    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->last_emitted_y = 0;
    return 0;
}

static int emit_esc_i_plane(escp2_job_t *j, uint8_t color, const uint8_t *plane)
{
    size_t rle_len = packbits_encode(plane, j->row_bytes, j->rle_buf);
    bool use_rle = (rle_len < j->row_bytes);
    const uint8_t *data = use_rle ? j->rle_buf : plane;
    size_t dlen = use_rle ? rle_len : j->row_bytes;

    // ESC 'i' <color> <compress> <bits=1> <bytes_le16> <lines_le16=1> <data...> CR
    uint8_t hdr[9] = {0x1b, 'i', color, use_rle ? 1 : 0, 1, 0, 0, 1, 0};
    put_le16(hdr + 5, (uint16_t)j->row_bytes);
    const uint8_t cr = 0x0d;
    return out_append(j, hdr, sizeof(hdr)) || out_append(j, data, dlen) || out_append(j, &cr, 1)
               ? -1
               : 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    escp2_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    bool scale65 = j->in_dpi != j->dpi;
    int first = scale65 ? (y * 6 + 4) / 5 : y;
    int end = scale65 ? ((y + 1) * 6 + 4) / 5 : y + 1;
    if (!px || end <= j->margin || first >= j->margin + j->print_h)
        return 0;
    if (first < j->margin)
        first = j->margin;
    if (end > j->margin + j->print_h)
        end = j->margin + j->print_h;

    int copy_w;
    if (scale65) {
        copy_w = j->print_w;
    } else {
        copy_w = j->src_w > j->margin ? j->src_w - j->margin : 0;
        if (copy_w > j->print_w)
            copy_w = j->print_w;
    }
    if (copy_w <= 0)
        return 0;

    const int nch = (int)j->prof.channels;
    for (int hy = first; hy < end; hy++) {
        for (int p = 0; p < nch; p++)
            memset(j->planes[p], 0, j->row_bytes);

        int py = hy - j->margin;
        const uint8_t *bayer_row = bayer4[py & 3];
        const uint8_t *bayer_row_l = bayer4[(py + 2) & 3];
        bool any_ink = false;

        for (int x = 0; x < copy_w; x++) {
            int sx = scale65 ? ((x + j->margin) * 5) / 6 : (j->margin + x);
            if (sx >= j->src_w)
                break;
            uint8_t r, g, b;
            if (j->bpp == 3) {
                const uint8_t *s = px + (size_t)sx * 3u;
                r = s[0];
                g = s[1];
                b = s[2];
            } else {
                r = g = b = px[sx];
            }
            if ((r & g & b) == 0xffu)
                continue;

            uint8_t thr = bayer_row[x & 3];
            uint8_t mask = (uint8_t)(0x80u >> (x & 7));
            size_t idx = (size_t)x >> 3;

            if (nch == 1) {
                uint8_t lum = j->bpp == 1 ? r : (uint8_t)((77u * r + 150u * g + 29u * b + 128u) >> 8);
                uint8_t k = (uint8_t)(255u - lum);
                if (k >= thr) { j->planes[0][idx] |= mask; any_ink = true; }
                continue;
            }

            // Convert RGB -> CMYK with full GCR under-color removal.
            uint8_t c = (uint8_t)(255u - r);
            uint8_t m = (uint8_t)(255u - g);
            uint8_t yv = (uint8_t)(255u - b);
            uint8_t k = c < m ? c : m;
            if (yv < k)
                k = yv;
            c = (uint8_t)(c - k);
            m = (uint8_t)(m - k);
            yv = (uint8_t)(yv - k);

            if (nch == 4) {
                if (k >= thr)  { j->planes[0][idx] |= mask; any_ink = true; }
                if (m >= thr)  { j->planes[1][idx] |= mask; any_ink = true; }
                if (c >= thr)  { j->planes[2][idx] |= mask; any_ink = true; }
                if (yv >= thr) { j->planes[3][idx] |= mask; any_ink = true; }
            } else {
                // 6-color CcMmYK split: highlights use Light C/M, deep tones transition to Dark C/M.
                uint8_t dc = c <= 128u ? 0u : (c == 255u ? 255u : (uint8_t)((c - 128u) * 2u));
                uint8_t lc = c <= 128u ? (c == 128u ? 255u : (uint8_t)(c * 2u)) : (uint8_t)((255u - c) * 2u);
                uint8_t dm = m <= 128u ? 0u : (m == 255u ? 255u : (uint8_t)((m - 128u) * 2u));
                uint8_t lm = m <= 128u ? (m == 128u ? 255u : (uint8_t)(m * 2u)) : (uint8_t)((255u - m) * 2u);
                uint8_t thr_l = bayer_row_l[(x + 2) & 3];

                if (k  >= thr)   { j->planes[0][idx] |= mask; any_ink = true; }
                if (dm >= thr)   { j->planes[1][idx] |= mask; any_ink = true; }
                if (dc >= thr)   { j->planes[2][idx] |= mask; any_ink = true; }
                if (yv >= thr)   { j->planes[3][idx] |= mask; any_ink = true; }
                if (lm >= thr_l) { j->planes[4][idx] |= mask; any_ink = true; }
                if (lc >= thr_l) { j->planes[5][idx] |= mask; any_ink = true; }
            }
        }

        if (!any_ink)
            continue;

        int skip = py - j->last_emitted_y;
        if (skip > 0) {
            uint8_t adv[4];
            put_le32(adv, (uint32_t)skip);
            if (esc_paren(j, 'v', adv, sizeof(adv)))
                return -1;
            j->last_emitted_y = py;
        }

        for (int p = 0; p < nch; p++) {
            if (plane_empty(j->planes[p], j->row_bytes))
                continue;
            if (emit_esc_i_plane(j, plane_color[p], j->planes[p]))
                return -1;
        }
    }
    return 0;
}

static int page_end(void *job)
{
    escp2_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    j->open = false;
    const uint8_t ff = 0x0c;
    return out_append(j, &ff, 1);
}

static int job_end(void *job)
{
    escp2_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed && j->page_no > 0) {
        const uint8_t esc_init[2] = {0x1b, '@'};
        if (out_append(j, esc_init, sizeof(esc_init)) || out_flush(j) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    for (int p = 0; p < 6; p++)
        free(j->planes[p]);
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
                if (y < h / 4 + 8 || y >= 3 * h / 4 - 8 || x < w / 8 + 8 || x >= w - w / 8 - 8) {
                    r = g = b = 0;
                } else if (y > h / 2 && y < h / 2 + dpi / 4) {
                    int span = w - 2 * (w / 8);
                    int pos = x - w / 8;
                    if (pos < span / 3)      { r = 0; g = 255; b = 255; }   // Cyan
                    else if (pos < 2*span/3) { r = 255; g = 0; b = 255; }   // Magenta
                    else                     { r = 255; g = 255; b = 0; }   // Yellow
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

const printer_driver_t epson_escp2_driver = {
    .id = "epson-escp2",
    .make_model = "Epson ESC/P2 Inkjet",
    .usb_mfg = "EPSON",
    .usb_mdl = "ESC/P2 Inkjet",
    .color = true,
    .scanner = false,
    .duplex = DUPLEX_NONE,
    .resolutions = {300, 360, 600, 720},
    .nresolutions = 4,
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
