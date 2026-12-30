// Clean-room MIT Samsung/Xerox/Dell Color QPDL (SPL-C) raster printer driver.
// Supports four wire generations aligned with SpliX (color-v1/v2/v3) and foo2qpdl (-z0..-z3):
//   color1   (0x11)  QPDL v1 128-row column-major 4-plane bands (CLP-500/510/550, Phaser 6100)
//   color2   (0x13)  QPDL v2 full-plane JBIG1 in <=512 KiB chunks (CLP-200/300/600, CLX-216x/2170/3160, Phaser 6110)
//   color5   (0x15)  QPDL v5 128-row banded JBIG1 (CLP-310/315/320/325/610, CLX-317x/318x, Dell 1230c/1235cn)
//   color620 (0x15)  QPDL v5 128-row banded JBIG1 + 0x14 0x10 trailer (CLP-360/365/620)
#include "printer_driver.h"
#include "jbig1_enc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define QPDLC_DPI 600
#define QPDLC_BAND_H 128
#define QPDLC_PKT_MAX 0x80000u
#define UEL "\033%-12345X"

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const uint8_t qpdl_paper_code[] = {2, 0};
static const uint16_t paper_w300[] = {2480, 2550};
static const uint16_t paper_h300[] = {3509, 3300};
static const int sheet_w[] = {4960, 5100};
static const int sheet_h[] = {7016, 6600};

enum qpdlc_mode {
    QPDLC_V1_0X11,
    QPDLC_V2_0X13,
    QPDLC_V5_0X15,
    QPDLC_V5_620,
};

typedef struct {
    enum qpdlc_mode mode;
    uint8_t left, top;
    uint16_t row_bytes[2];      // A4, Letter
    uint16_t active_w[2];       // printable width in dots (<= row_bytes * 8)
    uint16_t active_h[2];       // printable height in dots
} qpdlc_spec_t;

// SpliX color-v1: HWMargins 10.75/15 pt -> 96/125 dots; band width = 4960 (620 B) / 5104 (638 B).
static const qpdlc_spec_t spec_v1 = {
    QPDLC_V1_0X11, 96, 125, {620, 638}, {4768, 4908}, {6766, 6350},
};
// foo2qpdl -z0/-z1 & SpliX color-v2: 600 dpi clip 72/80 x 100/100; padded width % 256 == 0 (4864 / 5120).
static const qpdlc_spec_t spec_v2 = {
    QPDLC_V2_0X13, 72, 100, {608, 640}, {4808, 4948}, {6816, 6400},
};
// foo2qpdl -z2 & SpliX color-v3: 128-row banded JBIG1, padded width 4864 (608 B) / 5120 (640 B).
static const qpdlc_spec_t spec_v5 = {
    QPDLC_V5_0X15, 72, 100, {608, 640}, {4808, 4948}, {6816, 6400},
};
// foo2qpdl -z3 (CLP-360/365/620): same banded JBIG1 + BITSPERPIXEL=1 + 0x14 0x10 page-end trailer.
static const qpdlc_spec_t spec_620 = {
    QPDLC_V5_620, 72, 100, {608, 640}, {4808, 4948}, {6816, 6400},
};

typedef struct qpdlc_job qpdlc_job_t;

typedef struct {
    qpdlc_job_t *job;
    jbig1_enc_t enc;
    bool enc_open;
    uint8_t bih[20];
    uint8_t *band;      // v1: col-major (row_bytes * 128); v5: row-major (row_bytes * 128); v2: single row (row_bytes)
    uint8_t *bid;       // v2: dynamic compressed BID buffer
    size_t bid_len, bid_cap;
    uint32_t dots;      // ink dots on current page (v2) or current band (v1/v5)
    int16_t *err, *nxt;
} qpdlc_plane_t;

struct qpdlc_job {
    printer_io_t io;
    const qpdlc_spec_t *spec;
    int paper, left, top, width, active_w, active_h, padded_h, row_bytes;
    int src_w, src_h, bpp, next_y, y, band_nr, band_y, pages;
    bool open, failed, bih_sent;
    size_t band_bytes, out_cap, jbig_len;
    uint8_t *out_buf;
    qpdlc_plane_t p[4]; // 0=C, 1=M, 2=Y, 3=K
    // Per-row CMYK ink lives on the heap; 20 KB on a 16 KB ESP32 stack overflows.
    uint8_t ink[4][5120];
};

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

static int raw_write(qpdlc_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static uint32_t sum_bytes(const uint8_t *data, size_t len)
{
    uint32_t s = 0;
    for (size_t i = 0; i < len; i++)
        s += data[i];
    return s;
}

// ---------------------------------------------------------------- algo 0x11

static void build_dist_table(uint16_t dist[64], int band_h)
{
    static const uint16_t base[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 24, 32, 48, 64};
    size_t n = 0;
    for (size_t i = 0; i < sizeof(base) / sizeof(base[0]) && n < 64; i++)
        dist[n++] = base[i];
    for (int k = 1; k <= 8 && n < 64; k++) {
        for (int delta = -2; delta <= 2 && n < 64; delta++) {
            uint16_t cand = (uint16_t)(k * band_h + delta);
            bool dup = false;
            for (size_t i = 0; i < n; i++) {
                if (dist[i] == cand) {
                    dup = true;
                    break;
                }
            }
            if (!dup)
                dist[n++] = cand;
        }
    }
    uint16_t fill = 17;
    while (n < 64) {
        bool dup = false;
        for (size_t i = 0; i < n; i++) {
            if (dist[i] == fill) {
                dup = true;
                break;
            }
        }
        if (!dup)
            dist[n++] = fill;
        fill++;
    }
}

static size_t encode_algo0x11(const uint8_t *in, size_t len, uint8_t *out, int band_h)
{
    uint16_t dist[64];
    build_dist_table(dist, band_h);

    size_t k = 0;
    put_le32(out + k, 1);
    k += 4;
    for (int i = 0; i < 64; i++) {
        int16_t off = (int16_t)(-(int)dist[i] - 1);
        uint16_t enc = (uint16_t)(~(uint16_t)off);
        put_le16(out + k, enc);
        k += 2;
    }
    out[k++] = in[0];

    size_t lit_cnt = 0, lit_hdr = 0;
    for (size_t w = 1; w < len;) {
        size_t max_m = len - w;
        if (max_m > 514)
            max_m = 514;
        size_t best_len = 0, best_idx = 0;
        if (max_m >= 3) {
            for (size_t i = 0; i < 64; i++) {
                if (dist[i] > w)
                    continue;
                const uint8_t *ref = in + w - dist[i];
                size_t m = 0;
                while (m < max_m && in[w + m] == ref[m])
                    m++;
                if (m > best_len) {
                    best_len = m;
                    best_idx = i;
                    if (best_len == 514)
                        break;
                }
            }
        }
        if (best_len >= 3) {
            if (lit_cnt) {
                out[lit_hdr] = (uint8_t)(lit_cnt - 1);
                lit_cnt = 0;
            }
            size_t adj = best_len - 3;
            out[k++] = (uint8_t)(0x80u | (adj & 0x7fu));
            out[k++] = (uint8_t)(((adj >> 7) << 6) | (best_idx & 0x3fu));
            w += best_len;
        } else {
            if (lit_cnt == 0)
                lit_hdr = k++;
            out[k++] = in[w++];
            lit_cnt++;
            if (lit_cnt == 128) {
                out[lit_hdr] = 0x7fu;
                lit_cnt = 0;
            }
        }
    }
    if (lit_cnt)
        out[lit_hdr] = (uint8_t)(lit_cnt - 1);
    return k;
}

// ---------------------------------------------------------------- JBIG emit

static int emit_v2_bid(void *ctx, const uint8_t *data, size_t len)
{
    qpdlc_plane_t *p = ctx;
    qpdlc_job_t *j = p->job;
    if (p->bid_len + len > p->bid_cap) {
        size_t cap = p->bid_cap ? p->bid_cap * 2 : 65536u;
        while (cap < p->bid_len + len)
            cap *= 2;
        uint8_t *q = realloc(p->bid, cap);
        if (!q) {
            if (j->io.note)
                j->io.note(j->io.ctx, "out-of-memory", 0, 0);
            j->failed = true;
            return -1;
        }
        p->bid = q;
        p->bid_cap = cap;
    }
    memcpy(p->bid + p->bid_len, data, len);
    p->bid_len += len;
    return 0;
}

static int emit_v5_band(void *ctx, const uint8_t *data, size_t len)
{
    qpdlc_job_t *j = ctx;
    if (len > j->out_cap - j->jbig_len)
        return -1;
    memcpy(j->out_buf + j->jbig_len, data, len);
    j->jbig_len += len;
    return 0;
}

// ---------------------------------------------------------------- page/band wire

static int write_page_header(qpdlc_job_t *j)
{
    uint8_t phdr[17] = {0};
    phdr[0] = 0x00;
    phdr[1] = (uint8_t)(QPDLC_DPI / 100);
    put_be16(phdr + 2, 1);
    phdr[4] = qpdl_paper_code[j->paper];
    put_be16(phdr + 5, paper_w300[j->paper]);
    put_be16(phdr + 7, paper_h300[j->paper]);
    phdr[9] = 1; // Auto paper source
    phdr[11] = j->io.sides ? (uint8_t)(j->io.sides == 1 ? 1 : 0) : (uint8_t)(j->spec->mode == QPDLC_V1_0X11);
    phdr[12] = j->io.sides ? (uint8_t)(!(j->pages & 1)) : 0;
    phdr[13] = 0;
    phdr[14] = j->spec->mode == QPDLC_V1_0X11 ? 1 : j->spec->mode == QPDLC_V2_0X13 ? 2 : 5;
    phdr[15] = 1;
    phdr[16] = (uint8_t)(QPDLC_DPI / 100);
    return raw_write(j, phdr, sizeof(phdr));
}

static int flush_band_v1(qpdlc_job_t *j)
{
    if (j->band_nr >= 256)
        return -1;
    int planes[4];
    int nplanes = 0;
    if (j->bpp == 1) {
        if (j->p[3].dots)
            planes[nplanes++] = 3;
    } else {
        for (int i = 0; i < 4; i++)
            if (j->p[i].dots)
                planes[nplanes++] = i;
    }
    if (nplanes == 0) {
        j->band_nr++;
        j->band_y = 0;
        return 0;
    }
    static const uint8_t sig[4] = {0xef, 0xcd, 0xab, 0x09};
    for (int idx = 0; idx < nplanes; idx++) {
        int pi = planes[idx];
        uint8_t color_nr = (uint8_t)(pi + 1); // 1=C, 2=M, 3=Y, 4=K
        size_t comp_len = encode_algo0x11(j->p[pi].band, j->band_bytes, j->out_buf, QPDLC_BAND_H);
        uint32_t data_size = (uint32_t)(4u + comp_len + 4u);
        uint32_t cksum = 0xefu + 0xcdu + 0xabu + 0x09u + sum_bytes(j->out_buf, comp_len);
        uint8_t hdr[12];
        size_t hlen = 0;
        if (idx == 0) {
            hdr[0] = 0x0c;
            hdr[1] = (uint8_t)j->band_nr;
            put_be16(hdr + 2, (uint16_t)j->width);
            put_be16(hdr + 4, QPDLC_BAND_H);
            hlen = 6;
        }
        hdr[hlen++] = color_nr;
        hdr[hlen++] = 0x11;
        put_be32(hdr + hlen, data_size);
        hlen += 4;
        uint8_t tail[5];
        put_be32(tail, cksum);
        size_t tlen = 4;
        if (idx + 1 == nplanes) {
            tail[4] = 0x00; // SpliX QPDL v1 multi-plane closing byte
            tlen = 5;
        }
        if (raw_write(j, hdr, hlen) || raw_write(j, sig, sizeof(sig)) ||
            raw_write(j, j->out_buf, comp_len) || raw_write(j, tail, tlen))
            return -1;
    }
    for (int i = 0; i < 4; i++) {
        if (j->p[i].band)
            memset(j->p[i].band, 0xff, j->band_bytes);
        j->p[i].dots = 0;
    }
    j->band_nr++;
    j->band_y = 0;
    return 0;
}

static int flush_band_v5(qpdlc_job_t *j)
{
    if (j->band_nr >= 256)
        return -1;
    bool cmy_ink = j->bpp == 3 && (j->p[0].dots || j->p[1].dots || j->p[2].dots);
    bool k_ink = j->p[3].dots != 0;
    if (!cmy_ink && !k_ink) {
        j->band_nr++;
        j->band_y = 0;
        return 0;
    }
    // Emit auxiliary 0x13 and 0x14 BIH records once before the first band on this page.
    if (!j->bih_sent) {
        jbig1_enc_t *probe = &j->p[0].enc;
        if (jbig1_enc_init(probe, j->width, QPDLC_BAND_H, QPDLC_BAND_H, emit_v5_band, j))
            return -1;
        probe->no_tp = true;
        uint8_t aux[40] = {0x13, 0, 0, 0, 0x23, 0x15};
        aux[15] = 0x14;
        jbig1_enc_bih(probe, aux + 16);
        jbig1_enc_free(probe);
        aux[36] = 0x00;
        aux[37] = 0x00;
        aux[38] = 0x01;
        aux[39] = (uint8_t)((j->width >> 8) + 65);
        if (raw_write(j, aux, sizeof(aux)))
            return -1;
        j->bih_sent = true;
    }
    // SpliX _renderJBIGBand order: K=4, C=1, M=2, Y=3 (or K=4 alone if CMY empty).
    static const int order_cmyk[4] = {3, 0, 1, 2};
    int count = cmy_ink ? 4 : 1;
    for (int idx = 0; idx < count; idx++) {
        int pi = order_cmyk[idx];
        uint8_t color_nr = (uint8_t)(pi + 1);
        jbig1_enc_t *e = &j->p[pi].enc;
        j->jbig_len = 0;
        if (jbig1_enc_init(e, j->width, QPDLC_BAND_H, QPDLC_BAND_H, emit_v5_band, j))
            return -1;
        e->no_tp = true;
        int rc = 0;
        for (int row = 0; row < QPDLC_BAND_H && !rc; row++)
            rc = jbig1_enc_row(e, j->p[pi].band + (size_t)row * (size_t)j->row_bytes);
        rc = rc || jbig1_enc_finish(e, false);
        jbig1_enc_free(e);
        if (rc)
            return -1;
        uint8_t hdr[12];
        hdr[0] = 0x0c;
        hdr[1] = (uint8_t)j->band_nr;
        put_be16(hdr + 2, (uint16_t)j->row_bytes);
        put_be16(hdr + 4, QPDLC_BAND_H);
        hdr[6] = color_nr;
        hdr[7] = 0x15;
        put_be32(hdr + 8, (uint32_t)j->jbig_len + 4u);
        uint8_t tail[4];
        put_be32(tail, sum_bytes(j->out_buf, j->jbig_len));
        if (raw_write(j, hdr, sizeof(hdr)) || raw_write(j, j->out_buf, j->jbig_len) ||
            raw_write(j, tail, sizeof(tail)))
            return -1;
    }
    for (int i = 0; i < 4; i++) {
        if (j->p[i].band)
            memset(j->p[i].band, 0, j->band_bytes);
        j->p[i].dots = 0;
    }
    j->band_nr++;
    j->band_y = 0;
    return 0;
}

static int emit_v2_record(qpdlc_job_t *j, uint8_t stripe, uint8_t pn, uint32_t state,
                          const uint8_t *payload, size_t len)
{
    uint8_t hdr[12];
    hdr[0] = 0x0c;
    hdr[1] = stripe;
    put_be16(hdr + 2, (uint16_t)j->row_bytes);
    put_be16(hdr + 4, QPDLC_BAND_H);
    hdr[6] = pn;
    hdr[7] = 0x13;
    put_be32(hdr + 8, (uint32_t)len + 36u);

    uint8_t sub[32] = {0};
    put_be32(sub + 0, 0x39abcdefu);
    put_be32(sub + 4, (uint32_t)len);
    put_be32(sub + 8, state);

    uint32_t cksum = sum_bytes(sub, sizeof(sub)) + sum_bytes(payload, len);
    uint8_t tail[4];
    put_be32(tail, cksum);

    return raw_write(j, hdr, sizeof(hdr)) || raw_write(j, sub, sizeof(sub)) ||
           raw_write(j, payload, len) || raw_write(j, tail, sizeof(tail)) ? -1 : 0;
}

static int flush_page_v2(qpdlc_job_t *j)
{
    int first_plane = j->bpp == 1 ? 3 : 0;
    for (int i = first_plane; i < 4; i++) {
        if (!j->p[i].enc_open)
            return -1;
        while (j->p[i].enc.lines < j->padded_h) {
            if (jbig1_enc_row(&j->p[i].enc, NULL))
                return -1;
        }
        int r = jbig1_enc_finish(&j->p[i].enc, false);
        jbig1_enc_free(&j->p[i].enc);
        j->p[i].enc_open = false;
        if (r)
            return -1;
    }

    if (write_page_header(j))
        return -1;

    bool mono_page = j->bpp == 1 || (j->p[0].dots == 0 && j->p[1].dots == 0 && j->p[2].dots == 0);
    // BIH stripe=0 records: K(4) alone if mono, else 4, 1, 2, 3 (matching foo2qpdl).
    if (mono_page) {
        if (emit_v2_record(j, 0, 4, 0, j->p[3].bih, 20))
            return -1;
    } else {
        static const int bih_order[4] = {3, 0, 1, 2};
        for (int idx = 0; idx < 4; idx++) {
            int pi = bih_order[idx];
            if (emit_v2_record(j, 0, (uint8_t)(pi + 1), 0, j->p[pi].bih, 20))
                return -1;
        }
    }

    // BID stripe=1..N records: K(4) alone if mono, else C(1), M(2), Y(3), K(4).
    int start_pi = mono_page ? 3 : 0;
    for (int pi = start_pi; pi < 4; pi++) {
        const uint8_t *buf = j->p[pi].bid;
        size_t total = j->p[pi].bid_len;
        size_t off = 0;
        unsigned stripe = 0;
        while (off < total) {
            size_t chunk = total - off;
            if (chunk > QPDLC_PKT_MAX)
                chunk = QPDLC_PKT_MAX;
            stripe++;
            if (stripe >= 256)
                return -1;
            uint32_t state = (off + chunk < total) ? 0x01000000u : 0x02000000u;
            if (emit_v2_record(j, (uint8_t)stripe, (uint8_t)(pi + 1), state, buf + off, chunk))
                return -1;
            off += chunk;
        }
    }
    return 0;
}

// ---------------------------------------------------------------- halftoning

static void dither_row_bits(qpdlc_plane_t *p, const uint8_t *ink, int active_w,
                            uint8_t *dst_row, bool col_major, int band_y)
{
    memset(p->nxt, 0, (size_t)(active_w + 2) * sizeof(int16_t));
    uint8_t acc = 0;
    for (int x = 0; x < active_w; x++) {
        int v = 255 - ink[x] + p->err[x + 1];
        v = v < 0 ? 0 : v > 255 ? 255 : v;
        bool black = v < 128;
        int e = black ? v : v - 255;
        p->err[x + 2] = (int16_t)(p->err[x + 2] + e * 7 / 16);
        p->nxt[x + 0] = (int16_t)(p->nxt[x + 0] + e * 3 / 16);
        p->nxt[x + 1] = (int16_t)(p->nxt[x + 1] + e * 5 / 16);
        p->nxt[x + 2] = (int16_t)(p->nxt[x + 2] + e / 16);
        if (black) {
            acc |= (uint8_t)(0x80u >> (x & 7));
            p->dots++;
        }
        if ((x & 7) == 7) {
            int col = x >> 3;
            if (col_major)
                dst_row[(size_t)col * QPDLC_BAND_H + (size_t)band_y] = (uint8_t)~acc;
            else
                dst_row[col] = acc;
            acc = 0;
        }
    }
    if (active_w & 7) {
        int col = active_w >> 3;
        if (col_major)
            dst_row[(size_t)col * QPDLC_BAND_H + (size_t)band_y] = (uint8_t)~acc;
        else
            dst_row[col] = acc;
    }
    int16_t *t = p->err;
    p->err = p->nxt;
    p->nxt = t;
}

// ---------------------------------------------------------------- driver API

static void free_job(qpdlc_job_t *j)
{
    if (!j)
        return;
    for (int i = 0; i < 4; i++) {
        if (j->p[i].enc_open)
            jbig1_enc_free(&j->p[i].enc);
        free(j->p[i].band);
        free(j->p[i].bid);
        free(j->p[i].err);
        free(j->p[i].nxt);
    }
    free(j->out_buf);
    free(j);
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || dpi != QPDLC_DPI || paper < 0 || paper >= d->npapers)
        return NULL;
    qpdlc_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->spec = d->model;
    j->paper = paper;
    j->left = j->spec->left;
    j->top = j->spec->top;
    j->row_bytes = j->spec->row_bytes[paper];
    j->width = j->row_bytes * 8;
    j->active_w = j->spec->active_w[paper];
    j->active_h = j->spec->active_h[paper];
    j->padded_h = (j->active_h + QPDLC_BAND_H - 1) & ~(QPDLC_BAND_H - 1);
    j->band_bytes = (size_t)j->row_bytes * QPDLC_BAND_H;

    size_t per_plane_buf = j->spec->mode == QPDLC_V2_0X13 ? (size_t)j->row_bytes : j->band_bytes;
    for (int i = 0; i < 4; i++) {
        j->p[i].job = j;
        j->p[i].band = malloc(per_plane_buf);
        j->p[i].err = calloc((size_t)(j->active_w + 2), sizeof(int16_t));
        j->p[i].nxt = calloc((size_t)(j->active_w + 2), sizeof(int16_t));
        if (!j->p[i].band || !j->p[i].err || !j->p[i].nxt) {
            free_job(j);
            return NULL;
        }
    }
    if (j->spec->mode == QPDLC_V1_0X11) {
        j->out_cap = 4u + 128u + 1u + j->band_bytes + j->band_bytes / 128u + 32u;
        j->out_buf = malloc(j->out_cap);
        if (!j->out_buf) {
            free_job(j);
            return NULL;
        }
    } else if (j->spec->mode == QPDLC_V5_0X15 || j->spec->mode == QPDLC_V5_620) {
        j->out_cap = 2u * j->band_bytes + 1024u;
        j->out_buf = malloc(j->out_cap);
        if (!j->out_buf) {
            free_job(j);
            return NULL;
        }
    }

    const char *dup_pjl = j->io.sides == 1 ? "@PJL SET DUPLEX=ON\n@PJL SET BINDING=LONGEDGE\n"
                        : j->io.sides == 2 ? "@PJL SET DUPLEX=ON\n@PJL SET BINDING=SHORTEDGE\n"
                                           : "@PJL SET DUPLEX=OFF\n";
    char pjl[640];
    int pjl_len;
    if (j->spec->mode == QPDLC_V5_0X15 || j->spec->mode == QPDLC_V5_620) {
        const char *bpp_pjl = j->spec->mode == QPDLC_V5_620 ? "@PJL SET BITSPERPIXEL=1\n" : "";
        pjl_len = snprintf(pjl, sizeof(pjl),
            "%s@PJL COMMENT USERNAME=\"Username: OnePrint\"\n"
            "@PJL COMMENT DOCNAME=\"OnePrint\"\n"
            "@PJL JOB NAME=\"OnePrint\"\n"
            "@PJL SET USERNAME=\"OnePrint\"\n"
            "@PJL SET JOBNAME=\"OnePrint\"\n"
            "@PJL SET MULTIBINMODE=PRINTERDEFAULT\n"
            "@PJL SET JAMRECOVERY=OFF\n"
            "@PJL SET COLORMODE=COLOR\n"
            "@PJL SET RESOLUTION=600\n"
            "%s"
            "@PJL SET IMAGEQUALITY=0\n"
            "@PJL SET RGBCOLOR=STANDARD\n"
            "%s"
            "@PJL SET PAPERTYPE=OFF\n"
            "@PJL SET ALTITUDE=LOW\n"
            "@PJL SET DENSITY=3\n"
            "@PJL SET RET=NORMAL\n"
            "@PJL SET BANNERSHEET=OFF\n"
            "@PJL SET TIMESTAMP=OFF\n"
            "@PJL ENTER LANGUAGE = QPDL\n", UEL, bpp_pjl, dup_pjl);
    } else {
        pjl_len = snprintf(pjl, sizeof(pjl),
            "%s@PJL SET USERNAME=\"OnePrint\"\n"
            "@PJL SET JOBNAME=\"OnePrint\"\n"
            "@PJL SET JAMRECOVERY=OFF\n"
            "@PJL SET COLORMODE=COLOR\n"
            "%s"
            "@PJL SET PAPERTYPE=OFF\n"
            "@PJL SET ALTITUDE=LOW\n"
            "@PJL SET DENSITY=3\n"
            "@PJL SET RET=NORMAL\n"
            "@PJL ENTER LANGUAGE = QPDL\n", UEL, dup_pjl);
    }
    if (pjl_len < 0 || (size_t)pjl_len >= sizeof(pjl) || raw_write(j, pjl, (size_t)pjl_len)) {
        free_job(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    qpdlc_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->y = 0;
    j->band_nr = 0;
    j->band_y = 0;
    j->bih_sent = false;

    for (int i = 0; i < 4; i++) {
        j->p[i].dots = 0;
        j->p[i].bid_len = 0;
        memset(j->p[i].err, 0, (size_t)(j->active_w + 2) * sizeof(int16_t));
        memset(j->p[i].nxt, 0, (size_t)(j->active_w + 2) * sizeof(int16_t));
        if (j->spec->mode == QPDLC_V1_0X11)
            memset(j->p[i].band, 0xff, j->band_bytes);
        else if (j->spec->mode == QPDLC_V5_0X15 || j->spec->mode == QPDLC_V5_620)
            memset(j->p[i].band, 0, j->band_bytes);
        else
            memset(j->p[i].band, 0, (size_t)j->row_bytes);
    }

    if (j->spec->mode == QPDLC_V2_0X13) {
        int first_plane = bpp == 1 ? 3 : 0;
        for (int i = first_plane; i < 4; i++) {
            if (jbig1_enc_init(&j->p[i].enc, j->width, j->padded_h, (uint32_t)j->padded_h, emit_v2_bid, &j->p[i])) {
                for (int k = first_plane; k < i; k++) {
                    jbig1_enc_free(&j->p[k].enc);
                    j->p[k].enc_open = false;
                }
                return -1;
            }
            j->p[i].enc.no_tp = false;
            jbig1_enc_bih(&j->p[i].enc, j->p[i].bih);
            j->p[i].bih[18] = 0x00; // ORDER = 0 (foo2qpdl / ITU-T T.85 single-plane)
            j->p[i].enc_open = true;
        }
    } else {
        if (write_page_header(j))
            return -1;
    }

    j->open = true;
    return 0;
}

static int put_active_line(qpdlc_job_t *j, const uint8_t *px)
{
    int first_plane = j->bpp == 1 ? 3 : 0;
    bool have_px = px && j->src_w > j->left;

    if (have_px) {
        memset(j->ink, 0, sizeof(j->ink));
        int limit = j->src_w - j->left;
        if (limit > j->active_w)
            limit = j->active_w;
        for (int x = 0; x < limit; x++) {
            const uint8_t *s = px + (size_t)(x + j->left) * (size_t)j->bpp;
            if (j->bpp == 3) {
                int c = 255 - s[0], m = 255 - s[1], y = 255 - s[2];
                int k = c < m ? c : m;
                if (y < k)
                    k = y;
                j->ink[0][x] = (uint8_t)(c - k);
                j->ink[1][x] = (uint8_t)(m - k);
                j->ink[2][x] = (uint8_t)(y - k);
                j->ink[3][x] = (uint8_t)k;
            } else {
                j->ink[3][x] = (uint8_t)(255 - s[0]);
            }
        }
    }

    if (j->spec->mode == QPDLC_V2_0X13) {
        for (int i = first_plane; i < 4; i++) {
            if (have_px) {
                memset(j->p[i].band, 0, (size_t)j->row_bytes);
                dither_row_bits(&j->p[i], j->ink[i], j->active_w, j->p[i].band, false, 0);
                if (jbig1_enc_row(&j->p[i].enc, j->p[i].band))
                    return -1;
            } else {
                memset(j->p[i].err, 0, (size_t)(j->active_w + 2) * sizeof(int16_t));
                if (jbig1_enc_row(&j->p[i].enc, NULL))
                    return -1;
            }
        }
        j->y++;
        return 0;
    }

    bool col_major = j->spec->mode == QPDLC_V1_0X11;
    for (int i = first_plane; i < 4; i++) {
        uint8_t *dst = col_major ? j->p[i].band : j->p[i].band + (size_t)j->band_y * (size_t)j->row_bytes;
        if (have_px) {
            if (!col_major)
                memset(dst, 0, (size_t)j->row_bytes);
            dither_row_bits(&j->p[i], j->ink[i], j->active_w, dst, col_major, j->band_y);
        } else {
            memset(j->p[i].err, 0, (size_t)(j->active_w + 2) * sizeof(int16_t));
            if (col_major) {
                for (int col = 0; col < j->row_bytes; col++)
                    dst[(size_t)col * QPDLC_BAND_H + (size_t)j->band_y] = 0xff;
            } else {
                memset(dst, 0, (size_t)j->row_bytes);
            }
        }
    }
    j->y++;
    if (++j->band_y == QPDLC_BAND_H)
        return col_major ? flush_band_v1(j) : flush_band_v5(j);
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    qpdlc_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y < j->top || j->y >= j->active_h)
        return 0;
    return put_active_line(j, px);
}

static int page_end(void *job)
{
    qpdlc_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    int rc = 0;
    if (j->spec->mode == QPDLC_V2_0X13) {
        rc = flush_page_v2(j);
    } else {
        if (j->band_y > 0)
            rc = j->spec->mode == QPDLC_V1_0X11 ? flush_band_v1(j) : flush_band_v5(j);
        if (!rc && j->spec->mode == QPDLC_V5_620) {
            static const uint8_t z3_end[8] = {0x14, 0x10, 0x16, 0x04, 0x0f, 0x00, 0x00, 0x00};
            rc = raw_write(j, z3_end, sizeof(z3_end));
        }
    }
    static const uint8_t pfooter[3] = {0x01, 0x00, 0x01};
    j->open = false;
    j->pages++;
    return rc || raw_write(j, pfooter, sizeof(pfooter)) ? -1 : 0;
}

static int job_end(void *job)
{
    qpdlc_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed && j->pages) {
        static const char trailer[] = "\x09" UEL;
        if (raw_write(j, trailer, sizeof(trailer) - 1) || (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    free_job(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    const int w = sheet_w[0], h = sheet_h[0];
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
        // Upper K-only band exercises single-plane optimization; lower band exercises all 4 CMYK planes.
        if (y >= 1024 && y < 1280) {
            memset(row, 255, (size_t)w * 3u);
            for (int x = w / 8; x < w * 7 / 8; x++) {
                if (y < 1056 || y >= 1248 || x < w / 8 + 32 || x >= w * 7 / 8 - 32) {
                    row[x * 3 + 0] = 0;
                    row[x * 3 + 1] = 0;
                    row[x * 3 + 2] = 0;
                }
            }
            px = row;
        } else if (y >= 2048 && y < 2560) {
            memset(row, 255, (size_t)w * 3u);
            int span = (w * 3 / 4) / 4;
            int x0 = w / 8;
            for (int x = x0; x < x0 + span * 4; x++) {
                int seg = (x - x0) / span;
                uint8_t r = 255, g = 255, b = 255;
                if (seg == 0) r = 0;           // Cyan
                else if (seg == 1) g = 0;      // Magenta
                else if (seg == 2) b = 0;      // Yellow
                else r = g = b = 0;            // Black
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

#define QPDL_COLOR(symbol, name, title, mdl, spec, x_hmm, y_hmm)                                    \
    const printer_driver_t symbol = {                                                               \
        .id = name, .make_model = title, .usb_mfg = "Samsung", .usb_mdl = mdl, .color = true,       \
        .scanner = false, .duplex = DUPLEX_NORMAL, .resolutions = {QPDLC_DPI}, .nresolutions = 1,   \
        .papers = papers, .npapers = 2, .margin_left = x_hmm, .margin_right = x_hmm,                \
        .margin_top = y_hmm, .margin_bottom = y_hmm, .model = &spec, .job_begin = job_begin,        \
        .page_begin = page_begin, .page_line = page_line, .page_end = page_end, .job_end = job_end, \
        .test_page = test_page,                                                                     \
    }

QPDL_COLOR(samsung_qpdl_color1_driver, "samsung-qpdl-color1",
           "Samsung CLP-500 / 510 / 550, Phaser 6100 (QPDL v1 Color)", "QPDL v1 Color", spec_v1, 407, 530);
QPDL_COLOR(samsung_qpdl_color2_driver, "samsung-qpdl-color2",
           "Samsung CLP-300 / 600 / CLX-2160 / 3160, Phaser 6110 (QPDL v2 Color)", "QPDL v2 Color", spec_v2, 318, 423);
QPDL_COLOR(samsung_qpdl_color5_driver, "samsung-qpdl-color5",
           "Samsung CLP-310 / 315 / 325 / 610 / CLX-3175 / 3185, Dell 1230c (QPDL v5 Color)", "QPDL v5 Color",
           spec_v5, 318, 423);
QPDL_COLOR(samsung_qpdl_color620_driver, "samsung-qpdl-color620",
           "Samsung CLP-360 / 365 / 620 (QPDL v5 Color)", "QPDL v5 Color (CLP-360/620)", spec_620, 318, 423);
