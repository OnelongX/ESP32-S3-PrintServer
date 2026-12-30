// HP LaserJet Pro CP1025 / CP1025nw color ZjStream (LJZjsColor) driver.
// Clean-room ITU-T T.82 JBIG1 per CMYK plane, ZJS chunks modeled on the
// foo2zjs CP1025 layout: START_PAGE PLANE=4, planes Y/M/C/K each with
// START_PLANE + BIH/BID + END_JBIG + END_PLANE, dot counts at END_PAGE.
#include "printer_driver.h"
#include "jbig1_enc.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

// The engine puts the raster at its printable origin, not at the paper corner.
// foo2zjs and HPLIP crop these margins; sending the whole sheet shifts the
// image right and down by 4 mm and loses the far edges.
#define CROP_X 96
#define CROP_Y 96
#define CP_DPI 600
#define CP_L0 128

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

typedef struct { uint8_t *data; size_t len, cap; } cp_buf_t;
typedef struct cp_job cp_job_t;
typedef struct { cp_job_t *job; int idx; } cp_emit_ctx_t;

struct cp_job {
    printer_io_t io;
    int dpi, paper, raw_w, width, height, row_bytes;
    int src_w, src_h, bpp, next_y, lines, pages;
    bool open, failed, refused;
    jbig1_enc_t enc[4];
    bool enc_init[4];
    cp_buf_t plane[4];
    uint8_t *row[4];
    int16_t *err_cur[4], *err_nxt[4];
    uint32_t dots[4];
    cp_emit_ctx_t emit_ctx[4];
};

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}
static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
}
static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static int raw_write(cp_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0) j->failed = true;
    return j->failed ? -1 : 0;
}
static int zj_chunk(cp_job_t *j, uint32_t type, uint32_t items, uint16_t reserved,
                    const void *payload, size_t plen)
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
static int buf_append(cp_buf_t *b, const uint8_t *data, size_t n)
{
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 65536u;
        while (cap < b->len + n) cap *= 2u;
        uint8_t *q = realloc(b->data, cap);
        if (!q) return -1;
        b->data = q; b->cap = cap;
    }
    if (n) memcpy(b->data + b->len, data, n);
    b->len += n;
    return 0;
}
static int cp_emit(void *ctx, const uint8_t *data, size_t len)
{
    cp_emit_ctx_t *e = ctx;
    if (buf_append(&e->job->plane[e->idx], data, len)) {
        e->job->failed = true;
        return -1;
    }
    return 0;
}

static void cp_cleanup(cp_job_t *j)
{
    for (int p = 0; p < 4; p++) {
        if (j->enc_init[p]) { jbig1_enc_free(&j->enc[p]); j->enc_init[p] = false; }
        free(j->row[p]); j->row[p] = NULL;
        free(j->err_cur[p]); j->err_cur[p] = NULL;
        free(j->err_nxt[p]); j->err_nxt[p] = NULL;
        free(j->plane[p].data); memset(&j->plane[p], 0, sizeof(j->plane[p]));
        j->dots[p] = 0;
    }
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || dpi != CP_DPI || paper < 0 || paper >= 2) return NULL;
    (void)d;
    cp_job_t *j = calloc(1, sizeof(*j));
    if (!j) return NULL;
    j->io = *io; j->dpi = dpi; j->paper = paper;
    j->raw_w = dots(papers[paper].width, dpi) - 2 * CROP_X;
    j->width = (j->raw_w + 127) & ~127;
    j->height = dots(papers[paper].height, dpi) - 2 * CROP_Y;
    j->row_bytes = j->width / 8;
    if (j->width < 128 || j->height < 1) { free(j); return NULL; }

    static const char pjl[] =
        "\033%-12345X@PJL JOB\n"
        "@PJL SET JAMRECOVERY=OFF\n"
        "@PJL SET DENSITY=3\n"
        "@PJL SET ECONOMODE=OFF\n"
        "@PJL SET RET=MEDIUM\n"
        "@PJL INFO STATUS\n"
        "@PJL USTATUS DEVICE = ON\n"
        "@PJL USTATUS JOB = ON\n"
        "@PJL USTATUS PAGE = ON\n"
        "@PJL USTATUS TIMED = 30\n"
        "@PJL SET JOBATTR=\"JobAttr4=20261223100000\"\0"
        "\033%-12345XJZJZ";
    uint8_t sdoc[3 * 12];
    put_item_u32(sdoc + 0, 1 /* ZJI_DMCOLLATE */, 0);
    put_item_u32(sdoc + 12, 2 /* ZJI_DMDUPLEX */, 1);
    put_item_u32(sdoc + 24, 0 /* ZJI_PAGECOUNT */, 0);
    if (raw_write(j, pjl, sizeof(pjl) - 1) ||
        zj_chunk(j, 0 /* ZJT_START_DOC */, 3, 36, sdoc, sizeof(sdoc))) {
        free(j); return NULL;
    }
    return j;
}

#ifndef ESP_PLATFORM
static size_t s_test_free, s_test_largest;
void hp_cp1025_test_psram(size_t free_bytes, size_t largest_block);
void hp_cp1025_test_psram(size_t free_bytes, size_t largest_block)
{
    s_test_free = free_bytes;
    s_test_largest = largest_block;
}
#endif

static size_t psram_free(void)
{
#ifdef ESP_PLATFORM
    return heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
#else
    return s_test_free ? s_test_free : (size_t)-1;
#endif
}

static size_t psram_largest(void)
{
#ifdef ESP_PLATFORM
    return heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
#else
    return s_test_largest ? s_test_largest : (size_t)-1;
#endif
}

// Four 600 dpi JBIG1 CMYK plane buffers + error-diffusion rows need headroom
// in PSRAM so a complex colour page does not fail mid-stream after START_PAGE.
static bool color_fits(const cp_job_t *j)
{
    const size_t plane_budget = 512u * 1024u;
    const size_t per_plane = plane_budget + (size_t)j->row_bytes +
                             2u * ((size_t)j->width + 2u) * sizeof(int16_t);
    return 4u * per_plane <= psram_free() && plane_budget <= psram_largest();
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    cp_job_t *j = job;
    if (!j || j->open || j->failed || j->refused || src_w < 1 || src_w > 10000 || src_h < 1 || src_h > 20000 ||
        (bpp != 1 && bpp != 3)) return -1;
    if (bpp == 3 && !color_fits(j)) {
        if (j->io.note)
            j->io.note(j->io.ctx, "color-out-of-memory", 0, 0);
        j->refused = true;
        return -1;
    }
    for (int p = 0; p < 4; p++) {
        j->row[p] = malloc((size_t)j->row_bytes);
        j->err_cur[p] = calloc((size_t)(j->width + 2), sizeof(int16_t));
        j->err_nxt[p] = calloc((size_t)(j->width + 2), sizeof(int16_t));
        j->emit_ctx[p].job = j; j->emit_ctx[p].idx = p;
        memset(&j->plane[p], 0, sizeof(j->plane[p]));
        if (!j->row[p] || !j->err_cur[p] || !j->err_nxt[p] ||
            jbig1_enc_init(&j->enc[p], j->width, j->height, CP_L0, cp_emit, &j->emit_ctx[p]) != 0) {
            cp_cleanup(j);
            j->failed = true;
            return -1;
        }
        j->enc_init[p] = true;
        uint8_t bih[20];
        jbig1_enc_bih(&j->enc[p], bih);
        if (buf_append(&j->plane[p], bih, sizeof(bih))) {
            cp_cleanup(j);
            j->failed = true;
            return -1;
        }
        j->dots[p] = 0;
    }
    uint8_t spg[13 * 12];
    size_t idx = 0;
    put_item_u32(spg + (idx++) * 12, 20 /* ZJI_PLANE */, 4);
    put_item_u32(spg + (idx++) * 12, 17 /* ZJI_VIDEO_X */, (uint32_t)j->raw_w);
    put_item_u32(spg + (idx++) * 12, 18 /* ZJI_VIDEO_Y */, (uint32_t)j->height);
    put_item_u32(spg + (idx++) * 12, 16 /* ZJI_VIDEO_BPP */, 1);
    put_item_u32(spg + (idx++) * 12, 12 /* ZJI_RASTER_X */, (uint32_t)j->width);
    put_item_u32(spg + (idx++) * 12, 13 /* ZJI_RASTER_Y */, (uint32_t)j->height);
    put_item_u32(spg + (idx++) * 12, 7 /* ZJI_NBIE */, 4);
    put_item_u32(spg + (idx++) * 12, 8 /* ZJI_RESOLUTION_X */, (uint32_t)j->dpi);
    put_item_u32(spg + (idx++) * 12, 9 /* ZJI_RESOLUTION_Y */, (uint32_t)j->dpi);
    put_item_u32(spg + (idx++) * 12, 5 /* ZJI_DMDEFAULTSOURCE */, 7);
    put_item_u32(spg + (idx++) * 12, 4 /* ZJI_DMCOPIES */, 1);
    put_item_u32(spg + (idx++) * 12, 3 /* ZJI_DMPAPER */, j->paper ? 1 : 9);
    put_item_u32(spg + (idx++) * 12, 6 /* ZJI_DMMEDIATYPE */, 1);
    if (zj_chunk(j, 2 /* ZJT_START_PAGE */, 13, 156, spg, sizeof(spg))) return -1;
    j->src_w = src_w; j->src_h = src_h; j->bpp = bpp;
    j->next_y = 0; j->lines = 0; j->open = true;
    return 0;
}

static int render_row(cp_job_t *j, const uint8_t *px)
{
    if (!px) {
        for (int p = 0; p < 4; p++) {
            memset(j->err_cur[p], 0, (size_t)(j->width + 2) * sizeof(int16_t));
            memset(j->err_nxt[p], 0, (size_t)(j->width + 2) * sizeof(int16_t));
            if (jbig1_enc_row(&j->enc[p], NULL)) return -1;
        }
        j->lines++;
        return 0;
    }
    for (int p = 0; p < 4; p++) {
        memset(j->row[p], 0, (size_t)j->row_bytes);
        memset(j->err_nxt[p], 0, (size_t)(j->width + 2) * sizeof(int16_t));
    }
    int limit = j->src_w - CROP_X < j->raw_w ? j->src_w - CROP_X : j->raw_w;
    for (int x = 0; x < j->width; x++) {
        int ink[4] = {0, 0, 0, 0};
        if (x < limit) {
            if (j->bpp == 3) {
                const uint8_t *q = px + (size_t)x * 3u;
                int c = 255 - q[0], m = 255 - q[1], y = 255 - q[2];
                int k = c < m ? c : m; if (y < k) k = y;
                ink[0] = c - k; ink[1] = m - k; ink[2] = y - k; ink[3] = k;
            } else {
                ink[3] = 255 - px[x];
            }
        }
        for (int p = 0; p < 4; p++) {
            int val = (255 - ink[p]) + j->err_cur[p][x + 1];
            if (val < 0) val = 0;
            else if (val > 255) val = 255;
            bool black = val < 128;
            int qerr = val - (black ? 0 : 255);
            j->err_cur[p][x + 2] += (int16_t)((qerr * 7) / 16);
            j->err_nxt[p][x + 0] += (int16_t)((qerr * 3) / 16);
            j->err_nxt[p][x + 1] += (int16_t)((qerr * 5) / 16);
            j->err_nxt[p][x + 2] += (int16_t)(qerr / 16);
            if (black) {
                j->row[p][x >> 3] |= (uint8_t)(0x80u >> (x & 7));
                j->dots[p]++;
            }
        }
    }
    for (int p = 0; p < 4; p++) {
        int16_t *tmp = j->err_cur[p]; j->err_cur[p] = j->err_nxt[p]; j->err_nxt[p] = tmp;
        if (jbig1_enc_row(&j->enc[p], j->row[p])) return -1;
    }
    j->lines++;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    cp_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h) return -1;
    j->next_y++;
    y -= CROP_Y;
    if (y < 0 || y >= j->height) return 0;
    return render_row(j, px ? px + (size_t)CROP_X * (size_t)j->bpp : NULL);
}

static void free_planes(cp_job_t *j)
{
    for (int p = 0; p < 4; p++) {
        free(j->plane[p].data); memset(&j->plane[p], 0, sizeof(j->plane[p]));
    }
}

static int page_end(void *job)
{
    cp_job_t *j = job;
    if (!j->open || j->failed) return -1;
    while (j->lines < j->height) {
        if (render_row(j, NULL)) return -1;
    }
    for (int p = 0; p < 4; p++)
        if (jbig1_enc_finish(&j->enc[p], true)) return -1;

    static const int order[4] = {2, 1, 0, 3}; // Y, M, C, K
    static const uint16_t plane_num[4] = {3, 2, 1, 4};
    for (int o = 0; o < 4; o++) {
        int p = order[o];
        uint8_t it[12];
        put_item_u32(it, 20 /* ZJI_PLANE */, plane_num[o]);
        if (zj_chunk(j, 9 /* ZJT_START_PLANE */, 1, 12, it, sizeof(it))) return -1;
        cp_buf_t *b = &j->plane[p];
        if (b->len < 20) return -1;
        if (zj_chunk(j, 4 /* ZJT_JBIG_BIH */, 0, 0, b->data, 20)) return -1;
        size_t off = 20;
        while (off < b->len) {
            size_t n = b->len - off;
            if (n > 65536u) n = 65536u;
            bool last = off + n >= b->len;
            size_t plen = n + (last ? 16u : 0u);
            uint8_t hdr[16];
            static const uint8_t pad[16] = {0};
            put_be32(hdr + 0, (uint32_t)(16u + plen));
            put_be32(hdr + 4, 5 /* ZJT_JBIG_BID */);
            put_be32(hdr + 8, 0);
            put_be16(hdr + 12, 0);
            put_be16(hdr + 14, 0x5a5au);
            if (raw_write(j, hdr, sizeof(hdr)) || raw_write(j, b->data + off, n) ||
                (last && raw_write(j, pad, sizeof(pad))))
                return -1;
            off += n;
        }
        if (zj_chunk(j, 6 /* ZJT_END_JBIG */, 0, 0, NULL, 0) ||
            zj_chunk(j, 10 /* ZJT_END_PLANE */, 1, 12, it, sizeof(it)))
            return -1;
    }
    uint8_t ep[8 * 12];
    for (int k = 0; k < 4; k++) put_item_u32(ep + k * 12, (uint16_t)(0x8200u + k), j->dots[k]);
    for (int k = 0; k < 4; k++) put_item_u32(ep + (4 + k) * 12, (uint16_t)(0x8204u + k), j->dots[k]);
    if (zj_chunk(j, 3 /* ZJT_END_PAGE */, 8, 96, ep, sizeof(ep))) return -1;
    cp_cleanup(j);
    j->open = false;
    j->pages++;
    return 0;
}

static int job_end(void *job)
{
    cp_job_t *j = job;
    if (j->open && page_end(j)) j->failed = true;
    if (!j->failed) {
        static const char eoj[] = "\033%-12345X@PJL EOJ\n\033%-12345X";
        if (zj_chunk(j, 1 /* ZJT_END_DOC */, 0, 0, NULL, 0) ||
            raw_write(j, eoj, sizeof(eoj) - 1) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    cp_cleanup(j);
    free_planes(j);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (dpi != CP_DPI) return -1;
    int w = dots(papers[0].width, dpi), h = dots(papers[0].height, dpi);
    uint8_t *row = malloc((size_t)w * 3u);
    if (!row) return -1;
    cp_job_t *j = job_begin(d, io, dpi, 0);
    if (!j) { free(row); return -1; }
    int rc = page_begin(j, w, h, 3);
    for (int y = 0; !rc && y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t rgb[3] = {255, 255, 255};
            if (y >= h / 10 && y < 9 * h / 10 && x >= w / 10 && x < 9 * w / 10) {
                int band = (y - h / 10) * 6 / (9 * h / 10 - h / 10);
                if (band > 5) band = 5;
                static const uint8_t cols[6][3] = {{0,0,0},{0,255,255},{255,0,255},{255,255,0},{255,0,0},{0,0,255}};
                memcpy(rgb, cols[band], 3);
            }
            row[x * 3] = rgb[0]; row[x * 3 + 1] = rgb[1]; row[x * 3 + 2] = rgb[2];
        }
        rc = page_line(j, y, row);
        if (io->progress && (y & 63) == 63)
            io->progress(io->ctx, y, h);
    }
    if (!rc) rc = page_end(j);
    int end = job_end(j);
    free(row);
    return rc || end ? -1 : 0;
}

const printer_driver_t hp_cp1025_color_driver = {
    .id = "hp-cp1025-color",
    .make_model = "HP LaserJet Pro CP1025 / CP1025nw (color ZjStream)",
    .usb_mfg = "HP", .usb_mdl = "HP LaserJet Pro CP1025",
    .usb_vid = 0x03f0, .usb_pid = 0x0b2a,
    .color = true, .scanner = false,
    .resolutions = {600}, .nresolutions = 1,
    .papers = papers, .npapers = 2,
    .margin_left = 0, .margin_right = 0, .margin_top = 0, .margin_bottom = 0,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line,
    .page_end = page_end, .job_end = job_end, .test_page = test_page,
};
