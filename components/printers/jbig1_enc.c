// Clean-room MIT streaming ITU-T T.82 (JBIG1) QM-coder encoder.
// Produces D=0, P=1, ORDER=0x03 (ILEAVE|SMID), OPTIONS=0x48 (LRLTWO|TPBON) with SDNORM.
#include "jbig1_enc.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint16_t qe;
    uint8_t nlps;
    uint8_t nmps;
    uint8_t sw;
} qm_state_t;

// ITU-T T.82 Table 24 (113 states): LPS probability Qe and next state transitions.
static const qm_state_t qm_tab[113] = {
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

static int bid_flush(jbig1_enc_t *e, bool pad_word)
{
    if (e->failed)
        return -1;
    if (pad_word) {
        while (e->bid_used & 3u)
            e->bid_buf[e->bid_used++] = 0x00;
    }
    if (e->bid_used == 0)
        return 0;
    int rc = e->emit(e->emit_ctx, e->bid_buf, e->bid_used);
    if (rc < 0)
        e->failed = true;
    e->bid_used = 0;
    return e->failed ? -1 : 0;
}

static int bid_byte(jbig1_enc_t *e, uint8_t b)
{
    if (e->failed)
        return -1;
    if (e->bid_used >= sizeof(e->bid_buf) - 4u && bid_flush(e, false))
        return -1;
    e->bid_buf[e->bid_used++] = b;
    return 0;
}

static void qm_init_stripe(jbig1_enc_t *e, bool reset_contexts)
{
    if (reset_contexts)
        memset(e->st, 0, sizeof(e->st));
    e->qm_c = 0;
    e->qm_a = 0x10000u;
    e->qm_sc = 0;
    e->qm_ct = 11;
    e->qm_buf = -1;
}

static void qm_byte_out(jbig1_enc_t *e)
{
    uint32_t temp = e->qm_c >> 19;
    if (temp > 0xffu) {
        if (e->qm_buf >= 0) {
            uint8_t b = (uint8_t)(e->qm_buf + 1);
            bid_byte(e, b);
            if (b == 0xff)
                bid_byte(e, 0x00);
        }
        for (; e->qm_sc; e->qm_sc--)
            bid_byte(e, 0x00);
        e->qm_buf = (int)(temp & 0xffu);
    } else if (temp == 0xffu) {
        e->qm_sc++;
    } else {
        if (e->qm_buf >= 0)
            bid_byte(e, (uint8_t)e->qm_buf);
        for (; e->qm_sc; e->qm_sc--) {
            bid_byte(e, 0xff);
            bid_byte(e, 0x00);
        }
        e->qm_buf = (int)temp;
    }
    e->qm_c &= 0x7ffffu;
    e->qm_ct = 8;
}

#if defined(__GNUC__) || defined(__clang__)
#define JBIG1_NOINLINE __attribute__((noinline))
#else
#define JBIG1_NOINLINE
#endif

static JBIG1_NOINLINE uint32_t qm_renorm(jbig1_enc_t *e, uint32_t qm_a)
{
    do {
        qm_a <<= 1;
        e->qm_c <<= 1;
        if (--e->qm_ct == 0)
            qm_byte_out(e);
    } while (qm_a < 0x8000u);
    return qm_a;
}

static JBIG1_NOINLINE uint32_t qm_mps_renorm(jbig1_enc_t *e, int cx, uint8_t ss, uint8_t mps,
                                             uint32_t qe, uint32_t qm_a)
{
    if (qm_a < qe) {
        e->qm_c += qm_a;
        qm_a = qe;
    }
    e->st[cx] = (uint8_t)((mps << 7) | qm_tab[ss].nmps);
    return qm_renorm(e, qm_a);
}

static JBIG1_NOINLINE uint32_t qm_lps_renorm(jbig1_enc_t *e, int cx, uint8_t ss, uint8_t mps,
                                             uint32_t qe, uint32_t qm_a)
{
    qm_a -= qe;
    if (qm_a >= qe) {
        e->qm_c += qm_a;
        qm_a = qe;
    }
    mps ^= qm_tab[ss].sw;
    e->st[cx] = (uint8_t)((mps << 7) | qm_tab[ss].nlps);
    return qm_renorm(e, qm_a);
}

static inline uint32_t qm_encode_step(jbig1_enc_t *e, uint32_t qm_a, int cx, uint8_t pix)
{
    uint8_t entry = e->st[cx];
    uint8_t ss = entry & 0x7fu;
    uint8_t mps = (uint8_t)(entry >> 7);
    uint32_t qe = qm_tab[ss].qe;

    if (pix == mps) {
        qm_a -= qe;
        if (qm_a & 0xffff8000u)
            return qm_a;
        return qm_mps_renorm(e, cx, ss, mps, qe, qm_a);
    }
    return qm_lps_renorm(e, cx, ss, mps, qe, qm_a);
}

// Batch-encode `count` consecutive zero pixels under template context 0.
// While st[0] has MPS=0 and qm_a - k*qe >= 0x8000, st[0] and qm_c do not change,
// allowing interval subtraction in O(1) per renormalization cycle.
static inline uint32_t qm_encode_zeros(jbig1_enc_t *e, uint32_t qm_a, unsigned count)
{
    while (count) {
        uint8_t entry = e->st[0];
        uint8_t ss = entry & 0x7fu;
        uint32_t qe = qm_tab[ss].qe;
        if (!(entry & 0x80u)) {
            uint32_t margin = qm_a - 0x8000u;
            unsigned skip = margin / qe;
            if (count <= skip)
                return qm_a - (uint32_t)count * qe;
            qm_a -= (uint32_t)skip * qe;
            count -= skip;
            count--;
            qm_a = qm_mps_renorm(e, 0, ss, 0, qe, qm_a - qe);
        } else {
            count--;
            qm_a = qm_lps_renorm(e, 0, ss, 1u, qe, qm_a);
        }
    }
    return qm_a;
}

static bool row_all_zero(const uint8_t *buf, int n)
{
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t w;
        memcpy(&w, buf + i, sizeof(w));
        if (w != 0)
            return false;
    }
    for (; i < n; i++) {
        if (buf[i] != 0)
            return false;
    }
    return true;
}

static int qm_flush_stripe(jbig1_enc_t *e)
{
    uint32_t temp = (e->qm_a - 1u + e->qm_c) & 0xffff0000u;
    e->qm_c = (temp < e->qm_c) ? (temp + 0x8000u) : temp;
    e->qm_c <<= e->qm_ct;
    if (e->qm_c & 0xf8000000u) {
        if (e->qm_buf >= 0) {
            uint8_t b = (uint8_t)(e->qm_buf + 1);
            bid_byte(e, b);
            if (b == 0xff)
                bid_byte(e, 0x00);
        }
        if (e->qm_c & 0x07fff800u) {
            for (; e->qm_sc; e->qm_sc--)
                bid_byte(e, 0x00);
        }
    } else {
        if (e->qm_buf >= 0)
            bid_byte(e, (uint8_t)e->qm_buf);
        for (; e->qm_sc; e->qm_sc--) {
            bid_byte(e, 0xff);
            bid_byte(e, 0x00);
        }
    }
    if (e->qm_c & 0x07fff800u) {
        uint8_t b1 = (uint8_t)((e->qm_c >> 19) & 0xffu);
        bid_byte(e, b1);
        if (b1 == 0xff)
            bid_byte(e, 0x00);
        if (e->qm_c & 0x0007f800u) {
            uint8_t b2 = (uint8_t)((e->qm_c >> 11) & 0xffu);
            bid_byte(e, b2);
            if (b2 == 0xff)
                bid_byte(e, 0x00);
        }
    }
    return bid_byte(e, 0xff) || bid_byte(e, 0x02) ? -1 : 0; // SDNORM
}

int jbig1_enc_init(jbig1_enc_t *e, int width, int height, uint32_t l0, jbig1_emit_fn emit, void *ctx)
{
    if (!e || !emit || width < 8 || height < 1 || l0 < 1)
        return -1;
    memset(e, 0, sizeof(*e));
    e->width = width;
    e->height = height;
    e->row_bytes = (width + 7) / 8;
    e->l0 = l0;
    e->emit = emit;
    e->emit_ctx = ctx;
    e->prev_row = calloc((size_t)e->row_bytes, 1);
    if (!e->prev_row)
        return -1;
    e->prev_zero = true;
    qm_init_stripe(e, true);
    return 0;
}

void jbig1_enc_bih(const jbig1_enc_t *e, uint8_t bih[20])
{
    memset(bih, 0, 20);
    bih[0] = 0; // DL
    bih[1] = 0; // D
    bih[2] = 1; // P
    bih[4] = (uint32_t)e->width >> 24;
    bih[5] = (uint32_t)e->width >> 16;
    bih[6] = (uint32_t)e->width >> 8;
    bih[7] = (uint8_t)e->width;
    bih[8] = (uint32_t)e->height >> 24;
    bih[9] = (uint32_t)e->height >> 16;
    bih[10] = (uint32_t)e->height >> 8;
    bih[11] = (uint8_t)e->height;
    bih[12] = (uint8_t)(e->l0 >> 24);
    bih[13] = (uint8_t)(e->l0 >> 16);
    bih[14] = (uint8_t)(e->l0 >> 8);
    bih[15] = (uint8_t)e->l0;
    bih[16] = 0;    // MX = 0
    bih[17] = 0;    // MY = 0
    bih[18] = e->no_tp ? 0x00 : 0x03; // ILEAVE | SMID
    bih[19] = e->no_tp ? 0x40 : 0x48; // LRLTWO | TPBON
}

int jbig1_enc_row(jbig1_enc_t *e, const uint8_t *row_bits)
{
    if (e->failed || e->lines >= e->height)
        return -1;

    bool ltp = false;
    if (e->no_tp) {
    } else if (row_bits) {
        ltp = (memcmp(row_bits, e->prev_row, (size_t)e->row_bytes) == 0);
    } else if (e->prev_zero) {
        ltp = true;
    } else if (row_all_zero(e->prev_row, e->row_bytes)) {
        e->prev_zero = true;
        ltp = true;
    }

    uint32_t qm_a = e->qm_a;
    if (!e->no_tp)
        qm_a = qm_encode_step(e, qm_a, 0x195 /* TPB2CX */, ltp == e->ltp_old ? 1u : 0u);
    e->ltp_old = ltp;

    if (!ltp) {
        const uint8_t *prev = e->prev_row;
        uint32_t h1 = 0;
        uint32_t h2 = (uint32_t)prev[0] << 8;
        const int bytes = e->row_bytes;
        const int full_bytes = e->width >> 3;
        unsigned zero_run = 0;

        for (int byte_i = 0; byte_i < bytes;) {
            if (byte_i + 4 <= full_bytes && !(h1 & 0x0f00u) && !(h2 & 0x7ff00u)) {
                uint32_t cur4 = 0, prv4;
                if (row_bits)
                    memcpy(&cur4, row_bits + byte_i, 4);
                memcpy(&prv4, prev + byte_i, 4);
                if ((cur4 | prv4) == 0) {
                    uint8_t next_prv = (byte_i + 4 < bytes) ? prev[byte_i + 4] : 0;
                    if (!(next_prv & 0xc0u)) {
                        zero_run += 32;
                        h1 = 0;
                        h2 = (uint32_t)next_prv << 8;
                        byte_i += 4;
                        continue;
                    }
                }
            }
            h1 |= row_bits ? row_bits[byte_i] : 0;
            if (byte_i + 1 < bytes)
                h2 |= prev[byte_i + 1];
            if (byte_i < full_bytes && !(h1 & 0x0fffu) && !(h2 & 0x7ffc0u)) {
                zero_run += 8;
                h1 <<= 8;
                h2 <<= 8;
                byte_i++;
                continue;
            }
            if (zero_run) {
                qm_a = qm_encode_zeros(e, qm_a, zero_run);
                zero_run = 0;
            }
            const int bits = byte_i < full_bytes ? 8 : (e->width - 8 * byte_i);
            for (int bit = 0; bit < bits; bit++) {
                h1 <<= 1;
                h2 <<= 1;
                int cx = (int)(((h2 >> 10) & 0x3f0u) | ((h1 >> 9) & 0x00fu));
                qm_a = qm_encode_step(e, qm_a, cx, (uint8_t)((h1 >> 8) & 1u));
            }
            byte_i++;
        }
        if (zero_run)
            qm_a = qm_encode_zeros(e, qm_a, zero_run);

        if (row_bits) {
            memcpy(e->prev_row, row_bits, (size_t)e->row_bytes);
            e->prev_zero = false;
        } else if (!e->prev_zero) {
            memset(e->prev_row, 0, (size_t)e->row_bytes);
            e->prev_zero = true;
        }
    }

    e->qm_a = qm_a;
    e->lines++;
    if (((uint32_t)e->lines % e->l0) == 0 && e->lines < e->height) {
        if (qm_flush_stripe(e))
            return -1;
        qm_init_stripe(e, false);
    }
    return e->failed ? -1 : 0;
}

int jbig1_enc_finish(jbig1_enc_t *e, bool pad_word)
{
    if (e->failed)
        return -1;
    if (qm_flush_stripe(e) || bid_flush(e, pad_word))
        return -1;
    return e->failed ? -1 : 0;
}

void jbig1_enc_free(jbig1_enc_t *e)
{
    if (!e)
        return;
    free(e->prev_row);
    e->prev_row = NULL;
}
