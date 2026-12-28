// Clean-room MIT host regression tests for:
// 1. jbig1_enc.c bit-exactness against a bit-by-bit ITU-T T.82 reference oracle
//    across arbitrary (including non-byte-multiple) widths, TPBON/no_tp, stripe
//    boundaries, carry chains, and aligned/unaligned zero runs.
// 2. HP LaserJet 1020 (03f0:2b17) streaming 1200x600 dpi (ZJI_VIDEO_BPP=2) HD
//    ZjStream framing, 4.064 mm border clipping, edge-preserving 2:1 vertical
//    reduction (decoded back with a clean-room ITU-T T.82 QM decoder), and
//    HP 1018/1022 (03f0:4117) 600-dpi-only enforcement.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jbig1_enc.h"
#include "printer_driver.h"

extern const printer_driver_t hp_zjstream_driver;
extern const printer_driver_t hp_zjstream_1018_driver;

static int s_checks;
static int s_failures;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        s_checks++;                                                                    \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            s_failures++;                                                              \
        }                                                                              \
    } while (0)

typedef struct {
    uint8_t *data;
    size_t len, cap;
} buf_t;

static int buf_emit(void *ctx, const uint8_t *data, size_t len)
{
    buf_t *b = ctx;
    if (b->len + len > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 4096;
        while (ncap < b->len + len)
            ncap *= 2;
        uint8_t *nd = realloc(b->data, ncap);
        if (!nd)
            return -1;
        b->data = nd;
        b->cap = ncap;
    }
    if (len)
        memcpy(b->data + b->len, data, len);
    b->len += len;
    return 0;
}

// ---------------------------------------------------------------------------
// Unoptimized bit-by-bit ITU-T T.82 QM reference oracle + decoder

typedef struct {
    uint16_t qe;
    uint8_t nlps, nmps, sw;
} ref_qm_t;

static const ref_qm_t ref_tab[113] = {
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
    int width, height, row_bytes, lines;
    uint32_t l0;
    bool ltp_old, no_tp;
    uint32_t qm_c, qm_a, qm_sc;
    int qm_ct, qm_buf;
    uint8_t st[1024];
    uint8_t *prev_row;
    buf_t out;
} ref_enc_t;

static void ref_put(ref_enc_t *e, uint8_t b)
{
    buf_emit(&e->out, &b, 1);
}

static void ref_init_stripe(ref_enc_t *e, bool reset)
{
    if (reset)
        memset(e->st, 0, sizeof(e->st));
    e->qm_c = 0;
    e->qm_a = 0x10000u;
    e->qm_sc = 0;
    e->qm_ct = 11;
    e->qm_buf = -1;
}

static void ref_byte_out(ref_enc_t *e)
{
    uint32_t temp = e->qm_c >> 19;
    if (temp > 0xffu) {
        if (e->qm_buf >= 0) {
            uint8_t b = (uint8_t)(e->qm_buf + 1);
            ref_put(e, b);
            if (b == 0xff)
                ref_put(e, 0x00);
        }
        for (; e->qm_sc; e->qm_sc--)
            ref_put(e, 0x00);
        e->qm_buf = (int)(temp & 0xffu);
    } else if (temp == 0xffu) {
        e->qm_sc++;
    } else {
        if (e->qm_buf >= 0)
            ref_put(e, (uint8_t)e->qm_buf);
        for (; e->qm_sc; e->qm_sc--) {
            ref_put(e, 0xff);
            ref_put(e, 0x00);
        }
        e->qm_buf = (int)temp;
    }
    e->qm_c &= 0x7ffffu;
    e->qm_ct = 8;
}

static void ref_qm_encode(ref_enc_t *e, int cx, int pix)
{
    uint8_t entry = e->st[cx];
    uint8_t ss = entry & 0x7fu;
    uint8_t mps = (uint8_t)(entry >> 7);
    uint32_t qe = ref_tab[ss].qe;
    if (pix != mps) {
        e->qm_a -= qe;
        if (e->qm_a >= qe) {
            e->qm_c += e->qm_a;
            e->qm_a = qe;
        }
        mps ^= ref_tab[ss].sw;
        e->st[cx] = (uint8_t)((mps << 7) | ref_tab[ss].nlps);
    } else {
        e->qm_a -= qe;
        if (e->qm_a & 0xffff8000u)
            return;
        if (e->qm_a < qe) {
            e->qm_c += e->qm_a;
            e->qm_a = qe;
        }
        e->st[cx] = (uint8_t)((mps << 7) | ref_tab[ss].nmps);
    }
    do {
        e->qm_a <<= 1;
        e->qm_c <<= 1;
        if (--e->qm_ct == 0)
            ref_byte_out(e);
    } while (e->qm_a < 0x8000u);
}

static void ref_flush_stripe(ref_enc_t *e)
{
    uint32_t temp = (e->qm_a - 1u + e->qm_c) & 0xffff0000u;
    e->qm_c = (temp < e->qm_c) ? (temp + 0x8000u) : temp;
    e->qm_c <<= e->qm_ct;
    if (e->qm_c & 0xf8000000u) {
        if (e->qm_buf >= 0) {
            uint8_t b = (uint8_t)(e->qm_buf + 1);
            ref_put(e, b);
            if (b == 0xff)
                ref_put(e, 0x00);
        }
        if (e->qm_c & 0x07fff800u) {
            for (; e->qm_sc; e->qm_sc--)
                ref_put(e, 0x00);
        }
    } else {
        if (e->qm_buf >= 0)
            ref_put(e, (uint8_t)e->qm_buf);
        for (; e->qm_sc; e->qm_sc--) {
            ref_put(e, 0xff);
            ref_put(e, 0x00);
        }
    }
    if (e->qm_c & 0x07fff800u) {
        uint8_t b1 = (uint8_t)((e->qm_c >> 19) & 0xffu);
        ref_put(e, b1);
        if (b1 == 0xff)
            ref_put(e, 0x00);
        if (e->qm_c & 0x0007f800u) {
            uint8_t b2 = (uint8_t)((e->qm_c >> 11) & 0xffu);
            ref_put(e, b2);
            if (b2 == 0xff)
                ref_put(e, 0x00);
        }
    }
    ref_put(e, 0xff);
    ref_put(e, 0x02);
}

static void ref_row(ref_enc_t *e, const uint8_t *row_bits)
{
    bool ltp = false;
    if (!e->no_tp) {
        if (row_bits) {
            ltp = memcmp(row_bits, e->prev_row, (size_t)e->row_bytes) == 0;
        } else {
            ltp = true;
            for (int i = 0; i < e->row_bytes; i++) {
                if (e->prev_row[i] != 0) {
                    ltp = false;
                    break;
                }
            }
        }
        ref_qm_encode(e, 0x195, ltp == e->ltp_old ? 1 : 0);
    }
    e->ltp_old = ltp;
    if (!ltp) {
        uint32_t h1 = 0;
        uint32_t h2 = (uint32_t)e->prev_row[0] << 8;
        int bytes = e->row_bytes;
        for (int byte_i = 0; byte_i < bytes; byte_i++) {
            h1 |= row_bits ? row_bits[byte_i] : 0;
            if (byte_i + 1 < bytes)
                h2 |= e->prev_row[byte_i + 1];
            const int bits = byte_i + 1 < bytes ? 8 : e->width - 8 * byte_i;
            for (int bit = 0; bit < bits; bit++) {
                h1 <<= 1;
                h2 <<= 1;
                int cx = (int)(((h2 >> 10) & 0x3f0u) | ((h1 >> 9) & 0x00fu));
                ref_qm_encode(e, cx, (int)((h1 >> 8) & 1u));
            }
        }
        if (row_bits)
            memcpy(e->prev_row, row_bits, (size_t)e->row_bytes);
        else
            memset(e->prev_row, 0, (size_t)e->row_bytes);
    }
    e->lines++;
    if (((uint32_t)e->lines % e->l0) == 0 && e->lines < e->height) {
        ref_flush_stripe(e);
        ref_init_stripe(e, false);
    }
}

static void ref_finish(ref_enc_t *e, bool pad_word)
{
    ref_flush_stripe(e);
    if (pad_word) {
        while (e->out.len & 3u)
            ref_put(e, 0x00);
    }
}

// Clean-room ITU-T T.82 QM arithmetic decoder for verifying decoded 1200x600 pixels
typedef struct {
    const uint8_t *p, *end;
    uint32_t c, a;
    int ct;
    bool nopadding;
    uint8_t st[1024];
} qm_dec_t;

static void qm_dec_bytein(qm_dec_t *d)
{
    if (d->p < d->end) {
        if (*d->p == 0xff) {
            if (d->p + 1 < d->end && d->p[1] > 0x00) {
                d->c += 0xff00u;
                d->ct = 8;
                return;
            }
            if (d->p + 1 < d->end && d->p[1] == 0x00) {
                d->c += 0xff00u;
                d->p += 2;
                d->ct = 8;
                return;
            }
        }
        d->c += (uint32_t)(*d->p++) << 8;
    } else {
        d->c += 0xff00u;
    }
    d->ct = 8;
}

static void qm_dec_init_stripe(qm_dec_t *d, const uint8_t *p, const uint8_t *end, bool reset)
{
    if (reset)
        memset(d->st, 0, sizeof(d->st));
    d->p = p;
    d->end = end;
    d->c = 0;
    qm_dec_bytein(d);
    d->c <<= 8;
    qm_dec_bytein(d);
    d->c <<= 7;
    d->ct -= 7;
    d->a = 0x8000u;
}

static int qm_dec_bit(qm_dec_t *d, int cx)
{
    uint8_t entry = d->st[cx];
    uint8_t ss = entry & 0x7fu;
    uint8_t mps = (uint8_t)(entry >> 7);
    uint32_t qe = ref_tab[ss].qe;
    d->a -= qe;
    int pix;
    if ((d->c >> 16) < d->a) {
        if (d->a & 0x8000u)
            return mps;
        if (d->a < qe) {
            pix = 1 - mps;
            if (ref_tab[ss].sw)
                mps ^= 1u;
            d->st[cx] = (uint8_t)((mps << 7) | ref_tab[ss].nlps);
        } else {
            pix = mps;
            d->st[cx] = (uint8_t)((mps << 7) | ref_tab[ss].nmps);
        }
    } else {
        d->c -= d->a << 16;
        if (d->a < qe) {
            d->a = qe;
            pix = mps;
            d->st[cx] = (uint8_t)((mps << 7) | ref_tab[ss].nmps);
        } else {
            d->a = qe;
            pix = 1 - mps;
            if (ref_tab[ss].sw)
                mps ^= 1u;
            d->st[cx] = (uint8_t)((mps << 7) | ref_tab[ss].nlps);
        }
    }
    do {
        if (d->ct == 0)
            qm_dec_bytein(d);
        d->a <<= 1;
        d->c <<= 1;
        d->ct--;
    } while (!(d->a & 0x8000u));
    return pix;
}

static bool jbig1_decode_bitmap(const uint8_t *bih, const uint8_t *bid, size_t bid_len, uint8_t *out_bits)
{
    uint32_t width = (uint32_t)bih[4] << 24 | (uint32_t)bih[5] << 16 | (uint32_t)bih[6] << 8 | bih[7];
    uint32_t height = (uint32_t)bih[8] << 24 | (uint32_t)bih[9] << 16 | (uint32_t)bih[10] << 8 | bih[11];
    uint32_t l0 = (uint32_t)bih[12] << 24 | (uint32_t)bih[13] << 16 | (uint32_t)bih[14] << 8 | bih[15];
    bool tpbon = (bih[19] & 0x08u) != 0;
    size_t row_bytes = (width + 7u) / 8u;
    memset(out_bits, 0, row_bytes * height);

    qm_dec_t dec;
    size_t pos = 0;
    bool ltp = false;
    bool first_stripe = true;
    for (uint32_t y0 = 0; y0 < height; y0 += l0) {
        size_t s_end = pos;
        while (s_end + 1 < bid_len) {
            if (bid[s_end] == 0xff && bid[s_end + 1] == 0x02)
                break;
            if (bid[s_end] == 0xff && bid[s_end + 1] == 0x00) {
                s_end += 2;
                continue;
            }
            s_end++;
        }
        if (s_end + 1 >= bid_len)
            return false;
        qm_dec_init_stripe(&dec, bid + pos, bid + s_end, first_stripe);
        first_stripe = false;
        pos = s_end + 2;

        uint32_t y1 = y0 + l0 < height ? y0 + l0 : height;
        for (uint32_t y = y0; y < y1; y++) {
            uint8_t *cur = out_bits + y * row_bytes;
            const uint8_t *prv = y ? (out_bits + (y - 1) * row_bytes) : NULL;
            if (tpbon) {
                int slntp = qm_dec_bit(&dec, 0x195);
                if (!slntp)
                    ltp = !ltp;
            }
            if (ltp) {
                if (prv)
                    memcpy(cur, prv, row_bytes);
                continue;
            }
            for (uint32_t x = 0; x < width; x++) {
                int cx = 0;
                // LRLTWO 2-line template:
                // previous row: (x-3 .. x+2) -> bits 9..4 of cx
                for (int dx = -3; dx <= 2; dx++) {
                    int px = (int)x + dx;
                    int b = (prv && px >= 0 && (uint32_t)px < width)
                                ? ((prv[px >> 3] >> (7 - (px & 7))) & 1)
                                : 0;
                    cx = (cx << 1) | b;
                }
                // current row: (x-4 .. x-1) -> bits 3..0 of cx
                for (int dx = -4; dx <= -1; dx++) {
                    int px = (int)x + dx;
                    int b = (px >= 0) ? ((cur[px >> 3] >> (7 - (px & 7))) & 1) : 0;
                    cx = (cx << 1) | b;
                }
                int bit = qm_dec_bit(&dec, cx);
                if (bit)
                    cur[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
            }
        }
    }
    return true;
}

static uint32_t prng_next(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void test_jbig1_bit_exact(void)
{
    static const int widths[] = {8, 15, 16, 31, 32, 33, 63, 64, 65, 127, 128, 129, 255, 256, 621, 4961, 4992, 9536, 9600};
    uint32_t rng = 0x13579bdfu;

    for (size_t wi = 0; wi < sizeof(widths) / sizeof(widths[0]); wi++) {
        const int w = widths[wi];
        const int h = (w >= 4000) ? 140 : 260;
        const int rb = (w + 7) / 8;
        const uint32_t l0 = (wi % 3 == 0) ? 128u : (wi % 3 == 1 ? 17u : 3u);
        const bool pad = (wi & 1u) != 0;

        for (int no_tp = 0; no_tp <= 1; no_tp++) {
            buf_t fast_out = {0};
            jbig1_enc_t fast;
            CHECK(jbig1_enc_init(&fast, w, h, l0, buf_emit, &fast_out) == 0);
            fast.no_tp = (no_tp != 0);

            ref_enc_t ref = {
                .width = w, .height = h, .row_bytes = rb, .l0 = l0, .no_tp = (no_tp != 0),
                .prev_row = calloc((size_t)rb, 1),
            };
            ref_init_stripe(&ref, true);

            uint8_t *row = calloc((size_t)rb, 1);
            uint8_t *prev_copy = calloc((size_t)rb, 1);
            for (int y = 0; y < h; y++) {
                const uint8_t *arg = row;
                int mode = y % 11;
                if (mode == 0 || mode == 1) {
                    // Pure NULL blank row
                    arg = NULL;
                } else if (mode == 2) {
                    // Explicit all-zero non-NULL buffer (followed by NULL on next cycle!)
                    memset(row, 0, (size_t)rb);
                } else if (mode == 3) {
                    // Repeat previous row verbatim to trigger LTP
                    memcpy(row, prev_copy, (size_t)rb);
                } else if (mode == 4 || mode == 5) {
                    // Mostly zero row with isolated single-bit islands at varied bit offsets
                    memset(row, 0, (size_t)rb);
                    int nspots = 1 + (int)(prng_next(&rng) % 6u);
                    for (int s = 0; s < nspots; s++) {
                        int px = (int)(prng_next(&rng) % (uint32_t)w);
                        row[px >> 3] |= (uint8_t)(0x80u >> (px & 7));
                    }
                } else if (mode == 6) {
                    // Boundary probe: bits in last 2 pixels of byte 4k+3 and top 2 pixels of byte 4k+4
                    memset(row, 0, (size_t)rb);
                    for (int b = 0; b < rb; b += 7) {
                        int bit = (int)((y + b) & 7);
                        if (b * 8 + bit < w)
                            row[b] |= (uint8_t)(0x80u >> bit);
                    }
                } else {
                    // Dense pseudorandom bits (masking unused tail bits cleanly or leaving arbitrary tail)
                    for (int b = 0; b < rb; b++)
                        row[b] = (uint8_t)(prng_next(&rng) & 0xffu);
                }

                if (arg)
                    memcpy(prev_copy, arg, (size_t)rb);
                else
                    memset(prev_copy, 0, (size_t)rb);

                CHECK(jbig1_enc_row(&fast, arg) == 0);
                ref_row(&ref, arg);
            }

            CHECK(jbig1_enc_finish(&fast, pad) == 0);
            ref_finish(&ref, pad);

            CHECK(fast_out.len == ref.out.len &&
                  memcmp(fast_out.data, ref.out.data, fast_out.len) == 0);

            // Round-trip decode on TPBON / standard BIH case for representative widths
            if (!no_tp && !pad && (w == 65 || w == 621 || w == 9600)) {
                uint8_t bih[20];
                jbig1_enc_bih(&fast, bih);
                uint8_t *decoded = malloc((size_t)rb * (size_t)h);
                CHECK(jbig1_decode_bitmap(bih, fast_out.data, fast_out.len, decoded));
                free(decoded);
            }

            jbig1_enc_free(&fast);
            free(fast_out.data);
            free(ref.prev_row);
            free(ref.out.data);
            free(row);
            free(prev_copy);
        }
    }
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}

static bool parse_zjs_single_page(const buf_t *stream, uint32_t *video_x, uint32_t *video_y,
                                  uint32_t *video_bpp, uint32_t *raster_x, uint32_t *raster_y,
                                  uint32_t *res_x, uint32_t *res_y, uint8_t bih_out[20], buf_t *bid_out)
{
    size_t pos = 0;
    while (pos + 4 <= stream->len && memcmp(stream->data + pos, "JZJZ", 4) != 0)
        pos++;
    if (pos + 4 > stream->len)
        return false;
    pos += 4;
    bool got_page = false, got_bih = false, got_end = false;
    while (pos + 16 <= stream->len) {
        const uint8_t *hdr = stream->data + pos;
        uint32_t clen = be32(hdr), ctype = be32(hdr + 4), items = be32(hdr + 8);
        if (clen < 16 || pos + clen > stream->len || be16(hdr + 14) != 0x5a5au)
            return false;
        const uint8_t *pay = hdr + 16;
        size_t plen = clen - 16u;
        pos += clen;
        if (ctype == 2) {
            for (uint32_t i = 0; i < items && (size_t)(i + 1) * 12u <= plen; i++) {
                uint16_t id = be16(pay + i * 12u + 4u);
                uint32_t val = be32(pay + i * 12u + 8u);
                if (id == 17) *video_x = val;
                else if (id == 18) *video_y = val;
                else if (id == 16) *video_bpp = val;
                else if (id == 12) *raster_x = val;
                else if (id == 13) *raster_y = val;
                else if (id == 8) *res_x = val;
                else if (id == 9) *res_y = val;
            }
            got_page = true;
        } else if (ctype == 4) {
            if (plen != 20)
                return false;
            memcpy(bih_out, pay, 20);
            got_bih = true;
        } else if (ctype == 5) {
            if (buf_emit(bid_out, pay, plen) < 0)
                return false;
        } else if (ctype == 1) {
            got_end = true;
            break;
        }
    }
    return got_page && got_bih && got_end && bid_out->len > 0;
}

static int bit_at(const uint8_t *bmp, int stride, int x, int y)
{
    return (bmp[(size_t)y * (size_t)stride + (size_t)(x >> 3)] >> (7 - (x & 7))) & 1;
}

static void test_hp1020_hd_streaming(void)
{
    const printer_driver_t *d1020 = &hp_zjstream_driver;
    const printer_driver_t *d1018 = &hp_zjstream_1018_driver;

    // 1. HP 1018 must reject 1200 dpi while remaining byte-identical to HP 1020 at 600 dpi
    buf_t dummy = {0};
    printer_io_t io = {.write = buf_emit, .ctx = &dummy};
    CHECK(d1018->job_begin(d1018, &io, 1200, 0) == NULL);

    buf_t zjs_1020_600 = {0}, zjs_1018_600 = {0};
    printer_io_t io1 = {.write = buf_emit, .ctx = &zjs_1020_600};
    printer_io_t io2 = {.write = buf_emit, .ctx = &zjs_1018_600};
    CHECK(d1020->test_page(d1020, &io1, 600, "600") == 0);
    CHECK(d1018->test_page(d1018, &io2, 600, "600") == 0);
    CHECK(zjs_1020_600.len == zjs_1018_600.len &&
          memcmp(zjs_1020_600.data, zjs_1018_600.data, zjs_1020_600.len) == 0);
    free(zjs_1020_600.data);
    free(zjs_1018_600.data);

    // 2. HP 1020 A4 1200x1200 streaming -> 1200x600 (ZJI_VIDEO_BPP=2) pixel-level verification
    const int src_w = 9921, src_h = 14031;
    buf_t hd_stream = {0};
    io.ctx = &hd_stream;
    void *job = d1020->job_begin(d1020, &io, 1200, 0 /* A4 */);
    CHECK(job != NULL);
    CHECK(d1020->page_begin(job, src_w, src_h, 1) == 0);

    uint8_t *line = malloc((size_t)src_w);
    for (int y = 0; y < src_h; y++) {
        const uint8_t *px = NULL;
        // (a) Unprintable border noise (top y=50, bottom y=13950, left/right borders on y=192+20)
        if (y == 50 || y == 13950) {
            memset(line, 0x00, (size_t)src_w); // solid black outside top/bottom printable region -> must clip!
            px = line;
        } else if (y == 192 + 20) {
            // Even rel_y = 20 -> output row 10: isolated 1-row even horizontal hairline + border black dots
            memset(line, 0xff, (size_t)src_w);
            memset(line, 0x00, 192);                    // left unprintable border -> must clip!
            memset(line + 192 + 9536, 0x00, src_w - (192 + 9536)); // right unprintable border -> must clip!
            memset(line + 192 + 100, 0x00, 64);         // printable [100..163]
            px = line;
        } else if (y == 192 + 41) {
            // Odd rel_y = 41 -> output row 20: isolated 1-row odd horizontal hairline (white above & below!)
            memset(line, 0xff, (size_t)src_w);
            memset(line + 192 + 300, 0x00, 64);         // printable [300..363] -> must survive in output row 20!
            px = line;
        } else if (y == 192 + 61 || y == 192 + 62) {
            // 2-row horizontal stroke straddling pair boundary (odd rel_y=61, even rel_y=62):
            // must NOT thicken to 2 output rows (row 30 stays white, row 31 is black)!
            memset(line, 0xff, (size_t)src_w);
            memset(line + 192 + 500, 0x00, 64);
            px = line;
        }
        CHECK(d1020->page_line(job, y, px) == 0);
    }
    free(line);
    CHECK(d1020->page_end(job) == 0);
    CHECK(d1020->job_end(job) == 0);

    uint32_t vx = 0, vy = 0, vbpp = 0, rx = 0, ry = 0, resx = 0, resy = 0;
    uint8_t bih[20];
    buf_t bid = {0};
    CHECK(parse_zjs_single_page(&hd_stream, &vx, &vy, &vbpp, &rx, &ry, &resx, &resy, bih, &bid));
    CHECK(vx == 4768 && vy == 6824 && vbpp == 2 && rx == 9600 && ry == 6824 && resx == 600 && resy == 600);

    const int stride = 9600 / 8; // 1200 bytes
    uint8_t *bmp = malloc((size_t)stride * 6824u);
    CHECK(jbig1_decode_bitmap(bih, bid.data, bid.len, bmp));

    // Verify top/bottom/left/right clipped borders left zero stray black dots
    CHECK(bit_at(bmp, stride, 0, 0) == 0 && bit_at(bmp, stride, 500, 0) == 0);
    CHECK(bit_at(bmp, stride, 0, 6823) == 0 && bit_at(bmp, stride, 500, 6823) == 0);
    CHECK(bit_at(bmp, stride, 0, 10) == 0 && bit_at(bmp, stride, 99, 10) == 0);
    CHECK(bit_at(bmp, stride, 9535, 10) == 0 && bit_at(bmp, stride, 9599, 10) == 0);

    // Verify even-row hairline at output row 10 [100..163]
    CHECK(bit_at(bmp, stride, 100, 10) == 1 && bit_at(bmp, stride, 163, 10) == 1);
    CHECK(bit_at(bmp, stride, 120, 9) == 0 && bit_at(bmp, stride, 120, 11) == 0);

    // Verify isolated odd-row hairline survived at output row 20 [300..363]
    CHECK(bit_at(bmp, stride, 300, 20) == 1 && bit_at(bmp, stride, 363, 20) == 1);
    CHECK(bit_at(bmp, stride, 320, 19) == 0 && bit_at(bmp, stride, 320, 21) == 0);

    // Verify 2-row straddling stroke (rel_y 61..62) stays 1 output row thick (row 30 white, row 31 black)
    CHECK(bit_at(bmp, stride, 520, 30) == 0 && bit_at(bmp, stride, 520, 31) == 1 &&
          bit_at(bmp, stride, 520, 32) == 0);

    free(bmp);
    free(bid.data);
    free(hd_stream.data);

    // 3. Letter paper (index 1) 24-bit RGB 1200 dpi streaming geometry verification
    buf_t letter_stream = {0};
    io.ctx = &letter_stream;
    void *ljob = d1020->job_begin(d1020, &io, 1200, 1 /* Letter */);
    CHECK(ljob != NULL);
    CHECK(d1020->page_begin(ljob, 10200, 400, 3) == 0);
    uint8_t *rgb = malloc(10200u * 3u);
    memset(rgb, 0xff, 10200u * 3u);
    memset(rgb + (192u + 50u) * 3u, 0x00, 30u * 3u);
    for (int y = 0; y < 400; y++)
        CHECK(d1020->page_line(ljob, y, y == 192 + 10 ? rgb : NULL) == 0);
    free(rgb);
    CHECK(d1020->page_end(ljob) == 0);
    CHECK(d1020->job_end(ljob) == 0);

    buf_t lbid = {0};
    CHECK(parse_zjs_single_page(&letter_stream, &vx, &vy, &vbpp, &rx, &ry, &resx, &resy, bih, &lbid));
    CHECK(vx == 4908 && vy == 6408 && vbpp == 2 && rx == 9856 && ry == 6408 && resx == 600 && resy == 600);
    free(lbid.data);
    free(letter_stream.data);
}

int main(void)
{
    test_jbig1_bit_exact();
    test_hp1020_hd_streaming();
    if (s_failures) {
        fprintf(stderr, "jbig1_hd_host: %d failure(s) out of %d checks\n", s_failures, s_checks);
        return 1;
    }
    printf("jbig1_hd_host: all checks passed (%d checks)\n", s_checks);
    return 0;
}
