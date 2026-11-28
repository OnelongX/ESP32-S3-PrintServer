// Generic HP LaserJet 1020 / 1018 / 1000 / 1005 ZjStream (Zenographics) driver.
// Clean-room MIT streaming ITU-T T.82 (JBIG1) encoder (D=0, L0=128, LRLTWO|TPBON)
// with Floyd-Steinberg dithering and Big-Endian ZjStream framing.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STRIPE_L0 128
#define MARGIN_HMM 423
#define UEL "\033%-12345X"

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const uint32_t dm_paper_codes[] = {9, 1}; // DMPAPER_A4 = 9, DMPAPER_LETTER = 1

// ITU-T T.82 Table 24 (113 states): LPS probability Qe and next state transitions.
typedef struct {
    uint16_t qe;
    uint8_t nlps;
    uint8_t nmps;
    uint8_t sw;
} qm_state_t;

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

typedef struct {
    printer_io_t io;
    int dpi, paper, raw_w, width, height, row_bytes;
    int src_w, src_h, bpp, next_y, lines, pages;
    bool open, failed, ltp_old;
    // ITU-T T.82 QM-coder state
    uint32_t qm_c, qm_a, qm_sc;
    int qm_ct, qm_buf;
    uint8_t st[1024]; // bit 7: MPS, bits 6..0: state [0..112]
    uint8_t *prev_row, *cur_row;
    int16_t *err_cur, *err_nxt;
    uint8_t bid_buf[4096];
    size_t bid_used;
} zj_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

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

static int raw_write(zj_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int zj_chunk(zj_job_t *j, uint32_t type, uint32_t items, uint16_t reserved, const void *payload, size_t plen)
{
    uint8_t hdr[16];
    put_be32(hdr + 0, (uint32_t)(16u + plen));
    put_be32(hdr + 4, type);
    put_be32(hdr + 8, items);
    put_be16(hdr + 12, reserved);
    put_be16(hdr + 14, 0x5a5au);
    return raw_write(j, hdr, sizeof(hdr)) || (plen && raw_write(j, payload, plen)) ? -1 : 0;
}

static void put_item_u32(uint8_t *p, uint16_t item_id, uint32_t val)
{
    put_be32(p + 0, 12);
    put_be16(p + 4, item_id);
    p[6] = 1; // ZJIT_UINT32
    p[7] = 0;
    put_be32(p + 8, val);
}

static int bid_flush(zj_job_t *j, bool pad_word)
{
    if (j->failed)
        return -1;
    if (pad_word) {
        while (j->bid_used & 3u)
            j->bid_buf[j->bid_used++] = 0x00;
    }
    if (j->bid_used == 0)
        return 0;
    int rc = zj_chunk(j, 5 /* ZJT_JBIG_BID */, 0, 0, j->bid_buf, j->bid_used);
    j->bid_used = 0;
    return rc;
}

static int bid_byte(zj_job_t *j, uint8_t b)
{
    if (j->failed)
        return -1;
    if (j->bid_used >= sizeof(j->bid_buf) - 4u && bid_flush(j, false))
        return -1;
    j->bid_buf[j->bid_used++] = b;
    return 0;
}

static void qm_init_stripe(zj_job_t *j, bool reset_contexts)
{
    if (reset_contexts)
        memset(j->st, 0, sizeof(j->st));
    j->qm_c = 0;
    j->qm_a = 0x10000u;
    j->qm_sc = 0;
    j->qm_ct = 11;
    j->qm_buf = -1;
}

static void qm_byte_out(zj_job_t *j)
{
    uint32_t temp = j->qm_c >> 19;
    if (temp > 0xffu) {
        if (j->qm_buf >= 0) {
            uint8_t b = (uint8_t)(j->qm_buf + 1);
            bid_byte(j, b);
            if (b == 0xff)
                bid_byte(j, 0x00);
        }
        for (; j->qm_sc; j->qm_sc--)
            bid_byte(j, 0x00);
        j->qm_buf = (int)(temp & 0xffu);
    } else if (temp == 0xffu) {
        j->qm_sc++;
    } else {
        if (j->qm_buf >= 0)
            bid_byte(j, (uint8_t)j->qm_buf);
        for (; j->qm_sc; j->qm_sc--) {
            bid_byte(j, 0xff);
            bid_byte(j, 0x00);
        }
        j->qm_buf = (int)temp;
    }
    j->qm_c &= 0x7ffffu;
    j->qm_ct = 8;
}

static void qm_encode(zj_job_t *j, int cx, int pix)
{
    uint8_t entry = j->st[cx];
    uint8_t ss = entry & 0x7fu;
    uint8_t mps = (uint8_t)(entry >> 7);
    uint32_t qe = qm_tab[ss].qe;

    if (pix != mps) {
        j->qm_a -= qe;
        if (j->qm_a >= qe) {
            j->qm_c += j->qm_a;
            j->qm_a = qe;
        }
        mps ^= qm_tab[ss].sw;
        j->st[cx] = (uint8_t)((mps << 7) | qm_tab[ss].nlps);
    } else {
        j->qm_a -= qe;
        if (j->qm_a & 0xffff8000u)
            return;
        if (j->qm_a < qe) {
            j->qm_c += j->qm_a;
            j->qm_a = qe;
        }
        j->st[cx] = (uint8_t)((mps << 7) | qm_tab[ss].nmps);
    }

    do {
        j->qm_a <<= 1;
        j->qm_c <<= 1;
        if (--j->qm_ct == 0)
            qm_byte_out(j);
    } while (j->qm_a < 0x8000u);
}

static int qm_flush_stripe(zj_job_t *j)
{
    uint32_t temp = (j->qm_a - 1u + j->qm_c) & 0xffff0000u;
    j->qm_c = (temp < j->qm_c) ? (temp + 0x8000u) : temp;
    j->qm_c <<= j->qm_ct;
    if (j->qm_c & 0xf8000000u) {
        if (j->qm_buf >= 0) {
            uint8_t b = (uint8_t)(j->qm_buf + 1);
            bid_byte(j, b);
            if (b == 0xff)
                bid_byte(j, 0x00);
        }
        if (j->qm_c & 0x07fff800u) {
            for (; j->qm_sc; j->qm_sc--)
                bid_byte(j, 0x00);
        }
    } else {
        if (j->qm_buf >= 0)
            bid_byte(j, (uint8_t)j->qm_buf);
        for (; j->qm_sc; j->qm_sc--) {
            bid_byte(j, 0xff);
            bid_byte(j, 0x00);
        }
    }
    if (j->qm_c & 0x07fff800u) {
        uint8_t b1 = (uint8_t)((j->qm_c >> 19) & 0xffu);
        bid_byte(j, b1);
        if (b1 == 0xff)
            bid_byte(j, 0x00);
        if (j->qm_c & 0x0007f800u) {
            uint8_t b2 = (uint8_t)((j->qm_c >> 11) & 0xffu);
            bid_byte(j, b2);
            if (b2 == 0xff)
                bid_byte(j, 0x00);
        }
    }
    return bid_byte(j, 0xff) || bid_byte(j, 0x02) ? -1 : 0; // SDNORM
}

static int encode_row_jbig(zj_job_t *j)
{
    bool ltp = (memcmp(j->cur_row, j->prev_row, (size_t)j->row_bytes) == 0);
    qm_encode(j, 0x195 /* TPB2CX */, ltp == j->ltp_old ? 1 : 0);
    j->ltp_old = ltp;

    if (!ltp) {
        uint32_t h1 = 0;
        uint32_t h2 = (uint32_t)j->prev_row[0] << 8;
        int bytes = j->row_bytes;
        for (int byte_i = 0; byte_i < bytes; byte_i++) {
            h1 |= j->cur_row[byte_i];
            if (byte_i + 1 < bytes)
                h2 |= j->prev_row[byte_i + 1];
            for (int bit = 0; bit < 8; bit++) {
                h1 <<= 1;
                h2 <<= 1;
                int cx = (int)(((h2 >> 10) & 0x3f0u) | ((h1 >> 9) & 0x00fu));
                qm_encode(j, cx, (int)((h1 >> 8) & 1u));
            }
        }
    }

    uint8_t *tmp = j->prev_row;
    j->prev_row = j->cur_row;
    j->cur_row = tmp;
    j->lines++;

    if ((j->lines % STRIPE_L0) == 0 && j->lines < j->height) {
        if (qm_flush_stripe(j))
            return -1;
        qm_init_stripe(j, false);
    }
    return j->failed ? -1 : 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    zj_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->raw_w = dots(d->papers[paper].width, dpi);
    j->width = (j->raw_w + 127) & ~127;
    j->height = dots(d->papers[paper].height, dpi);
    j->row_bytes = j->width / 8;
    if (j->width < 128 || j->height < 1) {
        free(j);
        return NULL;
    }

    j->prev_row = calloc((size_t)j->row_bytes, 1);
    j->cur_row = calloc((size_t)j->row_bytes, 1);
    j->err_cur = calloc((size_t)(j->raw_w + 2), sizeof(int16_t));
    j->err_nxt = calloc((size_t)(j->raw_w + 2), sizeof(int16_t));
    if (!j->prev_row || !j->cur_row || !j->err_cur || !j->err_nxt) {
        free(j->prev_row);
        free(j->cur_row);
        free(j->err_cur);
        free(j->err_nxt);
        free(j);
        return NULL;
    }

    static const char pjl[] =
        UEL "@PJL JOB\n"
            "@PJL SET JAMRECOVERY=OFF\n"
            "@PJL SET DENSITY=3\n"
            "@PJL SET ECONOMODE=OFF\n"
            "@PJL SET RET=MEDIUM\n"
            "\x00" UEL "JZJZ";
    uint8_t sdoc[3 * 12];
    put_item_u32(sdoc + 0, 1 /* ZJI_DMCOLLATE */, 0);
    put_item_u32(sdoc + 12, 2 /* ZJI_DMDUPLEX */, 1);
    put_item_u32(sdoc + 24, 0 /* ZJI_PAGECOUNT */, 0);

    if (raw_write(j, pjl, sizeof(pjl) - 1) ||
        zj_chunk(j, 0 /* ZJT_START_DOC */, 3, 0x24, sdoc, sizeof(sdoc))) {
        free(j->prev_row);
        free(j->cur_row);
        free(j->err_cur);
        free(j->err_nxt);
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    zj_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;

    uint8_t spg[13 * 12];
    put_item_u32(spg + 0 * 12, 23 /* ZJI_ECONOMODE */, 0);
    put_item_u32(spg + 1 * 12, 17 /* ZJI_VIDEO_X */, (uint32_t)j->raw_w);
    put_item_u32(spg + 2 * 12, 18 /* ZJI_VIDEO_Y */, (uint32_t)j->height);
    put_item_u32(spg + 3 * 12, 16 /* ZJI_VIDEO_BPP */, 1);
    put_item_u32(spg + 4 * 12, 12 /* ZJI_RASTER_X */, (uint32_t)j->width);
    put_item_u32(spg + 5 * 12, 13 /* ZJI_RASTER_Y */, (uint32_t)j->height);
    put_item_u32(spg + 6 * 12, 7 /* ZJI_NBIE */, 1);
    put_item_u32(spg + 7 * 12, 8 /* ZJI_RESOLUTION_X */, (uint32_t)j->dpi);
    put_item_u32(spg + 8 * 12, 9 /* ZJI_RESOLUTION_Y */, (uint32_t)j->dpi);
    put_item_u32(spg + 9 * 12, 5 /* ZJI_DMDEFAULTSOURCE */, 7);
    put_item_u32(spg + 10 * 12, 4 /* ZJI_DMCOPIES */, 1);
    put_item_u32(spg + 11 * 12, 3 /* ZJI_DMPAPER */, dm_paper_codes[j->paper]);
    put_item_u32(spg + 12 * 12, 6 /* ZJI_DMMEDIATYPE */, 1);

    uint8_t bih[20] = {0};
    bih[0] = 0; // DL
    bih[1] = 0; // D
    bih[2] = 1; // P
    put_be32(bih + 4, (uint32_t)j->width);
    put_be32(bih + 8, (uint32_t)j->height);
    put_be32(bih + 12, STRIPE_L0);
    bih[16] = 0;    // MX = 0 (no ATMOVE)
    bih[17] = 0;    // MY = 0
    bih[18] = 0x03; // ILEAVE | SMID
    bih[19] = 0x48; // LRLTWO | TPBON

    if (zj_chunk(j, 2 /* ZJT_START_PAGE */, 13, 0x9c, spg, sizeof(spg)) ||
        zj_chunk(j, 4 /* ZJT_JBIG_BIH */, 0, 0, bih, sizeof(bih)))
        return -1;

    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->lines = 0;
    j->bid_used = 0;
    j->ltp_old = false;
    memset(j->prev_row, 0, (size_t)j->row_bytes);
    memset(j->cur_row, 0, (size_t)j->row_bytes);
    memset(j->err_cur, 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
    memset(j->err_nxt, 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
    qm_init_stripe(j, true);
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    zj_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y >= j->height)
        return 0;

    memset(j->cur_row, 0, (size_t)j->row_bytes);
    if (px) {
        int limit = j->src_w < j->raw_w ? j->src_w : j->raw_w;
        memset(j->err_nxt, 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
        for (int x = 0; x < limit; x++) {
            const uint8_t *p = px + (size_t)x * (size_t)j->bpp;
            int lum = j->bpp == 1 ? p[0] : (int)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
            int val = lum + j->err_cur[x + 1];
            if (val < 0)
                val = 0;
            else if (val > 255)
                val = 255;
            bool black = val < 128;
            int qerr = val - (black ? 0 : 255);
            j->err_cur[x + 2] += (int16_t)((qerr * 7) / 16);
            j->err_nxt[x + 0] += (int16_t)((qerr * 3) / 16);
            j->err_nxt[x + 1] += (int16_t)((qerr * 5) / 16);
            j->err_nxt[x + 2] += (int16_t)(qerr / 16);
            if (black)
                j->cur_row[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
        }
        int16_t *tmp = j->err_cur;
        j->err_cur = j->err_nxt;
        j->err_nxt = tmp;
    } else {
        memset(j->err_cur, 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
    }

    return encode_row_jbig(j);
}

static int page_end(void *job)
{
    zj_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    while (j->lines < j->height) {
        memset(j->cur_row, 0, (size_t)j->row_bytes);
        if (encode_row_jbig(j))
            return -1;
    }
    if (qm_flush_stripe(j) || bid_flush(j, true) ||
        zj_chunk(j, 6 /* ZJT_END_JBIG */, 0, 0, NULL, 0) ||
        zj_chunk(j, 3 /* ZJT_END_PAGE */, 0, 0, NULL, 0))
        return -1;
    j->open = false;
    j->pages++;
    return 0;
}

static int job_end(void *job)
{
    zj_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed && j->pages) {
        static const char eoj[] = UEL "@PJL EOJ\n" UEL;
        if (zj_chunk(j, 1 /* ZJT_END_DOC */, 0, 0, NULL, 0) || raw_write(j, eoj, sizeof(eoj) - 1) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    free(j->prev_row);
    free(j->cur_row);
    free(j->err_cur);
    free(j->err_nxt);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = dots(d->papers[0].width, dpi), h = dots(d->papers[0].height, dpi);
    uint8_t *row = malloc((size_t)w);
    if (!row)
        return -1;
    void *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = page_begin(j, w, h, 1);
    for (int y = 0; y < h && !rc; y++) {
        const uint8_t *px = NULL;
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 255, (size_t)w);
            for (int x = w / 8; x < w - w / 8; x++) {
                if (y < h / 4 + dpi / 16 || y >= 3 * h / 4 - dpi / 16 || x < w / 8 + dpi / 16 ||
                    x >= w - w / 8 - dpi / 16)
                    row[x] = 0;
                else if (y > h / 2 && y < h / 2 + dpi / 3)
                    row[x] = (uint8_t)((x - w / 8) * 255 / (w - 2 * (w / 8)));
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

const printer_driver_t hp_zjstream_driver = {
    .id = "hp-zjstream",
    .make_model = "HP LaserJet 1020 / ZjStream",
    .usb_mfg = "Hewlett-Packard",
    .usb_mdl = "HP LaserJet 1020",
    .usb_vid = 0x03f0,
    .usb_pid = 0x2b17,
    .color = false,
    .scanner = false,
    .resolutions = {600},
    .nresolutions = 1,
    .papers = papers,
    .npapers = 2,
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
