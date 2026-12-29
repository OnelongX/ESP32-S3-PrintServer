// Generic HP LaserJet P1005 / P1006 / P1007 / P1008 / P1505 / M1005 / M1212nf XQX driver.
// Clean-room MIT streaming ITU-T T.82 (JBIG1) encoder (D=0, L0=128, MX=0, ORDER=0x03,
// OPTIONS=0x5c) with Floyd-Steinberg dithering, 600 dpi printable clipping, 300->600 dpi
// 2x expansion, 64 KiB plane staging, and Big-Endian XQX (",XQX") wire framing.
#include "printer_driver.h"
#include "jbig1_enc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STRIPE_L0 128
#define MARGIN_HMM 423
// foo2xqx-wrapper printable clipping at 600x600 dpi: ulx=lrx=88, uly=lry=84
// (A4 4960x7016 -> VIDEO_X=4784, RASTER_X=4864, VIDEO_Y=RASTER_Y=6848;
//  Letter 5100x6600 -> VIDEO_X=4924, RASTER_X=4992, VIDEO_Y=RASTER_Y=6432).
#define XQX_CLIP_X_600 88
#define XQX_CLIP_Y_600 84
#define XQX_PLANE_BUF_SIZE 65536u
#define XQX_BIH_OPTIONS 0x5cu // LRLTWO | TPDON | TPBON | DPON (92)
#define UEL "\033%-12345X"

enum {
    XQX_START_DOC = 1,
    XQX_END_DOC = 2,
    XQX_START_PAGE = 3,
    XQX_END_PAGE = 4,
    XQX_START_PLANE = 5,
    XQX_END_PLANE = 6,
    XQX_JBIG = 7,
};

#define XQXI_DMDUPLEX 0x10000002u
#define XQXI_DMMEDIATYPE 0x20000000u
#define XQXI_DMPAPER 0x20000001u
#define XQXI_DMDEFAULTSOURCE 0x20000006u
#define XQXI_RESOLUTION_X 0x20000008u
#define XQXI_RESOLUTION_Y 0x20000009u
#define XQXI_VIDEO_BPP 0x2000000au
#define XQXI_RASTER_X 0x2000000du
#define XQXI_RASTER_Y 0x2000000eu
#define XQXI_VIDEO_X 0x2000000fu
#define XQXI_VIDEO_Y 0x20000010u
#define XQXI_ECONOMODE 0x20000011u
#define XQXI_BIH 0x40000002u
#define XQXI_END 0x80000001u

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const uint32_t dm_paper_codes[] = {9, 1}; // DMPAPER_A4 = 9, DMPAPER_LETTER = 1
static const int full_w_600[] = {4960, 5100};
static const int full_h_600[] = {7016, 6600};

typedef struct {
    printer_io_t io;
    int dpi, src_dpi, scale, paper;
    int video_x, width, height, row_bytes;
    int src_w, src_h, bpp, crop_x, crop_y, next_y, lines, pages;
    bool open, failed, jbig_init, plane_started;
    jbig1_enc_t jbig;
    uint8_t bih[20];
    uint8_t *cur_row;
    int16_t *err_cur, *err_nxt;
    uint8_t *plane_buf;
    size_t plane_used;
} xqx_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static int raw_write(xqx_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int xqx_hdr(xqx_job_t *j, uint32_t type, uint32_t items)
{
    uint8_t buf[8];
    put_be32(buf + 0, type);
    put_be32(buf + 4, items);
    return raw_write(j, buf, sizeof(buf));
}

static void put_u32_item(uint8_t *p, uint32_t item_id, uint32_t val)
{
    put_be32(p + 0, item_id);
    put_be32(p + 4, 4);
    put_be32(p + 8, val);
}

static int xqx_flush_plane(xqx_job_t *j)
{
    if (j->failed)
        return -1;
    if (j->plane_used == 0 && j->plane_started)
        return 0;
    if (!j->plane_started) {
        uint8_t items[12 + 12 + 8 + 20 + 12];
        put_u32_item(items + 0, 0x80000000u, 64);
        put_u32_item(items + 12, 0x40000000u, 0);
        put_be32(items + 24, XQXI_BIH);
        put_be32(items + 28, sizeof(j->bih));
        memcpy(items + 32, j->bih, sizeof(j->bih));
        put_u32_item(items + 52, XQXI_END, 0xdeadbeefu);
        if (xqx_hdr(j, XQX_START_PLANE, 4) || raw_write(j, items, sizeof(items)))
            return -1;
        j->plane_started = true;
    } else {
        uint8_t items[4 * 12];
        put_u32_item(items + 0, 0x80000000u, 48);
        put_u32_item(items + 12, 0x40000000u, 0);
        put_u32_item(items + 24, 0x40000003u, 1);
        put_u32_item(items + 36, XQXI_END, 0xdeadbeefu);
        if (xqx_hdr(j, XQX_START_PLANE, 4) || raw_write(j, items, sizeof(items)))
            return -1;
    }

    size_t len = j->plane_used;
    j->plane_used = 0;
    if (xqx_hdr(j, XQX_JBIG, (uint32_t)len) || raw_write(j, j->plane_buf, len) || xqx_hdr(j, XQX_END_PLANE, 0))
        return -1;
    return 0;
}

static int xqx_jbig_cb(void *ctx, const uint8_t *data, size_t len)
{
    xqx_job_t *j = ctx;
    if (j->failed)
        return -1;
    while (len > 0) {
        size_t room = XQX_PLANE_BUF_SIZE - j->plane_used;
        size_t take = len < room ? len : room;
        memcpy(j->plane_buf + j->plane_used, data, take);
        j->plane_used += take;
        data += take;
        len -= take;
        if (j->plane_used == XQX_PLANE_BUF_SIZE && xqx_flush_plane(j))
            return -1;
    }
    return 0;
}

static void xqx_free_buffers(xqx_job_t *j)
{
    free(j->cur_row);
    free(j->err_cur);
    free(j->err_nxt);
    free(j->plane_buf);
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || (dpi != 300 && dpi != 600) ||
        paper < 0 || paper >= d->npapers)
        return NULL;
    xqx_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->src_dpi = dpi;
    j->dpi = 600;
    j->paper = paper;

    int fw = (paper < (int)(sizeof(full_w_600) / sizeof(full_w_600[0])))
                 ? full_w_600[paper]
                 : (dots(d->papers[paper].width, 600) & ~1);
    int fh = (paper < (int)(sizeof(full_h_600) / sizeof(full_h_600[0])))
                 ? full_h_600[paper]
                 : dots(d->papers[paper].height, 600);
    j->video_x = fw - 2 * XQX_CLIP_X_600;
    j->width = (j->video_x + 127) & ~127;
    j->height = fh - 2 * XQX_CLIP_Y_600;
    j->row_bytes = j->width / 8;
    if (j->video_x < 64 || j->width < 128 || j->height < 1) {
        free(j);
        return NULL;
    }

    j->cur_row = calloc((size_t)j->row_bytes, 1);
    j->err_cur = calloc((size_t)(j->video_x + 2), sizeof(int16_t));
    j->err_nxt = calloc((size_t)(j->video_x + 2), sizeof(int16_t));
    j->plane_buf = malloc(XQX_PLANE_BUF_SIZE);
    if (!j->cur_row || !j->err_cur || !j->err_nxt || !j->plane_buf) {
        xqx_free_buffers(j);
        free(j);
        return NULL;
    }

    static const char pjl[] =
        UEL "@PJL JOB\n"
            "@PJL SET JAMRECOVERY=OFF\n"
            "@PJL SET DENSITY=3\n"
            "@PJL SET ECONOMODE=OFF\n"
            "@PJL SET RET=MEDIUM\n"
            "@PJL INFO STATUS\n"
            "@PJL USTATUS DEVICE = ON\n"
            "@PJL USTATUS JOB = ON\n"
            "@PJL USTATUS PAGE = ON\n"
            "@PJL USTATUS TIMED = 30\n"
            "@PJL SET JOBATTR=\"JobAttr4=20061118160242\""
            "\x00" UEL ",XQX";
    uint8_t sdoc[7 * 12];
    put_u32_item(sdoc + 0 * 12, 0x80000000u, 84);
    put_u32_item(sdoc + 1 * 12, 0x10000005u, 1);
    put_u32_item(sdoc + 2 * 12, 0x10000001u, 0);
    put_u32_item(sdoc + 3 * 12, XQXI_DMDUPLEX, 0);
    put_u32_item(sdoc + 4 * 12, 0x10000000u, 0);
    put_u32_item(sdoc + 5 * 12, 0x10000003u, 1);
    put_u32_item(sdoc + 6 * 12, XQXI_END, 0xdeadbeefu);

    if (raw_write(j, pjl, sizeof(pjl) - 1) || xqx_hdr(j, XQX_START_DOC, 7) || raw_write(j, sdoc, sizeof(sdoc))) {
        xqx_free_buffers(j);
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    xqx_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    int scale = j->src_dpi == 600 ? 1 : (j->src_dpi == 300 ? 2 : 0);
    if (!scale)
        return -1;

    if (j->jbig_init) {
        jbig1_enc_free(&j->jbig);
        j->jbig_init = false;
    }
    if (jbig1_enc_init(&j->jbig, j->width, j->height, STRIPE_L0, xqx_jbig_cb, j) != 0)
        return -1;
    j->jbig_init = true;
    jbig1_enc_bih(&j->jbig, j->bih);
    j->bih[19] = XQX_BIH_OPTIONS;

    uint8_t spg[15 * 12];
    put_u32_item(spg + 0 * 12, 0x80000000u, 180);
    put_u32_item(spg + 1 * 12, 0x20000005u, 1);
    put_u32_item(spg + 2 * 12, XQXI_DMDEFAULTSOURCE, 7);
    put_u32_item(spg + 3 * 12, XQXI_DMMEDIATYPE, 1);
    put_u32_item(spg + 4 * 12, 0x20000007u, 1);
    put_u32_item(spg + 5 * 12, XQXI_RESOLUTION_X, (uint32_t)j->dpi);
    put_u32_item(spg + 6 * 12, XQXI_RESOLUTION_Y, (uint32_t)j->dpi);
    put_u32_item(spg + 7 * 12, XQXI_RASTER_X, (uint32_t)j->width);
    put_u32_item(spg + 8 * 12, XQXI_RASTER_Y, (uint32_t)j->height);
    put_u32_item(spg + 9 * 12, XQXI_VIDEO_BPP, 1);
    put_u32_item(spg + 10 * 12, XQXI_VIDEO_X, (uint32_t)j->video_x);
    put_u32_item(spg + 11 * 12, XQXI_VIDEO_Y, (uint32_t)j->height);
    put_u32_item(spg + 12 * 12, XQXI_ECONOMODE, 0);
    put_u32_item(spg + 13 * 12, XQXI_DMPAPER, dm_paper_codes[j->paper]);
    put_u32_item(spg + 14 * 12, XQXI_END, 0xdeadbeefu);

    if (xqx_hdr(j, XQX_START_PAGE, 15) || raw_write(j, spg, sizeof(spg)))
        return -1;

    int eff_w = src_w * scale;
    int eff_h = src_h * scale;
    j->open = true;
    j->plane_started = false;
    j->plane_used = 0;
    j->scale = scale;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->crop_x = eff_w > j->video_x ? (eff_w - j->video_x) / 2 : 0;
    j->crop_y = eff_h > j->height ? (eff_h - j->height) / 2 : 0;
    j->next_y = 0;
    j->lines = 0;
    memset(j->cur_row, 0, (size_t)j->row_bytes);
    memset(j->err_cur, 0, (size_t)(j->video_x + 2) * sizeof(int16_t));
    memset(j->err_nxt, 0, (size_t)(j->video_x + 2) * sizeof(int16_t));
    return 0;
}

static int xqx_dither_row(xqx_job_t *j, const uint8_t *px)
{
    memset(j->cur_row, 0, (size_t)j->row_bytes);
    memset(j->err_nxt, 0, (size_t)(j->video_x + 2) * sizeof(int16_t));
    int eff_src_w = j->src_w * j->scale;
    int avail = eff_src_w > j->crop_x ? eff_src_w - j->crop_x : 0;
    int limit = avail < j->video_x ? avail : j->video_x;
    for (int x = 0; x < limit; x++) {
        int sx = j->scale == 1 ? (x + j->crop_x) : ((x + j->crop_x) >> 1);
        const uint8_t *p = px + (size_t)sx * (size_t)j->bpp;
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
    j->lines++;
    return jbig1_enc_row(&j->jbig, j->cur_row);
}

static int xqx_blank_row(xqx_job_t *j)
{
    memset(j->err_cur, 0, (size_t)(j->video_x + 2) * sizeof(int16_t));
    j->lines++;
    return jbig1_enc_row(&j->jbig, NULL);
}

static int page_line(void *job, int y, const uint8_t *px)
{
    xqx_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;

    for (int sub = 0; sub < j->scale; sub++) {
        int eff_y = y * j->scale + sub;
        if (eff_y < j->crop_y)
            continue;
        if (j->lines >= j->height)
            break;
        int rc = px ? xqx_dither_row(j, px) : xqx_blank_row(j);
        if (rc)
            return -1;
    }
    return 0;
}

static int page_end(void *job)
{
    xqx_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    while (j->lines < j->height) {
        j->lines++;
        if (jbig1_enc_row(&j->jbig, NULL))
            return -1;
    }
    if (jbig1_enc_finish(&j->jbig, false) || xqx_flush_plane(j) || xqx_hdr(j, XQX_END_PAGE, 0))
        return -1;
    j->open = false;
    j->pages++;
    return 0;
}

static int job_end(void *job)
{
    xqx_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed && j->pages) {
        static const char eoj[] = UEL "@PJL EOJ\n" UEL;
        if (xqx_hdr(j, XQX_END_DOC, 0) || raw_write(j, eoj, sizeof(eoj) - 1) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    if (j->jbig_init)
        jbig1_enc_free(&j->jbig);
    xqx_free_buffers(j);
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

const printer_driver_t hp_xqx_driver = {
    .id = "hp-xqx",
    .make_model = "HP LaserJet P1005 / M1005 / XQX",
    .usb_mfg = "Hewlett-Packard",
    .usb_mdl = "HP LaserJet P1005",
    .usb_vid = 0x03f0,
    .usb_pid = 0x3d17,
    .color = false,
    .scanner = false,
    .resolutions = {300, 600},
    .nresolutions = 2,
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
