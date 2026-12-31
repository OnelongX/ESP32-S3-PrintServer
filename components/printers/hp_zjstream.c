// Generic HP LaserJet 1020 / 1018 / 1000 / 1005 / 1022 / M1319f and Pro
// P1102 / P1106 / P1108 / P1566 / P1606dn / M1132 / M1136 ZjStream driver.
// Clean-room MIT streaming ITU-T T.82 (JBIG1) encoder (D=0, L0=128, LRLTWO|TPBON)
// with Floyd-Steinberg dithering and Big-Endian ZjStream framing.
#include "printer_driver.h"
#include "jbig1_enc.h"
#include "opd_engines.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STRIPE_L0 128
#define MARGIN_HMM 423
// Physical unprintable border for HP LaserJet 1020 native 1200x600 dpi half-dot
// modulation (foo2zjs -z1): 96 dots at 600 dpi (192 dots at 1200 dpi, 4.064 mm).
#define HD_CLIP_600 96
#define UEL "\033%-12345X"

// Paper codes are the Windows DEVMODE DMPAPER_* values (wingdi.h); ZJI_DMPAPER
// carries exactly those on the wire. The Pro models keep the verified A4/Letter
// pair; the classic 1018/1020/1022 family also accepts the small formats that
// the priority slot feeds.
static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const uint32_t dm_paper_codes[] = {9, 1}; // DMPAPER_A4 = 9, DMPAPER_LETTER = 1

static const printer_paper_t family_papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
    {"A5", "iso_a5_148x210mm", 14800, 21000},
    {"B5", "iso_b5_176x250mm", 17600, 25000},
    {"A6", "iso_a6_105x148mm", 10500, 14800},
    {"DL", "iso_dl_110x220mm", 11000, 22000},
    {"C5", "iso_c5_162x229mm", 16200, 22900},
    {"C6", "iso_c6_114x162mm", 11400, 16200},
    {"Monarch", "na_monarch_3.875x7.5in", 9843, 19050},
    {"#10", "na_number_10_4.125x9.5in", 10478, 24130},
};
static const uint32_t family_paper_codes[] = {9, 1, 11, 13, 70, 27, 28, 31, 37, 20};
// DMMEDIA has no envelope value, so envelopes select their fuser setting through
// PJL MEDIATYPE; the paper source stays on automatic selection for every size.
static const bool family_envelope[] = {false, false, false, false, false, true, true, true, true, true};

typedef struct {
    printer_io_t io;
    int dpi, src_dpi, paper, video_x, video_bpp, raw_w, width, height, row_bytes;
    int src_w, src_h, bpp, next_y, lines, pages;
    int hd_clip, l0;
    uint32_t dm_paper;
    bool pro, hd, open, failed, jbig_init;
    bool hd_have_top, hd_have_pair, hd_top_blank, hd_bot_blank;
    jbig1_enc_t jbig;
    uint8_t *cur_row;
    int16_t *err_cur, *err_nxt;
    uint8_t *hd_top, *hd_bot, *hd_cur;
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

static int zj_emit_bid(void *ctx, const uint8_t *data, size_t len)
{
    return zj_chunk(ctx, 5 /* ZJT_JBIG_BID */, 0, 0, data, len);
}

static void zj_free_buffers(zj_job_t *j)
{
    free(j->cur_row);
    free(j->err_cur);
    free(j->err_nxt);
    free(j->hd_top);
    free(j->hd_bot);
    free(j->hd_cur);
}

static uint32_t zj_dm_paper_for_name(const char *name)
{
    if (!name)
        return 9;
    if (!strcmp(name, "Letter"))
        return 1;
    if (!strcmp(name, "A5"))
        return 11;
    if (!strcmp(name, "B5"))
        return 13;
    return 9; // A4
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    const opd_zjstream_t *m = d->model;
    if (m && dpi == 1200 && !m->allow_hd)
        return NULL;
    zj_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->src_dpi = dpi;
    j->dpi = 600;
    j->paper = paper;
    j->pro = m ? (m->pro != 0) : (d && !strcmp(d->id, "hp-zjstream-pro"));
    j->hd = (dpi == 1200);
    j->l0 = (m && m->l0) ? (int)m->l0 : STRIPE_L0;
    int hd_clip_600 = m ? (int)m->hd_clip : HD_CLIP_600;
    if (m) {
        j->dm_paper = zj_dm_paper_for_name(d->papers[paper].name);
    } else {
        const uint32_t *paper_codes = j->pro ? dm_paper_codes : family_paper_codes;
        j->dm_paper = paper_codes[paper];
    }

    if (j->hd) {
        int full_w600 = dots(d->papers[paper].width, 600) & ~1;
        int full_h600 = dots(d->papers[paper].height, 600);
        if (full_w600 <= 2 * hd_clip_600 + 64 || full_h600 <= 2 * hd_clip_600 + 64) {
            free(j);
            return NULL;
        }
        j->video_bpp = 2;
        j->video_x = full_w600 - 2 * hd_clip_600;
        j->raw_w = 2 * j->video_x;
        j->width = (j->raw_w + 127) & ~127;
        j->height = full_h600 - 2 * hd_clip_600;
        j->hd_clip = 2 * hd_clip_600;
    } else {
        j->video_bpp = 1;
        j->raw_w = dots(d->papers[paper].width, j->dpi);
        j->video_x = j->raw_w;
        j->width = (j->raw_w + 127) & ~127;
        j->height = dots(d->papers[paper].height, j->dpi);
    }
    j->row_bytes = j->width / 8;
    if (j->width < 128 || j->height < 1) {
        free(j);
        return NULL;
    }

    j->cur_row = calloc((size_t)j->row_bytes, 1);
    j->err_cur = calloc((size_t)(j->raw_w + 2), sizeof(int16_t));
    j->err_nxt = calloc((size_t)(j->raw_w + 2), sizeof(int16_t));
    if (j->hd) {
        j->hd_top = malloc((size_t)j->raw_w);
        j->hd_bot = malloc((size_t)j->raw_w);
        j->hd_cur = malloc((size_t)j->raw_w);
    }
    if (!j->cur_row || !j->err_cur || !j->err_nxt ||
        (j->hd && (!j->hd_top || !j->hd_bot || !j->hd_cur))) {
        zj_free_buffers(j);
        free(j);
        return NULL;
    }

    // Split only so an envelope job can add one PJL line; A4/Letter bytes are unchanged.
    static const char pjl_head[] =
        UEL "@PJL JOB\n"
            "@PJL SET JAMRECOVERY=OFF\n"
            "@PJL SET DENSITY=3\n"
            "@PJL SET ECONOMODE=OFF\n"
            "@PJL SET RET=MEDIUM\n";
    static const char pjl_envelope[] = "@PJL SET MEDIATYPE=ENVELOPE\n";
    static const char pjl_tail[] = "\x00" UEL "JZJZ";
    bool envelope = !m && !j->pro && j->paper >= 0 &&
                    j->paper < (int)(sizeof family_envelope / sizeof family_envelope[0]) &&
                    family_envelope[j->paper];
    uint8_t sdoc[3 * 12];
    uint32_t doc_items = j->pro ? 2u : 3u;
    uint16_t doc_rsvd = j->pro ? 0x18u : 0x24u;
    put_item_u32(sdoc + 0, 1 /* ZJI_DMCOLLATE */, 0);
    put_item_u32(sdoc + 12, 2 /* ZJI_DMDUPLEX */, 1);
    if (!j->pro)
        put_item_u32(sdoc + 24, 0 /* ZJI_PAGECOUNT */, 0);

    if (raw_write(j, pjl_head, sizeof(pjl_head) - 1) ||
        (envelope && raw_write(j, pjl_envelope, sizeof(pjl_envelope) - 1)) ||
        raw_write(j, pjl_tail, sizeof(pjl_tail) - 1) ||
        zj_chunk(j, 0 /* ZJT_START_DOC */, doc_items, doc_rsvd, sdoc, doc_items * 12u)) {
        zj_free_buffers(j);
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

    if (j->jbig_init) {
        jbig1_enc_free(&j->jbig);
        j->jbig_init = false;
    }
    if (jbig1_enc_init(&j->jbig, j->width, j->height, (uint32_t)j->l0, zj_emit_bid, j) != 0)
        return -1;
    j->jbig_init = true;

    uint8_t spg[13 * 12];
    size_t idx = 0;
    if (!j->pro)
        put_item_u32(spg + (idx++) * 12, 23 /* ZJI_ECONOMODE */, 0);
    put_item_u32(spg + (idx++) * 12, 17 /* ZJI_VIDEO_X */, (uint32_t)j->video_x);
    put_item_u32(spg + (idx++) * 12, 18 /* ZJI_VIDEO_Y */, (uint32_t)j->height);
    put_item_u32(spg + (idx++) * 12, 16 /* ZJI_VIDEO_BPP */, (uint32_t)j->video_bpp);
    put_item_u32(spg + (idx++) * 12, 12 /* ZJI_RASTER_X */, (uint32_t)j->width);
    put_item_u32(spg + (idx++) * 12, 13 /* ZJI_RASTER_Y */, (uint32_t)j->height);
    put_item_u32(spg + (idx++) * 12, 7 /* ZJI_NBIE */, 1);
    put_item_u32(spg + (idx++) * 12, 8 /* ZJI_RESOLUTION_X */, (uint32_t)j->dpi);
    put_item_u32(spg + (idx++) * 12, 9 /* ZJI_RESOLUTION_Y */, (uint32_t)j->dpi);
    if (j->pro)
        put_item_u32(spg + (idx++) * 12, 22 /* ZJI_RET */, 1);
    put_item_u32(spg + (idx++) * 12, 5 /* ZJI_DMDEFAULTSOURCE */, 7);
    put_item_u32(spg + (idx++) * 12, 4 /* ZJI_DMCOPIES */, 1);
    put_item_u32(spg + (idx++) * 12, 3 /* ZJI_DMPAPER */, j->dm_paper);
    put_item_u32(spg + (idx++) * 12, 6 /* ZJI_DMMEDIATYPE */, 1);

    uint8_t bih[20];
    jbig1_enc_bih(&j->jbig, bih);

    if (zj_chunk(j, 2 /* ZJT_START_PAGE */, 13, 0x9c, spg, sizeof(spg)) ||
        zj_chunk(j, 4 /* ZJT_JBIG_BIH */, 0, 0, bih, sizeof(bih)))
        return -1;

    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->lines = 0;
    j->hd_have_top = false;
    j->hd_have_pair = false;
    j->hd_top_blank = true;
    j->hd_bot_blank = true;
    memset(j->cur_row, 0, (size_t)j->row_bytes);
    memset(j->err_cur, 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
    memset(j->err_nxt, 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
    return 0;
}

static int zj_dither_samples(zj_job_t *j, const uint8_t *px, int px_w, int bpp_in, int scale)
{
    memset(j->cur_row, 0, (size_t)j->row_bytes);
    memset(j->err_nxt, 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
    for (int x = 0; x < j->raw_w; x++) {
        int sx;
        if (scale == 1) {
            sx = x;
        } else {
            // A4 at 300 dpi is 2480 pixels, while the native 600 dpi row
            // is 4961: use the full source width instead of leaving the
            // last output column white.
            sx = (int)(((long long)x * px_w) / j->raw_w);
            if (sx >= px_w)
                sx = px_w - 1;
        }
        if (sx >= px_w)
            continue;
        const uint8_t *p = px + (size_t)sx * (size_t)bpp_in;
        int lum = bpp_in == 1 ? p[0] : (int)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
        int16_t ecur = j->err_cur[x + 1];
        if (ecur == 0) {
            if (lum == 255)
                continue;
            if (lum == 0) {
                j->cur_row[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
                continue;
            }
        }
        int val = lum + ecur;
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
    j->lines++;
    return jbig1_enc_row(&j->jbig, j->cur_row);
}

static int zj_blank_row(zj_job_t *j)
{
    memset(j->err_cur, 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
    j->lines++;
    return jbig1_enc_row(&j->jbig, NULL);
}

// Edge-preserving 2:1 vertical downsampler for square 1200x1200 input onto
// native 1200x600 output: keeps crisp top edges, preserves isolated 1-row odd
// hairlines when `below` returns to white, and averages smooth gray gradients.
static inline uint8_t hd_reduce_sample(uint8_t top, uint8_t bot, uint8_t below)
{
    if (top == bot)
        return top;
    if (top < 48 && bot >= 235)
        return top;
    if (top >= 235 && bot < 48)
        return below >= 235 ? bot : top;
    return (uint8_t)(((unsigned)top + (unsigned)bot + 1u) >> 1);
}

static bool hd_extract_gray(const zj_job_t *j, const uint8_t *px, uint8_t *dst)
{
    if (!px)
        return true;
    bool all_white = true;
    const int clip_x = j->hd_clip;
    const int avail = j->src_w > clip_x ? j->src_w - clip_x : 0;
    const int copy_w = avail < j->raw_w ? avail : j->raw_w;
    if (j->bpp == 1) {
        const uint8_t *src = px + clip_x;
        for (int x = 0; x < copy_w; x++) {
            uint8_t v = src[x];
            dst[x] = v;
            if (v != 255)
                all_white = false;
        }
    } else {
        const uint8_t *src = px + (size_t)clip_x * 3u;
        for (int x = 0; x < copy_w; x++) {
            const uint8_t *p = src + (size_t)x * 3u;
            uint8_t v = (uint8_t)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
            dst[x] = v;
            if (v != 255)
                all_white = false;
        }
    }
    if (copy_w < j->raw_w)
        memset(dst + copy_w, 255, (size_t)(j->raw_w - copy_w));
    return all_white;
}

static int hd_emit_pair(zj_job_t *j, const uint8_t *below)
{
    if (j->lines >= j->height)
        return 0;
    bool all_white = true;
    for (int x = 0; x < j->raw_w; x++) {
        uint8_t t = j->hd_top_blank ? 255 : j->hd_top[x];
        uint8_t b = j->hd_bot_blank ? 255 : j->hd_bot[x];
        uint8_t n = below ? below[x] : 255;
        uint8_t r = hd_reduce_sample(t, b, n);
        j->hd_top[x] = r;
        if (r != 255)
            all_white = false;
    }
    return all_white ? zj_blank_row(j) : zj_dither_samples(j, j->hd_top, j->raw_w, 1, 1);
}

static int hd_page_line(zj_job_t *j, int y, const uint8_t *px)
{
    const int bot_y = j->hd_clip + 2 * j->height;
    if (y < j->hd_clip || y > bot_y)
        return 0;
    if (y == bot_y) {
        if (!j->hd_have_pair)
            return 0;
        bool cur_blank = hd_extract_gray(j, px, j->hd_cur);
        j->hd_have_pair = false;
        return hd_emit_pair(j, cur_blank ? NULL : j->hd_cur);
    }

    int rel_y = y - j->hd_clip;
    bool cur_blank = hd_extract_gray(j, px, j->hd_cur);
    if ((rel_y & 1) == 0) {
        if (j->hd_have_pair) {
            j->hd_have_pair = false;
            if (hd_emit_pair(j, cur_blank ? NULL : j->hd_cur))
                return -1;
        }
        if (cur_blank) {
            j->hd_top_blank = true;
        } else {
            uint8_t *tmp = j->hd_top;
            j->hd_top = j->hd_cur;
            j->hd_cur = tmp;
            j->hd_top_blank = false;
        }
        j->hd_have_top = true;
        return 0;
    }

    j->hd_have_top = false;
    if (j->hd_top_blank && cur_blank)
        return j->lines < j->height ? zj_blank_row(j) : 0;
    if (!j->hd_top_blank && !cur_blank && memcmp(j->hd_top, j->hd_cur, (size_t)j->raw_w) == 0)
        return j->lines < j->height ? zj_dither_samples(j, j->hd_top, j->raw_w, 1, 1) : 0;
    if (cur_blank) {
        j->hd_bot_blank = true;
    } else {
        uint8_t *tmp = j->hd_bot;
        j->hd_bot = j->hd_cur;
        j->hd_cur = tmp;
        j->hd_bot_blank = false;
    }
    j->hd_have_pair = true;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    zj_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (j->hd)
        return hd_page_line(j, y, px);

    int scale = j->src_dpi == j->dpi ? 1 : (j->src_dpi == 300 && j->dpi == 600 ? 2 : 0);
    if (!scale)
        return -1;
    // PrintBridge's tested HP1020 path accepts 300 dpi from macOS/iOS and
    // expands it to the printer's native 600 dpi raster. Keep the 600 dpi
    // path byte-identical and do the same 2x expansion for 300 dpi input.
    for (int sub = 0; sub < scale; sub++) {
        if (j->lines >= j->height)
            break;
        int rc = px ? zj_dither_samples(j, px, j->src_w, j->bpp, scale) : zj_blank_row(j);
        if (rc)
            return -1;
    }
    return 0;
}

static int page_end(void *job)
{
    zj_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    if (j->hd) {
        if (j->hd_have_pair) {
            j->hd_have_pair = false;
            if (hd_emit_pair(j, NULL))
                return -1;
        } else if (j->hd_have_top) {
            j->hd_have_top = false;
            j->hd_bot_blank = true;
            if (hd_emit_pair(j, NULL))
                return -1;
        }
    }
    while (j->lines < j->height) {
        j->lines++;
        if (jbig1_enc_row(&j->jbig, NULL))
            return -1;
    }
    if (jbig1_enc_finish(&j->jbig, true) ||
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
    if (j->jbig_init)
        jbig1_enc_free(&j->jbig);
    zj_free_buffers(j);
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
    .resolutions = {300, 600, 1200},
    .nresolutions = 3,
    .papers = family_papers,
    .npapers = (int)(sizeof family_papers / sizeof family_papers[0]),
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

// Classic 1018 / 1000 / 1005 / 1022 / M1319 family: 600x600 1-bpp engine only
// (never advertise 1200 dpi or send ZJI_VIDEO_BPP=2 half-dot modulation).
const printer_driver_t hp_zjstream_1018_driver = {
    .id = "hp-zjstream-1018",
    .make_model = "HP LaserJet 1018 / 1022 / ZjStream",
    .usb_mfg = "Hewlett-Packard",
    .usb_mdl = "HP LaserJet 1018",
    .usb_vid = 0x03f0,
    .usb_pid = 0x4117,
    .color = false,
    .scanner = false,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = family_papers,
    .npapers = (int)(sizeof family_papers / sizeof family_papers[0]),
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

const printer_driver_t hp_zjstream_pro_driver = {
    .id = "hp-zjstream-pro",
    .make_model = "HP LaserJet Pro P1102 / M1132 / ZjStream",
    .usb_mfg = "Hewlett-Packard",
    .usb_mdl = "HP LaserJet Professional P1102",
    .usb_vid = 0x03f0,
    .usb_pid = 0x002a,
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
