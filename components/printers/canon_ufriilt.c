// Clean-room Canon UFR II LT / UFR II host-based laser printer drivers:
//   1. canon_lbp6030_driver ("canon-lbp6030"):
//      Canon LBP6030 / LBP6040 / LBP6018L / LBP6230 (CPCA v2 + 4-bpp delta-packbits band codec,
//      600x400 native engine mode, 64 KB 0x001A flush window, <32 KB band record split).
//   2. canon_ufrii_jbig_driver ("canon-ufrii-jbig") & canon_ufrii_jbig600_driver ("canon-ufrii-jbig600"):
//      Canon MF3010 (600x400) and Canon LBP151 / LBP161 / LBP252 / MF4360-4390 / MF4400-4800 (600x600)
//      CPCA v2 + 256-line ITU-T T.82 2-line (LRLTWO | TPBON) JBIG1 bands terminated with SDRST (FF 03).
#include "printer_driver.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CPCA_MAX_PKT      4096u
#define CPCA_HDR_LEN      20u
#define CPCA_PDL_CHUNK    (CPCA_MAX_PKT - CPCA_HDR_LEN - 1u) // 4075 PDL bytes after leading 0x01
#define LBP_FLUSH_LIMIT   65536u
#define LBP_BAND_ROWS     32
#define LBP_MAX_STREAM    30000
#define LBP_XOR_KEY       0x43u
#define LBP_MAX_COUNT     (127 * 128 + 127)
#define LBP_MIN_COPY      2
#define UFR_JBIG_STRIPE   256

static const printer_paper_t ufr_papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
    {"Legal", "na_legal_8.5x14in", 21590, 35560},
};

typedef struct {
    uint8_t settings_code;
    uint8_t pdl_code;
    uint16_t w600;
    uint16_t h600;
    uint16_t jbig_w400;
    uint16_t jbig_h400;
    uint16_t jbig_w600;
} ufr_paper_geom_t;

static const ufr_paper_geom_t ufr_geom[] = {
    // A4: LBP6030 w600=4958, h600=7016; MF3010 w=4968, h400=4676; UFRII-600 w=4992, h600=7016
    {2,   0,   4958, 7016, 4968, 4676, 4992},
    // Letter: w600=5100, h600=6600; JBIG 8-pixel aligned width=5104, h400=4400
    {13,  100, 5100, 6600, 5104, 4400, 5104},
    // Legal: w600=5100, h600=8400; JBIG 8-pixel aligned width=5104, h400=5600
    {12,  102, 5100, 8400, 5104, 5600, 5104},
};

static const uint8_t lbp_param_4bpp[8] = {8, 4, 3, 1, 2, 0, 0x50, 0x00};

// 16x16 Bayer/clustered halftone threshold matrix [0..255] for crisp text & smooth gray ramps.
static const uint8_t ufr_dither16[16][16] = {
    {  0, 192,  48, 240,  12, 204,  60, 252,   3, 195,  51, 243,  15, 207,  63, 255},
    {128,  64, 176, 112, 140,  76, 188, 124, 131,  67, 179, 115, 143,  79, 191, 127},
    { 32, 224,  16, 208,  44, 236,  28, 220,  35, 227,  19, 211,  47, 239,  31, 223},
    {160,  96, 144,  80, 172, 108, 156,  92, 163,  99, 147,  83, 175, 111, 159,  95},
    {  8, 200,  56, 248,   4, 196,  52, 244,  11, 203,  59, 251,   7, 199,  55, 247},
    {136,  72, 184, 120, 132,  68, 180, 116, 139,  75, 187, 123, 135,  71, 183, 119},
    { 40, 232,  24, 216,  36, 228,  20, 212,  43, 235,  27, 219,  39, 231,  23, 215},
    {168, 104, 152,  88, 164, 100, 148,  84, 171, 107, 155,  91, 167, 103, 151,  87},
    {  2, 194,  50, 242,  14, 206,  62, 254,   1, 193,  49, 241,  13, 205,  61, 253},
    {130,  66, 178, 114, 142,  78, 190, 126, 129,  65, 177, 113, 141,  77, 189, 125},
    { 34, 226,  18, 210,  46, 238,  30, 222,  33, 225,  17, 209,  45, 237,  29, 221},
    {162,  98, 146,  82, 174, 110, 158,  94, 161,  97, 145,  81, 173, 109, 157,  93},
    { 10, 202,  58, 250,   6, 198,  54, 246,   9, 201,  57, 249,   5, 197,  53, 245},
    {138,  74, 186, 122, 134,  70, 182, 118, 137,  73, 185, 121, 133,  69, 181, 117},
    { 42, 234,  26, 218,  38, 230,  22, 214,  41, 233,  25, 217,  37, 229,  21, 213},
    {170, 106, 154,  90, 166, 102, 150,  86, 169, 105, 153,  89, 165, 101, 149,  85},
};

static inline void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static inline void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static inline void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline uint8_t px_gray(const uint8_t *px, int bpp, int x)
{
    if (!px)
        return 255;
    if (bpp == 1)
        return px[x];
    const uint8_t *p = px + x * 3;
    return (uint8_t)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
}

// ============================================================================
// Part 1: Self-contained ITU-T T.82 2-line (LRLTWO | TPBON) JBIG1 band encoder
//         with Canon UFR II / MF3010 SDRST (FF 03) per-stripe termination.
// ============================================================================

typedef struct {
    uint16_t qe;
    uint8_t nlps;
    uint8_t nmps;
    uint8_t sw;
} ufr_qm_state_t;

static const ufr_qm_state_t ufr_qm_tab[113] = {
    {0x5a1d,  1,  1, 1}, {0x2586, 14,  2, 0}, {0x1114, 16,  3, 0}, {0x080b, 18,  4, 0},
    {0x03d8, 20,  5, 0}, {0x01da, 23,  6, 0}, {0x00e5, 25,  7, 0}, {0x006f, 28,  8, 0},
    {0x0036, 30,  9, 0}, {0x001a, 33, 10, 0}, {0x000d, 35, 11, 0}, {0x0006,  9, 12, 0},
    {0x0003, 10, 13, 0}, {0x0001, 12, 13, 0}, {0x5a7f, 15, 15, 1}, {0x3f25, 36, 16, 0},
    {0x2cf2, 38, 17, 0}, {0x207c, 39, 18, 0}, {0x17b9, 40, 19, 0}, {0x1182, 42, 20, 0},
    {0x0cef, 43, 21, 0}, {0x09a1, 45, 22, 0}, {0x072f, 46, 23, 0}, {0x055c, 48, 24, 0},
    {0x0406, 49, 25, 0}, {0x0303, 51, 26, 0}, {0x0240, 52, 27, 0}, {0x01b1, 54, 28, 0},
    {0x0144, 56, 29, 0}, {0x00f5, 57, 30, 0}, {0x00b7, 59, 31, 0}, {0x008a, 60, 32, 0},
    {0x0068, 62, 33, 0}, {0x004e, 63, 34, 0}, {0x003b, 32, 35, 0}, {0x002c, 33,  9, 0},
    {0x5ae1, 37, 37, 1}, {0x484c, 64, 38, 0}, {0x3a0d, 65, 39, 0}, {0x2ef1, 67, 40, 0},
    {0x261f, 68, 41, 0}, {0x1f33, 69, 42, 0}, {0x19a8, 70, 43, 0}, {0x1518, 72, 44, 0},
    {0x1177, 73, 45, 0}, {0x0e74, 74, 46, 0}, {0x0bfb, 75, 47, 0}, {0x09f8, 77, 48, 0},
    {0x0861, 78, 49, 0}, {0x0706, 79, 50, 0}, {0x05cd, 48, 51, 0}, {0x04de, 50, 52, 0},
    {0x040f, 50, 53, 0}, {0x0363, 51, 54, 0}, {0x02d4, 52, 55, 0}, {0x025c, 53, 56, 0},
    {0x01f8, 54, 57, 0}, {0x01a4, 55, 58, 0}, {0x0160, 56, 59, 0}, {0x0125, 57, 60, 0},
    {0x00f6, 58, 61, 0}, {0x00cb, 59, 62, 0}, {0x00ab, 61, 63, 0}, {0x008f, 61, 32, 0},
    {0x5b12, 65, 65, 1}, {0x4d04, 80, 66, 0}, {0x412c, 81, 67, 0}, {0x37d8, 82, 68, 0},
    {0x2fe8, 83, 69, 0}, {0x293c, 84, 70, 0}, {0x2379, 86, 71, 0}, {0x1edf, 87, 72, 0},
    {0x1aa9, 87, 73, 0}, {0x174e, 72, 74, 0}, {0x1424, 72, 75, 0}, {0x119c, 74, 76, 0},
    {0x0f6b, 74, 77, 0}, {0x0d51, 75, 78, 0}, {0x0bb6, 77, 79, 0}, {0x0a40, 77, 48, 0},
    {0x5832, 80, 81, 1}, {0x4d1c, 88, 82, 0}, {0x438e, 89, 83, 0}, {0x3bdd, 90, 84, 0},
    {0x34ee, 91, 85, 0}, {0x2eae, 92, 86, 0}, {0x299a, 93, 87, 0}, {0x2516, 86, 71, 0},
    {0x5570, 88, 89, 1}, {0x4ca9, 95, 90, 0}, {0x44d9, 96, 91, 0}, {0x3e22, 97, 92, 0},
    {0x3824, 99, 93, 0}, {0x32b4, 99, 94, 0}, {0x2e17, 93, 86, 0}, {0x56a8, 95, 96, 1},
    {0x4f46, 101, 97, 0}, {0x47e5, 102, 98, 0}, {0x41cf, 103, 99, 0}, {0x3c3d, 104, 100, 0},
    {0x375e, 99, 93, 0}, {0x5231, 105, 102, 0}, {0x4c0f, 106, 103, 0}, {0x4639, 107, 104, 0},
    {0x415e, 103, 99, 0}, {0x5627, 105, 106, 1}, {0x50e7, 108, 107, 0}, {0x4b85, 109, 103, 0},
    {0x5597, 110, 109, 0}, {0x504f, 111, 107, 0}, {0x5a10, 110, 111, 1}, {0x5522, 112, 109, 0},
    {0x59eb, 112, 111, 1},
};

typedef struct {
    int width, row_bytes;
    bool failed, ltp_old;
    uint32_t qm_c, qm_a, qm_sc;
    int qm_ct, qm_buf;
    uint8_t st[1024];
    uint8_t *prev_row;
    uint8_t *out;
    size_t len, cap;
} ufr_jbig_t;

static void ufr_jbig_put(ufr_jbig_t *e, uint8_t b)
{
    if (e->failed)
        return;
    if (e->len >= e->cap) {
        size_t ncap = e->cap ? e->cap * 2 : 32768;
        uint8_t *nb = realloc(e->out, ncap);
        if (!nb) {
            e->failed = true;
            return;
        }
        e->out = nb;
        e->cap = ncap;
    }
    e->out[e->len++] = b;
}

static void ufr_jbig_reset_band(ufr_jbig_t *e, bool emit_bih, uint32_t total_yd)
{
    e->len = 0;
    e->ltp_old = false;
    memset(e->st, 0, sizeof(e->st));
    memset(e->prev_row, 0, (size_t)e->row_bytes);
    e->qm_c = 0;
    e->qm_a = 0x10000u;
    e->qm_sc = 0;
    e->qm_ct = 11;
    e->qm_buf = -1;
    if (emit_bih) {
        uint8_t bih[20];
        memset(bih, 0, sizeof(bih));
        bih[2] = 1; // P = 1 plane
        put_be32(bih + 4, (uint32_t)e->width);
        put_be32(bih + 8, total_yd);
        put_be32(bih + 12, UFR_JBIG_STRIPE);
        bih[16] = 0;    // MX = 0
        bih[17] = 0;    // MY = 0
        bih[18] = 0;    // ORDER = 0
        bih[19] = 0x48; // OPTIONS = JBG_LRLTWO (0x40) | JBG_TPBON (0x08)
        for (int i = 0; i < 20; i++)
            ufr_jbig_put(e, bih[i]);
    }
}

static void ufr_qm_byte_out(ufr_jbig_t *e)
{
    uint32_t temp = e->qm_c >> 19;
    if (temp > 0xffu) {
        if (e->qm_buf >= 0) {
            uint8_t b = (uint8_t)(e->qm_buf + 1);
            ufr_jbig_put(e, b);
            if (b == 0xff)
                ufr_jbig_put(e, 0x00);
        }
        for (; e->qm_sc; e->qm_sc--)
            ufr_jbig_put(e, 0x00);
        e->qm_buf = (int)(temp & 0xffu);
    } else if (temp == 0xffu) {
        e->qm_sc++;
    } else {
        if (e->qm_buf >= 0)
            ufr_jbig_put(e, (uint8_t)e->qm_buf);
        for (; e->qm_sc; e->qm_sc--) {
            ufr_jbig_put(e, 0xff);
            ufr_jbig_put(e, 0x00);
        }
        e->qm_buf = (int)temp;
    }
    e->qm_c &= 0x7ffffu;
    e->qm_ct = 8;
}

static void ufr_qm_encode(ufr_jbig_t *e, int cx, int pix)
{
    uint8_t entry = e->st[cx];
    uint8_t ss = entry & 0x7fu;
    uint8_t mps = (uint8_t)(entry >> 7);
    uint32_t qe = ufr_qm_tab[ss].qe;

    if (pix != mps) {
        e->qm_a -= qe;
        if (e->qm_a >= qe) {
            e->qm_c += e->qm_a;
            e->qm_a = qe;
        }
        mps ^= ufr_qm_tab[ss].sw;
        e->st[cx] = (uint8_t)((mps << 7) | ufr_qm_tab[ss].nlps);
    } else {
        e->qm_a -= qe;
        if (e->qm_a & 0xffff8000u)
            return;
        if (e->qm_a < qe) {
            e->qm_c += e->qm_a;
            e->qm_a = qe;
        }
        e->st[cx] = (uint8_t)((mps << 7) | ufr_qm_tab[ss].nmps);
    }

    do {
        e->qm_a <<= 1;
        e->qm_c <<= 1;
        if (--e->qm_ct == 0)
            ufr_qm_byte_out(e);
    } while ((e->qm_a & 0x8000u) == 0);
}

static void ufr_jbig_row(ufr_jbig_t *e, const uint8_t *row_bits)
{
    bool ltp = (memcmp(row_bits, e->prev_row, (size_t)e->row_bytes) == 0);
    ufr_qm_encode(e, 0x195 /* TPB2CX */, ltp == e->ltp_old ? 1 : 0);
    e->ltp_old = ltp;
    if (!ltp) {
        uint32_t h1 = 0;
        uint32_t h2 = (uint32_t)e->prev_row[0] << 8;
        int bytes = e->row_bytes;
        for (int i = 0; i < bytes; i++) {
            h1 |= row_bits[i];
            if (i + 1 < bytes)
                h2 |= e->prev_row[i + 1];
            for (int bit = 0; bit < 8; bit++) {
                h1 <<= 1;
                h2 <<= 1;
                int cx = (int)(((h2 >> 10) & 0x3f0u) | ((h1 >> 9) & 0x00fu));
                ufr_qm_encode(e, cx, (int)((h1 >> 8) & 1u));
            }
        }
        memcpy(e->prev_row, row_bits, (size_t)e->row_bytes);
    }
}

static int ufr_jbig_finish_sdrst(ufr_jbig_t *e)
{
    uint32_t temp = (e->qm_c + e->qm_a - 1u) & 0xffff0000u;
    e->qm_c = (temp < e->qm_c) ? (temp + 0x8000u) : temp;
    e->qm_c <<= e->qm_ct;
    ufr_qm_byte_out(e);
    e->qm_c <<= e->qm_ct;
    ufr_qm_byte_out(e);
    if (e->qm_buf >= 0 && e->qm_buf != 0xff)
        ufr_jbig_put(e, (uint8_t)e->qm_buf);
    for (; e->qm_sc; e->qm_sc--) {
        ufr_jbig_put(e, 0xff);
        ufr_jbig_put(e, 0x00);
    }
    // Canon UFR II / MF3010 terminates every 256-line band with SDRST (FF 03).
    ufr_jbig_put(e, 0xff);
    ufr_jbig_put(e, 0x03);
    return e->failed ? -1 : 0;
}

// ============================================================================
// Part 2: LBP6030 / LBP6230 4-bpp delta-packbits band compressor (MIT codec).
// ============================================================================

typedef struct {
    uint8_t *out;
    long n, cap;
    uint64_t acc;
    int nacc;
} lbp_bitw_t;

static int lbp_put_bits(lbp_bitw_t *w, uint32_t v, int n)
{
    w->acc = (w->acc << n) | v;
    w->nacc += n;
    while (w->nacc >= 8) {
        if (w->n >= w->cap)
            return -1;
        w->nacc -= 8;
        w->out[w->n++] = (uint8_t)(((w->acc >> w->nacc) & 0xffu) ^ LBP_XOR_KEY);
    }
    w->acc &= ((uint64_t)1 << w->nacc) - 1u;
    return 0;
}

static int lbp_put_num(lbp_bitw_t *w, int v)
{
    if (v == 0)
        return lbp_put_bits(w, 0x3fu, 6);
    if (v == 1)
        return lbp_put_bits(w, 0u, 2);
    if (v < 4)
        return lbp_put_bits(w, v == 2 ? 3u : 2u, 3);
    int k = 0;
    while (v >> (k + 2))
        k++;
    return lbp_put_bits(w, ((1u << k) - 1u) << 1, k + 1) ||
           lbp_put_bits(w, (1u << (k + 2)) - 1u - (uint32_t)v, k + 1);
}

static long lbp_run_len(const uint8_t *a, long n, long p, long limit, long d)
{
    if (d <= 0 || d >= n || p < d)
        return 0;
    long k = 0;
    while (k < limit && a[p + k] == a[p + k - d])
        k++;
    return k;
}

static long lbp_encode_band(const uint8_t *a, long ls, long lines, bool last,
                            const uint8_t *param, uint8_t *out, long cap)
{
    static const uint32_t op[5] = {0x0, 0xc, 0xe, 0x1e, 0x3e};
    static const int op_len[5] = {1, 4, 4, 5, 6};
    long n = ls * lines;
    long d[5] = {
        param[2] * ls + (int8_t)param[4],
        param[3] * ls + (int8_t)param[5],
        param[0],
        (long)(param[6] | (param[7] << 8)),
        param[1],
    };
    long p = 0;
    lbp_bitw_t w = {out, 0, cap, 0, 0};
    uint8_t stash[16];
    int in_stash = 0;

    while (p < n) {
        long row_end = (p / ls + 1) * ls;
        long limit = (row_end - p < LBP_MAX_COUNT) ? (row_end - p) : LBP_MAX_COUNT;
        long r[5], longest = 0;
        for (int c = 0; c < 5 && longest < limit; c++) {
            r[c] = lbp_run_len(a, n, p, limit, d[c]);
            if (r[c] > longest)
                longest = r[c];
        }
        if (longest >= LBP_MIN_COPY) {
            int c = 0;
            while (r[c] != longest)
                c++;
            if (longest >= 128 && (lbp_put_bits(&w, 0xfcu, 8) || lbp_put_num(&w, (int)(longest >> 7))))
                return -1;
            if (lbp_put_bits(&w, op[c], op_len[c]) || lbp_put_num(&w, (int)(longest & 127)))
                return -1;
            if (c == 1) {
                long t = d[0]; d[0] = d[1]; d[1] = t;
            } else if (c == 4) {
                long t = d[2]; d[2] = d[4]; d[4] = t;
            }
            p += longest;
            continue;
        }
        uint8_t v = a[p];
        int i = 0;
        while (i < in_stash && stash[i] != v)
            i++;
        if (i < in_stash) {
            if (lbp_put_bits(&w, 0x2u, 2) || lbp_put_bits(&w, (uint32_t)(15 - i), 4))
                return -1;
            memmove(stash + 1, stash, (size_t)i);
        } else {
            if (v == 0 ? lbp_put_bits(&w, 0xfdu, 8)
                       : (lbp_put_bits(&w, 0xdu, 4) || lbp_put_bits(&w, v, 8)))
                return -1;
            if (in_stash < 16)
                in_stash++;
            memmove(stash + 1, stash, (size_t)(in_stash - 1));
        }
        stash[0] = v;
        p++;
    }
    if (lbp_put_bits(&w, 0xfeu, 8) || lbp_put_bits(&w, 0u, 2))
        return -1;
    int pad = (int)((32 - (w.n * 8 + w.nacc) % 32) % 32);
    if (pad && lbp_put_bits(&w, (1u << pad) - 1u, pad))
        return -1;
    if (last && (lbp_put_bits(&w, 0xfeu, 8) || lbp_put_bits(&w, 1u, 2) ||
                 lbp_put_bits(&w, (1u << 22) - 1u, 22)))
        return -1;
    return w.n;
}

// ============================================================================
// Part 3: Unified CPCA v2 packet & 0x001A PDL stream writer
// ============================================================================

typedef enum {
    UFR_ENGINE_LBP6030 = 0,
    UFR_ENGINE_MF3010_JBIG400 = 1,
    UFR_ENGINE_UFRII_JBIG600 = 2,
} ufr_engine_t;

typedef struct {
    ufr_engine_t engine;
    uint32_t session_ver;
    uint16_t yres;
    uint8_t e6_mode;
} ufr_spec_t;

static const ufr_spec_t spec_lbp6030 = {UFR_ENGINE_LBP6030, 0x10001089u, 400, 0x04};
static const ufr_spec_t spec_mf3010  = {UFR_ENGINE_MF3010_JBIG400, 0x10001084u, 400, 0x01};
static const ufr_spec_t spec_jbig600 = {UFR_ENGINE_UFRII_JBIG600, 0x10001095u, 600, 0x02};

typedef struct {
    const printer_driver_t *drv;
    const ufr_spec_t *spec;
    printer_io_t io;
    int dpi, paper;
    uint64_t bytes_sent;
    bool failed, header_sent, page_close_pending;
    int pages;

    // Target page geometry
    int w600, h600;
    int dst_w, dst_h;
    int line_stride; // bytes per target row (4-bpp aligned to 4B, or 1-bpp / 8)
    int src_w, src_h, src_bpp;
    int cur_src_y, cur_dst_y;

    // CPCA 0x001A PDL packet buffer (4075 bytes max payload after 0x01)
    uint8_t pdl_buf[CPCA_PDL_CHUNK];
    uint8_t pdl_pkt[1 + CPCA_PDL_CHUNK];
    size_t pdl_len;
    size_t flush_acc;

    // LBP6030 4-bpp sub-band buffer (LBP_BAND_ROWS * line_stride) + compressed scratch
    uint8_t *band_raw;
    int band_rows_used;
    int band_start_y;
    uint8_t *comp_buf;
    size_t comp_cap;

    // MF3010 / UFR II JBIG streaming band state
    uint8_t *row_1bpp;
    int jbig_band_y;
    int jbig_band_rows;
    ufr_jbig_t jbig;
} ufr_job_t;

static int ufr_raw_write(ufr_job_t *j, const void *data, size_t len)
{
    if (j->failed)
        return -1;
    if (len == 0)
        return 0;
    if (j->io.write(j->io.ctx, (const uint8_t *)data, len) < 0) {
        j->failed = true;
        return -1;
    }
    j->bytes_sent += len;
    return 0;
}

static int cpca_send(ufr_job_t *j, uint16_t op, uint8_t flags, const void *payload, size_t len)
{
    if (len > CPCA_MAX_PKT - CPCA_HDR_LEN) {
        j->failed = true;
        return -1;
    }
    uint8_t hdr[CPCA_HDR_LEN];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 0xcd;
    hdr[1] = 0xca;
    hdr[2] = 0x10;
    hdr[3] = flags;
    put_be16(hdr + 4, op);
    put_be16(hdr + 6, 0x0001);
    put_be16(hdr + 8, (uint16_t)len);
    hdr[10] = 0xff;
    hdr[11] = 0xff;
    if (ufr_raw_write(j, hdr, sizeof(hdr)) < 0)
        return -1;
    if (len > 0 && ufr_raw_write(j, payload, len) < 0)
        return -1;
    return 0;
}

static int pdl_flush_pkt(ufr_job_t *j, uint8_t flags)
{
    if (j->pdl_len == 0)
        return 0;
    j->pdl_pkt[0] = 0x01;
    memcpy(j->pdl_pkt + 1, j->pdl_buf, j->pdl_len);
    size_t n = 1 + j->pdl_len;
    j->pdl_len = 0;
    return cpca_send(j, 0x001a, flags, j->pdl_pkt, n);
}

static int pdl_send_empty_1a(ufr_job_t *j, uint8_t flags)
{
    uint8_t one = 0x01;
    return cpca_send(j, 0x001a, flags, &one, 1);
}

// Appends one logical PDL part; when use_flush_window is true (LBP6030), enforces the 64 KB
// flush boundary (partial 0x001A packet + empty 0x01 0x001A packet) before exceeding 65536 B.
static int pdl_write_part(ufr_job_t *j, const void *data, size_t len, bool use_flush_window)
{
    if (j->failed || len == 0)
        return j->failed ? -1 : 0;
    if (use_flush_window && j->flush_acc + len > LBP_FLUSH_LIMIT) {
        if (pdl_flush_pkt(j, 0x02) < 0 || pdl_send_empty_1a(j, 0x02) < 0)
            return -1;
        j->flush_acc = 0;
    }
    j->flush_acc += len;
    const uint8_t *p = (const uint8_t *)data;
    while (len > 0) {
        size_t space = CPCA_PDL_CHUNK - j->pdl_len;
        size_t take = len < space ? len : space;
        memcpy(j->pdl_buf + j->pdl_len, p, take);
        j->pdl_len += take;
        p += take;
        len -= take;
        if (j->pdl_len == CPCA_PDL_CHUNK && pdl_flush_pkt(j, 0x02) < 0)
            return -1;
    }
    return 0;
}

static size_t pdl_put_int(uint8_t *out, uint8_t tag, int32_t val, bool immediate)
{
    if (immediate && val >= 0 && val < 0x80) {
        out[0] = tag;
        out[1] = (uint8_t)val;
        return 2;
    }
    if (val >= -0x80 && val < 0x80) {
        out[0] = tag;
        out[1] = 0xa0;
        out[2] = (uint8_t)(int8_t)val;
        return 3;
    }
    if (val >= -0x8000 && val < 0x8000) {
        out[0] = tag;
        out[1] = 0xa4;
        put_be16(out + 2, (uint16_t)(int16_t)val);
        return 4;
    }
    out[0] = tag;
    out[1] = 0xa5;
    put_be32(out + 2, (uint32_t)val);
    return 6;
}

static size_t pdl_put_pair(uint8_t *out, uint8_t tag, int16_t x, int16_t y, bool always_a5)
{
    if (!always_a5 && x >= -0x80 && x < 0x80 && y >= -0x80 && y < 0x80) {
        out[0] = tag;
        out[1] = 0xa1;
        out[2] = (uint8_t)(int8_t)x;
        out[3] = (uint8_t)(int8_t)y;
        return 4;
    }
    out[0] = tag;
    out[1] = 0xa5;
    put_be16(out + 2, (uint16_t)x);
    put_be16(out + 4, (uint16_t)y);
    return 6;
}

static size_t put_cpca_text_attr(uint8_t *out, uint16_t attr_id, const char *s)
{
    size_t slen = strlen(s);
    if (slen > 32)
        slen = 32;
    put_be16(out, attr_id);
    put_be16(out + 2, (uint16_t)(3 + slen));
    out[4] = 0x03;
    out[5] = 0xf2;
    out[6] = (uint8_t)slen;
    memcpy(out + 7, s, slen);
    return 7 + slen;
}

static int ufr_emit_job_headers(ufr_job_t *j)
{
    const ufr_paper_geom_t *g = &ufr_geom[j->paper];

    // 1. 0x006B job description packet
    uint8_t p6b[256];
    static const uint8_t p6b_head[14] = {
        0x00, 0x0a, 0x00, 0xf0, 0x00, 0x01, 0x01, 0x01, 0x30, 0x00, 0x03, 0x03, 0x00, 0x00
    };
    memcpy(p6b, p6b_head, sizeof(p6b_head));
    size_t n = sizeof(p6b_head);
    n += put_cpca_text_attr(p6b + n, 0x0004, "OnePrint");
    n += put_cpca_text_attr(p6b + n, 0x0117, "OnePrint");
    n += put_cpca_text_attr(p6b + n, 0x0006, "oneprint");
    // 000d = 04
    put_be16(p6b + n, 0x000d); put_be16(p6b + n + 2, 1); p6b[n + 4] = 0x04; n += 5;
    // 0118 = 64-byte client_id + host16 + host16
    put_be16(p6b + n, 0x0118); put_be16(p6b + n + 2, 64);
    memset(p6b + n + 4, 0, 64);
    memcpy(p6b + n + 4 + 32, "oneprint", 8);
    memcpy(p6b + n + 4 + 48, "oneprint", 8);
    n += 68;
    // 000c = 32 (priority 50)
    put_be16(p6b + n, 0x000c); put_be16(p6b + n + 2, 1); p6b[n + 4] = 0x32; n += 5;
    // 0009 = 8-byte UTC timestamp
    struct tm tmv;
    memset(&tmv, 0, sizeof(tmv));
#ifdef ESP_PLATFORM
    time_t now = time(NULL);
    gmtime_r(&now, &tmv);
#else
    // Fixed 2020-01-01 00:00:00 UTC on the host, like canon_g3010.c.
    tmv.tm_year = 120; tmv.tm_mon = 0; tmv.tm_mday = 1; tmv.tm_wday = 3;
#endif
    uint32_t w0 = ((uint32_t)(tmv.tm_year + 1900) << 20) |
                  ((uint32_t)(tmv.tm_mon + 1) << 16) |
                  ((uint32_t)tmv.tm_mday << 11) |
                  ((uint32_t)((tmv.tm_wday) % 7) << 8);
    put_be16(p6b + n, 0x0009); put_be16(p6b + n + 2, 8);
    put_be32(p6b + n + 4, w0);
    p6b[n + 8] = (uint8_t)tmv.tm_hour;
    p6b[n + 9] = (uint8_t)tmv.tm_min;
    put_be16(p6b + n + 10, (uint16_t)(tmv.tm_sec * 1000));
    n += 12;
    // 013f = computer name
    n += put_cpca_text_attr(p6b + n, 0x013f, "OnePrint");

    if (cpca_send(j, 0x006b, 0x00, p6b, n) < 0)
        return -1;

    static const uint8_t zero4[4] = {0, 0, 0, 0};
    if (cpca_send(j, 0x0014, 0x00, zero4, 4) < 0)
        return -1;

    // 0x0015 job settings
    static const uint8_t s15_0[] = {0x08, 0xb3, 0x02};
    static const uint8_t s15_name[] = {0x08, 0x2b, 0x03, 0xf2, 0x08, 'O','n','e','P','r','i','n','t'};
    static const uint8_t s15_copies[] = {0x07, 0xd7, 0x00, 0x01};
    static const uint8_t s15_d8[] = {0x07, 0xd8, 0x0f};
    static const uint8_t s15_d9[] = {0x07, 0xd9, 0x17, 0x00, 0x00, 0x00, 0x00};
    static const uint8_t s15_4a[] = {0x08, 0x4a, 0x04};
    static const uint8_t s15_da[] = {0x07, 0xda, 0x00};
    static const uint8_t s15_a5[] = {0x08, 0xa5, 0xfe, 0xfe, 0xff, 0xfe, 0,0,0,0,0,0,0,0, 0x03};
    if (cpca_send(j, 0x0015, 0x00, s15_0, sizeof(s15_0)) < 0 ||
        cpca_send(j, 0x0015, 0x00, s15_name, sizeof(s15_name)) < 0 ||
        cpca_send(j, 0x0015, 0x00, s15_copies, sizeof(s15_copies)) < 0 ||
        cpca_send(j, 0x0015, 0x00, s15_d8, sizeof(s15_d8)) < 0 ||
        cpca_send(j, 0x0015, 0x00, s15_d9, sizeof(s15_d9)) < 0 ||
        cpca_send(j, 0x0015, 0x00, s15_4a, sizeof(s15_4a)) < 0 ||
        cpca_send(j, 0x0015, 0x00, s15_da, sizeof(s15_da)) < 0 ||
        cpca_send(j, 0x0015, 0x00, s15_a5, sizeof(s15_a5)) < 0)
        return -1;

    if (cpca_send(j, 0x0017, 0x00, zero4, 4) < 0)
        return -1;

    // 0x0018 document settings
    static const uint8_t s18_2e[] = {0x00, 0x2e, 0x83, 0x00, 0x00};
    static const uint8_t s18_b5[] = {0x08, 0xb5, 0x02};
    static const uint8_t s18_6e[] = {0x08, 0x6e, 0x01, 0x0b, 0x00, 0x00};
    uint8_t s18_ed[15] = {0x07, 0xed, 0x03, 0xfe, 0x00, g->settings_code, 0,0,0,0,0,0,0,0, 0x03};
    static const uint8_t s18_e0[] = {0x07, 0xe0, 0x04};
    uint8_t s18_3a[7] = {0x00, 0x3a, 0x08, 0x02, 0x58,
                         (uint8_t)(j->spec->yres >> 8), (uint8_t)(j->spec->yres & 0xff)};

    if (cpca_send(j, 0x0018, 0x00, s18_2e, sizeof(s18_2e)) < 0)
        return -1;
    if (j->spec->engine == UFR_ENGINE_LBP6030) {
        if (cpca_send(j, 0x0018, 0x00, s18_b5, sizeof(s18_b5)) < 0)
            return -1;
    } else if (j->spec->engine == UFR_ENGINE_UFRII_JBIG600) {
        // 07df: 01 = simplex, 02 = duplex long-edge, 03 = duplex short-edge
        uint8_t s18_df[3] = {0x07, 0xdf, (uint8_t)(j->io.sides == 1 ? 0x02 : j->io.sides == 2 ? 0x03 : 0x01)};
        if (cpca_send(j, 0x0018, 0x00, s18_df, sizeof(s18_df)) < 0)
            return -1;
    }
    if (cpca_send(j, 0x0018, 0x00, s18_6e, sizeof(s18_6e)) < 0 ||
        cpca_send(j, 0x0018, 0x00, s18_ed, sizeof(s18_ed)) < 0 ||
        cpca_send(j, 0x0018, 0x00, s15_copies, sizeof(s15_copies)) < 0 ||
        cpca_send(j, 0x0018, 0x00, s18_e0, sizeof(s18_e0)) < 0 ||
        cpca_send(j, 0x0018, 0x00, s18_3a, sizeof(s18_3a)) < 0)
        return -1;

    if (j->spec->engine == UFR_ENGINE_LBP6030) {
        static const struct { uint8_t flag; const char *k, *v; } opts[] = {
            {0x83, "PAPER-SAVE", "OFF"},
            {0xff, "PRINT-SP-LEVEL", "MODE1"},
            {0xff, "PRINT-SP-LEVEL2", "OFF"},
            {0xff, "WRINKLE-ESCAPE-MODE", "OFF"},
        };
        for (size_t i = 0; i < sizeof(opts) / sizeof(opts[0]); i++) {
            uint8_t p1d[64];
            size_t kl = strlen(opts[i].k), vl = strlen(opts[i].v);
            memset(p1d, 0, 8);
            p1d[5] = 0x8f;
            p1d[7] = opts[i].flag;
            p1d[8] = (uint8_t)kl;
            memcpy(p1d + 9, opts[i].k, kl);
            p1d[9 + kl] = (uint8_t)vl;
            memcpy(p1d + 10 + kl, opts[i].v, vl);
            if (cpca_send(j, 0x001d, 0x00, p1d, 10 + kl + vl) < 0)
                return -1;
        }
    }

    j->header_sent = true;
    return 0;
}

static size_t build_session_and_page_hdr(const ufr_job_t *j, bool include_session, uint8_t *out)
{
    const ufr_paper_geom_t *g = &ufr_geom[j->paper];
    size_t n = 0;
    if (include_session) {
        out[n++] = 0x01;
        out[n++] = 0xc1; out[n++] = 0x85;
        put_be32(out + n, j->spec->session_ver); n += 4;
        out[n++] = 0xc2; out[n++] = 0x00;
        out[n++] = 0xd8; out[n++] = 0x84; put_be16(out + n, 600); n += 2;
        out[n++] = 0xdd; out[n++] = 0x80; out[n++] = 0xc8;
        out[n++] = 0xf0; out[n++] = 0x84; put_be16(out + n, 0x0800); n += 2;
        if (j->spec->yres != 600) {
            out[n++] = 0xe9; out[n++] = 0x84; put_be16(out + n, j->spec->yres); n += 2;
        }
        out[n++] = 0x02;
        n += pdl_put_int(out + n, 0xc3, g->pdl_code, true);
        out[n++] = 0xc5; out[n++] = 0x00;
        out[n++] = 0xc6; out[n++] = 0x00;
        out[n++] = 0x51; out[n++] = 0xf2; out[n++] = 0x00;
    }
    uint16_t e7_w = (j->spec->engine == UFR_ENGINE_LBP6030) ? g->w600 : g->jbig_w600;
    out[n++] = 0x03;
    out[n++] = 0xe7; out[n++] = 0x85;
    put_be16(out + n, e7_w);
    put_be16(out + n + 2, g->h600);
    n += 4;
    static const uint8_t page_tail[] = {0xde, 0x80, 0x00, 0xc8, 0x00, 0xca, 0xa1, 0x00, 0x00, 0xcb, 0x00};
    memcpy(out + n, page_tail, sizeof(page_tail));
    n += sizeof(page_tail);
    return n;
}

static int lbp_emit_subband(ufr_job_t *j, const uint8_t *rows_ptr, int rows_cnt, int y_pos, bool is_last)
{
    // Recursively split if compressed band record (13 + slen + 1) would reach 32768 bytes.
    long slen = lbp_encode_band(rows_ptr, j->line_stride, rows_cnt, is_last,
                                lbp_param_4bpp, j->comp_buf, (long)j->comp_cap);
    if (slen < 0 || (14 + slen) >= 0x7f00) {
        if (rows_cnt <= 1) {
            j->failed = true;
            return -1;
        }
        int half = rows_cnt / 2;
        if (lbp_emit_subband(j, rows_ptr, half, y_pos, false) < 0)
            return -1;
        return lbp_emit_subband(j, rows_ptr + (size_t)half * (size_t)j->line_stride,
                                rows_cnt - half, y_pos + half, is_last);
    }

    int32_t blk_n = 13 + (int32_t)slen + 1;
    uint8_t head[48];
    size_t hn = 0;
    head[hn++] = 0x62;
    head[hn++] = 0xe3; head[hn++] = 0x85;
    put_be16(head + hn, (uint16_t)j->dst_w);
    put_be16(head + hn + 2, (uint16_t)rows_cnt);
    hn += 4;
    hn += pdl_put_pair(head + hn, 0xe8, 0, (int16_t)y_pos, false);
    head[hn++] = 0xe1;
    head[hn++] = 0x03; // method 3 = LBP6030 delta-packbits
    hn += pdl_put_int(head + hn, 0xd7, blk_n, false);
    if (blk_n < 0x100) {
        head[hn++] = 0x9c;
        head[hn++] = (uint8_t)blk_n;
    } else {
        head[hn++] = 0x9d;
        put_be16(head + hn, (uint16_t)blk_n);
        hn += 2;
    }
    memcpy(head + hn, lbp_param_4bpp, 8);
    hn += 8;
    head[hn++] = is_last ? 0x00 : 0x01;
    put_le32(head + hn, (uint32_t)slen);
    hn += 4;

    if (pdl_write_part(j, head, hn, true) < 0)
        return -1;
    j->comp_buf[slen] = 0x80;
    return pdl_write_part(j, j->comp_buf, (size_t)slen + 1u, true);
}

static int jbig_flush_band(ufr_job_t *j)
{
    if (j->jbig_band_rows <= 0)
        return 0;
    if (ufr_jbig_finish_sdrst(&j->jbig) < 0) {
        j->failed = true;
        return -1;
    }
    int32_t blen = (int32_t)j->jbig.len;
    uint8_t head[32];
    size_t hn = 0;
    head[hn++] = 0x62;
    head[hn++] = 0xe3; head[hn++] = 0x85;
    put_be16(head + hn, (uint16_t)j->dst_w);
    put_be16(head + hn + 2, (uint16_t)j->jbig_band_rows);
    hn += 4;
    hn += pdl_put_pair(head + hn, 0xe8, 0, (int16_t)j->jbig_band_y, true);
    head[hn++] = 0xe1;
    head[hn++] = 0x05; // method 5 = Canon UFR II JBIG1
    if (blen < 0x8000) {
        head[hn++] = 0xd7;
        head[hn++] = 0xa4;
        put_be16(head + hn, (uint16_t)blen);
        hn += 2;
    } else {
        head[hn++] = 0xd7;
        head[hn++] = 0xa5;
        put_be32(head + hn, (uint32_t)blen);
        hn += 4;
    }
    if (blen < 0x10000) {
        head[hn++] = 0x9d;
        put_be16(head + hn, (uint16_t)blen);
        hn += 2;
    } else {
        head[hn++] = 0x9e;
        put_be32(head + hn, (uint32_t)blen);
        hn += 4;
    }
    if (pdl_write_part(j, head, hn, false) < 0 ||
        pdl_write_part(j, j->jbig.out, j->jbig.len, false) < 0)
        return -1;

    j->jbig_band_y += j->jbig_band_rows;
    j->jbig_band_rows = 0;
    if (j->jbig_band_y < j->dst_h)
        ufr_jbig_reset_band(&j->jbig, false, (uint32_t)j->dst_h);
    return 0;
}

static int emit_target_row(ufr_job_t *j, const uint8_t *px)
{
    if (j->cur_dst_y >= j->dst_h)
        return 0;
    const int y = j->cur_dst_y++;
    const uint8_t *drow = ufr_dither16[y & 15];
    const int scale_x = (j->dpi == 300) ? 2 : 1;

    if (j->spec->engine == UFR_ENGINE_LBP6030) {
        uint8_t *dst = j->band_raw + (size_t)j->band_rows_used * (size_t)j->line_stride;
        memset(dst, 0, (size_t)j->line_stride);
        if (px) {
            for (int x = 0; x < j->dst_w; x++) {
                int sx = x / scale_x;
                if (sx >= j->src_w)
                    break;
                uint8_t g = px_gray(px, j->src_bpp, sx);
                if (g >= 252)
                    continue;
                // 4-bpp toner pulse width: 0 = white, 14 = solid black, left pixel in high nibble.
                uint8_t nib;
                if (g <= 8) {
                    nib = 14;
                } else {
                    int inv = 255 - g;
                    int thr = drow[x & 15];
                    int q = (inv * 14 + thr) >> 8;
                    nib = (uint8_t)(q > 14 ? 14 : q < 0 ? 0 : q);
                }
                if (nib) {
                    if ((x & 1) == 0)
                        dst[x >> 1] |= (uint8_t)(nib << 4);
                    else
                        dst[x >> 1] |= nib;
                }
            }
        }
        j->band_rows_used++;
        bool page_done = (j->cur_dst_y == j->dst_h);
        if (j->band_rows_used == LBP_BAND_ROWS || page_done) {
            if (lbp_emit_subband(j, j->band_raw, j->band_rows_used, j->band_start_y, page_done) < 0)
                return -1;
            j->band_start_y += j->band_rows_used;
            j->band_rows_used = 0;
        }
    } else {
        memset(j->row_1bpp, 0, (size_t)j->line_stride);
        if (px) {
            for (int x = 0; x < j->dst_w; x++) {
                int sx = x / scale_x;
                if (sx >= j->src_w)
                    break;
                uint8_t g = px_gray(px, j->src_bpp, sx);
                if (g == 0 || (255 - (int)g) > (int)drow[x & 15])
                    j->row_1bpp[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
            }
        }
        ufr_jbig_row(&j->jbig, j->row_1bpp);
        j->jbig_band_rows++;
        if (j->jbig_band_rows == UFR_JBIG_STRIPE || j->cur_dst_y == j->dst_h) {
            if (jbig_flush_band(j) < 0)
                return -1;
        }
    }
    return 0;
}

static void ufr_free_buffers(ufr_job_t *j)
{
    if (!j)
        return;
    free(j->band_raw);
    free(j->comp_buf);
    free(j->row_1bpp);
    free(j->jbig.prev_row);
    free(j->jbig.out);
    j->band_raw = NULL;
    j->comp_buf = NULL;
    j->row_1bpp = NULL;
    j->jbig.prev_row = NULL;
    j->jbig.out = NULL;
}

static void *ufr_job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!d || !io || !io->write || !printer_driver_has_dpi(d, dpi))
        return NULL;
    if (paper < 0 || paper >= d->npapers)
        paper = 0;

    ufr_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->drv = d;
    j->spec = (const ufr_spec_t *)d->model;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;

    const ufr_paper_geom_t *g = &ufr_geom[paper];
    j->w600 = g->w600;
    j->h600 = g->h600;

    if (j->spec->engine == UFR_ENGINE_LBP6030) {
        j->dst_w = g->w600;
        j->dst_h = ((int)g->h600 * 2 + 2) / 3; // ceil(h600 * 2 / 3): A4 7016 -> 4678, Letter 6600 -> 4400
        j->line_stride = ((j->dst_w * 4 + 31) / 32) * 4;
        j->comp_cap = (size_t)LBP_BAND_ROWS * (size_t)j->line_stride * 2u + 256u;
        j->band_raw = malloc((size_t)LBP_BAND_ROWS * (size_t)j->line_stride);
        j->comp_buf = malloc(j->comp_cap);
        if (!j->band_raw || !j->comp_buf) {
            ufr_free_buffers(j);
            free(j);
            return NULL;
        }
    } else {
        j->dst_w = (j->spec->engine == UFR_ENGINE_MF3010_JBIG400) ? g->jbig_w400 : g->jbig_w600;
        j->dst_h = (j->spec->engine == UFR_ENGINE_MF3010_JBIG400) ? g->jbig_h400 : g->h600;
        j->line_stride = j->dst_w / 8;
        j->row_1bpp = malloc((size_t)j->line_stride);
        j->jbig.width = j->dst_w;
        j->jbig.row_bytes = j->line_stride;
        j->jbig.prev_row = calloc((size_t)j->line_stride, 1);
        j->jbig.cap = 32768;
        j->jbig.out = malloc(j->jbig.cap);
        if (!j->row_1bpp || !j->jbig.prev_row || !j->jbig.out) {
            ufr_free_buffers(j);
            free(j);
            return NULL;
        }
    }
    return j;
}

static int ufr_page_begin(void *job, int src_w, int src_h, int bytes_pp)
{
    ufr_job_t *j = (ufr_job_t *)job;
    if (!j || j->failed || src_w <= 0 || src_h <= 0 || (bytes_pp != 1 && bytes_pp != 3))
        return -1;
    if (!j->header_sent && ufr_emit_job_headers(j) < 0)
        return -1;
    if (j->page_close_pending) {
        uint8_t op13 = 0x13;
        if (pdl_write_part(j, &op13, 1, false) < 0)
            return -1;
        j->page_close_pending = false;
    }

    j->src_w = src_w;
    j->src_h = src_h;
    j->src_bpp = bytes_pp;
    j->cur_src_y = 0;
    j->cur_dst_y = 0;

    uint8_t hdr[96];
    size_t hn = build_session_and_page_hdr(j, j->pages == 0, hdr);
    const uint8_t body_open[6] = {0x61, 0xe6, 0x80, j->spec->e6_mode, 0xe5, 0x00};

    if (j->spec->engine == UFR_ENGINE_LBP6030) {
        j->pdl_len = 0;
        if (pdl_write_part(j, hdr, hn, false) < 0 ||
            pdl_flush_pkt(j, 0x02) < 0 ||
            pdl_send_empty_1a(j, 0x02) < 0)
            return -1;
        j->flush_acc = 0;
        j->band_rows_used = 0;
        j->band_start_y = 0;
        if (pdl_write_part(j, body_open, sizeof(body_open), true) < 0)
            return -1;
    } else {
        j->jbig_band_y = 0;
        j->jbig_band_rows = 0;
        ufr_jbig_reset_band(&j->jbig, true, (uint32_t)j->dst_h);
        if (pdl_write_part(j, hdr, hn, false) < 0 ||
            pdl_write_part(j, body_open, sizeof(body_open), false) < 0)
            return -1;
    }
    return 0;
}

static int ufr_page_line(void *job, int y, const uint8_t *px)
{
    (void)y;
    ufr_job_t *j = (ufr_job_t *)job;
    if (!j || j->failed)
        return -1;
    if (j->io.stopped && j->io.stopped(j->io.ctx)) {
        j->failed = true;
        return -1;
    }

    // Vertical mapping from input dpi (300 or 600) to engine yres (400 or 600):
    //   dpi=600 -> yres=600: 1:1
    //   dpi=300 -> yres=600: 1:2 (each input row emits 2 engine rows)
    //   dpi=600 -> yres=400: 3:2 Bresenham ((src_y + 1)*400 / 600 - src_y*400 / 600 -> 1,1,0 pattern,
    //                        with ceil match for LBP6030 h400)
    //   dpi=300 -> yres=400: 3:4 Bresenham ((src_y + 1)*4 / 3 - src_y*4 / 3 -> 1,1,2 pattern)
    int s0 = j->cur_src_y;
    j->cur_src_y++;
    int target_end;
    if (j->spec->yres == 600) {
        target_end = (j->dpi == 300) ? (s0 + 1) * 2 : (s0 + 1);
    } else if (j->dpi == 300) {
        target_end = ((s0 + 1) * 4 + 2) / 3;
    } else {
        target_end = ((s0 + 1) * 2 + 2) / 3;
    }
    if (target_end > j->dst_h)
        target_end = j->dst_h;
    while (j->cur_dst_y < target_end) {
        if (emit_target_row(j, px) < 0)
            return -1;
    }
    return 0;
}

static int ufr_page_end(void *job)
{
    ufr_job_t *j = (ufr_job_t *)job;
    if (!j || j->failed)
        return -1;
    while (j->cur_dst_y < j->dst_h) {
        if (emit_target_row(j, NULL) < 0)
            return -1;
    }
    if (j->spec->engine == UFR_ENGINE_LBP6030) {
        uint8_t op13 = 0x13;
        if (pdl_write_part(j, &op13, 1, true) < 0 || pdl_flush_pkt(j, 0x02) < 0)
            return -1;
    } else {
        if (j->jbig_band_rows > 0 && jbig_flush_band(j) < 0)
            return -1;
        j->page_close_pending = true;
    }
    j->pages++;
    return 0;
}

static int ufr_job_end(void *job)
{
    ufr_job_t *j = (ufr_job_t *)job;
    if (!j)
        return -1;
    int rc = j->failed ? -1 : 0;
    if (rc == 0 && j->pages > 0) {
        if (j->spec->engine == UFR_ENGINE_LBP6030) {
            static const uint8_t end_pdl[3] = {0x01, 0x12, 0x11};
            if (cpca_send(j, 0x001a, 0x02, end_pdl, sizeof(end_pdl)) < 0 ||
                pdl_send_empty_1a(j, 0x00) < 0)
                rc = -1;
        } else {
            if (pdl_flush_pkt(j, 0x02) < 0)
                rc = -1;
            if (rc == 0) {
                uint8_t final_1a[4] = {0x01, 0x13, 0x12, 0x11};
                if (j->page_close_pending) {
                    j->page_close_pending = false;
                    if (cpca_send(j, 0x001a, 0x00, final_1a, 4) < 0)
                        rc = -1;
                } else {
                    uint8_t end_only[3] = {0x01, 0x12, 0x11};
                    if (cpca_send(j, 0x001a, 0x00, end_only, 3) < 0)
                        rc = -1;
                }
            }
        }
        if (rc == 0) {
            uint8_t pcnt[6] = {0x01, 0x13, 0, 0, 0, 0};
            put_be32(pcnt + 2, (uint32_t)j->pages);
            if (cpca_send(j, 0x0019, 0x00, NULL, 0) < 0 ||
                cpca_send(j, 0x0015, 0x00, pcnt, sizeof(pcnt)) < 0 ||
                cpca_send(j, 0x0016, 0x00, NULL, 0) < 0 ||
                cpca_send(j, 0x0012, 0x00, pcnt, sizeof(pcnt)) < 0)
                rc = -1;
        }
        if (rc == 0) {
            // Remaining bytes: 0x0012(6B) = 26B + 0x0013(1B) = 21B -> +47B total job size
            uint32_t total = (uint32_t)(j->bytes_sent + 26u + 21u);
            uint8_t psize[6] = {0x07, 0xd6, 0, 0, 0, 0};
            put_be32(psize + 2, total);
            uint8_t z = 0x00;
            if (cpca_send(j, 0x0012, 0x00, psize, sizeof(psize)) < 0 ||
                cpca_send(j, 0x0013, 0x00, &z, 1) < 0)
                rc = -1;
        }
    }
    ufr_free_buffers(j);
    free(j);
    return rc;
}

static int ufr_test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    int use_dpi = printer_driver_has_dpi(d, dpi) ? dpi : 600;
    void *job = ufr_job_begin(d, io, use_dpi, 0);
    if (!job)
        return -1;
    const int w = (use_dpi == 300) ? 2480 : 4958;
    const int h = (use_dpi == 300) ? 3508 : 7016;
    uint8_t *row = malloc((size_t)w);
    if (!row) {
        ufr_job_end(job);
        return -1;
    }
    int rc = ufr_page_begin(job, w, h, 1);
    int border = use_dpi / 2;
    int thick = use_dpi / 30;
    for (int y = 0; rc == 0 && y < h; y++) {
        memset(row, 255, (size_t)w);
        if (y >= border && y < h - border) {
            if (y < border + thick || y >= h - border - thick)
                memset(row + border, 0, (size_t)(w - 2 * border));
            else {
                memset(row + border, 0, (size_t)thick);
                memset(row + w - border - thick, 0, (size_t)thick);
            }
        }
        rc = ufr_page_line(job, y, row);
        if (io->progress && (y & 63) == 63)
            io->progress(io->ctx, y, h);
    }
    if (rc == 0)
        rc = ufr_page_end(job);
    free(row);
    int end_rc = ufr_job_end(job);
    return (rc < 0 || end_rc < 0) ? -1 : 0;
}

const printer_driver_t canon_lbp6030_driver = {
    .id = "canon-lbp6030",
    .make_model = "Canon LBP6030 / LBP6040 / LBP6018L / LBP6230 (UFR II LT)",
    .usb_mfg = "Canon",
    .usb_mdl = "LBP6030/6040/6018L",
    .usb_vid = 0x04a9,
    .usb_pid = 0x2795,
    .color = false,
    .scanner = false,
    .duplex = DUPLEX_NONE,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = ufr_papers,
    .npapers = (int)(sizeof(ufr_papers) / sizeof(ufr_papers[0])),
    .margin_left = 500,
    .margin_right = 500,
    .margin_top = 500,
    .margin_bottom = 500,
    .model = &spec_lbp6030,
    .job_begin = ufr_job_begin,
    .page_begin = ufr_page_begin,
    .page_line = ufr_page_line,
    .page_end = ufr_page_end,
    .job_end = ufr_job_end,
    .test_page = ufr_test_page,
};

const printer_driver_t canon_ufrii_jbig_driver = {
    .id = "canon-ufrii-jbig",
    .make_model = "Canon i-SENSYS MF3010 (UFR II LT JBIG)",
    .usb_mfg = "Canon",
    .usb_mdl = "MF3010",
    .usb_vid = 0x04a9,
    .usb_pid = 0x2759,
    .color = false,
    .scanner = true,
    .duplex = DUPLEX_NONE,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = ufr_papers,
    .npapers = (int)(sizeof(ufr_papers) / sizeof(ufr_papers[0])),
    .margin_left = 500,
    .margin_right = 500,
    .margin_top = 500,
    .margin_bottom = 500,
    .model = &spec_mf3010,
    .job_begin = ufr_job_begin,
    .page_begin = ufr_page_begin,
    .page_line = ufr_page_line,
    .page_end = ufr_page_end,
    .job_end = ufr_job_end,
    .test_page = ufr_test_page,
};

const printer_driver_t canon_ufrii_jbig600_driver = {
    .id = "canon-ufrii-jbig600",
    .make_model = "Canon LBP151 / LBP161 / LBP252 / MF4360 (UFR II JBIG)",
    .usb_mfg = "Canon",
    .usb_mdl = "LBP161/LBP162",
    .usb_vid = 0,
    .usb_pid = 0,
    .color = false,
    .scanner = false,
    .duplex = DUPLEX_ROTATED,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = ufr_papers,
    .npapers = (int)(sizeof(ufr_papers) / sizeof(ufr_papers[0])),
    .margin_left = 500,
    .margin_right = 500,
    .margin_top = 500,
    .margin_bottom = 500,
    .model = &spec_jbig600,
    .job_begin = ufr_job_begin,
    .page_begin = ufr_page_begin,
    .page_line = ufr_page_line,
    .page_end = ufr_page_end,
    .job_end = ufr_job_end,
    .test_page = ufr_test_page,
};
