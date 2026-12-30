// OKI Data / Olivetti HIPERC colour laser printer driver (foo2hiperc).
// Clean-room MIT implementation of PJL HIPERC preamble + "0010" 256-line band
// records (RECTYPE 0 / 1 / 255) at 300/600 dpi with lazy CMY allocation and duplex.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#define UEL "\033%-12345X"
#define BAND_LINES 256

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

typedef struct {
    printer_io_t io;
    int dpi, paper, sheet_w, sheet_h, left, top, raw_w, width, height, h256, stride;
    int src_w, src_h, bpp, next_y, y, pages;
    bool duplex, any_color, open, failed, refused;
    uint8_t *plane[4];      // C, M, Y allocated lazily on first colour pixel; K always present
    int16_t *err[4], *next[4];
    uint8_t ink[4][5120];   // port: per-row ink lives in the job; 20 KB on the 16 KB print stack would overflow
} hiperc_job_t;

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static int send_raw(hiperc_job_t *j, const void *d, size_t n)
{
    if (!j->failed && n && j->io.write(j->io.ctx, d, n) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int send_text(hiperc_job_t *j, const char *s)
{
    return send_raw(j, s, strlen(s));
}

static int alloc_plane(hiperc_job_t *j, int idx)
{
    if (!j->plane[idx]) {
        j->plane[idx] = calloc((size_t)j->stride * (size_t)j->h256, 1);
        if (!j->plane[idx]) {
            if (j->io.note)
                j->io.note(j->io.ctx, "out-of-memory", 0, 0);
            j->failed = true;
            return -1;
        }
    }
    if (!j->err[idx]) {
        j->err[idx] = calloc((size_t)j->raw_w + 2, sizeof(int16_t));
        j->next[idx] = calloc((size_t)j->raw_w + 2, sizeof(int16_t));
        if (!j->err[idx] || !j->next[idx]) {
            j->failed = true;
            return -1;
        }
    }
    return 0;
}

static void dither_row(hiperc_job_t *j, int idx, const uint8_t *ink, uint8_t *dst)
{
    int16_t *err = j->err[idx], *nxt = j->next[idx];
    memset(nxt, 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
    for (int x = 0; x < j->raw_w; x++) {
        int v = 255 - ink[x] + err[x + 1];
        v = v < 0 ? 0 : v > 255 ? 255 : v;
        const bool black = v < 128;
        const int e = black ? v : v - 255;
        err[x + 2] = (int16_t)(err[x + 2] + e * 7 / 16);
        nxt[x] = (int16_t)(nxt[x] + e * 3 / 16);
        nxt[x + 1] = (int16_t)(nxt[x + 1] + e * 5 / 16);
        nxt[x + 2] = (int16_t)(nxt[x + 2] + e / 16);
        if (black) {
            dst[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
            if (idx < 3)
                j->any_color = true;
        }
    }
    j->err[idx] = nxt;
    j->next[idx] = err;
}

static int emit_start_plane(hiperc_job_t *j, int nbie, int pn)
{
    uint8_t rec[52];
    uint32_t res_code = j->dpi == 300 ? 0u : 17u;
    uint32_t dup_code = !j->duplex ? 0u : ((j->pages & 1) ? 0x100u : 0x200u);
    put_be32(rec + 0, 52);
    put_be32(rec + 4, 0); // HIPERC_START_PAGE
    put_be32(rec + 8, 16);
    put_be32(rec + 12, ((uint32_t)nbie << 24) | ((uint32_t)pn << 16) | res_code);
    put_be32(rec + 16, (uint32_t)j->width);
    put_be32(rec + 20, 0);
    put_be32(rec + 24, dup_code);
    put_be32(rec + 28, 20);
    put_be32(rec + 32, 0x30303130u); // "0010" uncompressed band format
    put_be32(rec + 36, (uint32_t)j->width);
    put_be32(rec + 40, (uint32_t)j->h256);
    put_be32(rec + 44, BAND_LINES);
    put_be32(rec + 48, 0);
    return send_raw(j, rec, sizeof(rec));
}

static int emit_plane_bands(hiperc_job_t *j, int pn)
{
    const size_t band_bytes = (size_t)BAND_LINES * (size_t)j->stride;
    const uint8_t *base = j->plane[pn];
    uint8_t hdr[20];
    put_be32(hdr + 0, (uint32_t)(band_bytes + 20u));
    put_be32(hdr + 4, 1); // HIPERC_DATA
    put_be32(hdr + 8, 4);
    put_be32(hdr + 12, (uint32_t)pn << 24);
    put_be32(hdr + 16, (uint32_t)band_bytes);
    for (int y = 0; y < j->h256; y += BAND_LINES) {
        if (send_raw(j, hdr, sizeof(hdr)) ||
            send_raw(j, base + (size_t)y * (size_t)j->stride, band_bytes))
            return -1;
    }
    return 0;
}

static void free_job(hiperc_job_t *j)
{
    for (int i = 0; i < 4; i++) {
        free(j->plane[i]);
        free(j->err[i]);
        free(j->next[i]);
    }
    free(j);
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
#ifdef ESP_PLATFORM
    // Whole-page 1-bpp K plane alone needs ~4.4 MB at 600 dpi (~1.1 MB at 300 dpi).
    if (!heap_caps_get_total_size(MALLOC_CAP_SPIRAM))
        return NULL;
#endif
    hiperc_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->duplex = io->sides != 0;
    j->sheet_w = paper ? (17 * dpi / 2) : (dpi == 300 ? 2480 : 4960);
    j->sheet_h = paper ? (11 * dpi) : (dpi == 300 ? 3508 : 7016);
    // foo2hiperc-wrapper: 150x100 at 1200x600 => 75x100 at 600 dpi, 37x50 at 300 dpi.
    int ulx = dpi == 300 ? 37 : 75;
    int lrx = ulx + (ulx & 7);
    j->left = ulx & ~7;
    j->top = dpi == 300 ? 50 : 100;
    j->raw_w = j->sheet_w - j->left - lrx;
    j->width = (j->raw_w + 127) & ~127;
    j->height = j->sheet_h - 2 * j->top;
    j->h256 = (j->height + 255) & ~255;
    j->stride = j->width / 8;
    if (j->raw_w < 64 || j->height < 64 || alloc_plane(j, 3)) {
        free_job(j);
        return NULL;
    }

    char pjl[640];
    snprintf(pjl, sizeof(pjl),
             "%s@PJL\r\n"
             "@PJL RDYMSG DISPLAY = \"OnePrint\"\r\n"
             "@PJL SET OKIJOBACCOUNTJOB USERID=\"OnePrint\" JOBNAME=\"OnePrint\"\r\n"
             "@PJL SET OKIAUXJOBINFO DATA=\"DocumentName=OnePrint\"\r\n"
             "@PJL SET OKIAUXJOBINFO DATA=\"ReceptionTime=00:00:00 2026/01/01\"\r\n"
             "@PJL SET OKIAUTOTRAYSWITCH=ON\r\n"
             "@PJL SET OKIPAPERSIZECHECK=ENABLE\r\n"
             "@PJL SET RESOLUTION=%d\r\n"
             "@PJL SET PAPER=%s\r\n"
             "@PJL SET OKITRAYSEQUENCE=PAPERFEEDTRAY\r\n"
             "@PJL SET OKIPAPERFEED=TRAY1\r\n"
             "@PJL SET OKIMEDIATYPE = PLAIN\r\n"
             "@PJL SET LPARM:PCL OKIPRINTMARGIN=INCH1D6\r\n"
             "@PJL SET COPIES=1\r\n"
             "@PJL SET QTY=1\r\n"
             "@PJL SET HIPERCEFFECTIVEBLOCKSIZE=%d\r\n"
             "%s"
             "@PJL ENTER LANGUAGE=HIPERC\n",
             UEL, dpi, paper ? "LETTER" : "A4", j->sheet_w * j->sheet_h / 8,
             j->duplex ? "@PJL SET DUPLEX=ON\r\n" : "");
    if (send_text(j, pjl)) {
        free_job(j);
        return NULL;
    }
    return j;
}

// PSRAM this board can still hand out, and its largest single block. A native
// build has no such limit (SIZE_MAX); host tests pin both figures.
#ifndef ESP_PLATFORM
static size_t s_test_free, s_test_largest;
void oki_hiperc_test_psram(size_t free_bytes, size_t largest_block);
void oki_hiperc_test_psram(size_t free_bytes, size_t largest_block)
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

// A colour page needs the three CMY planes a monochrome job never allocates:
// one whole-page bitmap plus two error-diffusion rows each.
static bool color_fits(const hiperc_job_t *j)
{
    int missing = 0;
    for (int i = 0; i < 3; i++)
        if (!j->plane[i])
            missing++;
    if (!missing)
        return true;     // an earlier page of this job already holds them
    const size_t plane = (size_t)j->stride * (size_t)j->h256;
    const size_t rows = 2u * ((size_t)j->raw_w + 2u) * sizeof(int16_t);
    return (size_t)missing * (plane + rows) <= psram_free() && plane <= psram_largest();
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    hiperc_job_t *j = job;
    if (j->open || j->failed || j->refused || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    if (bpp == 3 && !color_fits(j)) {
        // Colour stays advertised at every resolution, but this board cannot
        // hold the CMY planes right now: refuse the job here, before any page
        // data is produced, instead of running out of memory mid-sheet.
        if (j->io.note)
            j->io.note(j->io.ctx, "color-out-of-memory", 0, 0);
        j->refused = true;
        return -1;
    }
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = j->y = 0;
    j->any_color = false;
    for (int i = 0; i < 4; i++) {
        if (j->plane[i])
            memset(j->plane[i], 0, (size_t)j->stride * (size_t)j->h256);
        if (j->err[i])
            memset(j->err[i], 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
    }
    j->pages++;
    j->open = true;
    return 0;
}

static int put_line(hiperc_job_t *j, const uint8_t *px)
{
    if (!px) {
        for (int i = 0; i < 4; i++)
            if (j->err[i])
                memset(j->err[i], 0, (size_t)(j->raw_w + 2) * sizeof(int16_t));
        j->y++;
        return 0;
    }
    uint8_t (*ink)[5120] = j->ink;   // port: the row buffer lives in the job, not on the print stack
    int lim = j->raw_w < 5120 ? j->raw_w : 5120;
    bool line_color = false;
    memset(ink[3], 0, (size_t)lim);
    if (j->bpp == 3) {
        memset(ink[0], 0, (size_t)lim);
        memset(ink[1], 0, (size_t)lim);
        memset(ink[2], 0, (size_t)lim);
        for (int x = 0; x < lim && x + j->left < j->src_w; x++) {
            const uint8_t *s = px + (size_t)(x + j->left) * 3u;
            int c = 255 - s[0], m = 255 - s[1], yv = 255 - s[2];
            int k = c < m ? c : m;
            if (yv < k)
                k = yv;
            ink[0][x] = (uint8_t)(c - k);
            ink[1][x] = (uint8_t)(m - k);
            ink[2][x] = (uint8_t)(yv - k);
            ink[3][x] = (uint8_t)k;
            if (ink[0][x] || ink[1][x] || ink[2][x])
                line_color = true;
        }
    } else {
        for (int x = 0; x < lim && x + j->left < j->src_w; x++)
            ink[3][x] = (uint8_t)(255 - px[x + j->left]);
    }
    if (line_color && !j->plane[0]) {
        for (int i = 0; i < 3; i++)
            if (alloc_plane(j, i))
                return -1;
    }
    int first = j->plane[0] ? 0 : 3;
    for (int i = first; i < 4; i++)
        dither_row(j, i, ink[i], j->plane[i] + (size_t)j->y * (size_t)j->stride);
    j->y++;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    hiperc_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    y -= j->top;
    return y < 0 || y >= j->height ? 0 : put_line(j, px);
}

static int page_end(void *job)
{
    hiperc_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    j->open = false;
    if (j->any_color && j->plane[0]) {
        for (int i = 0; i < 4; i++)
            if (emit_start_plane(j, 4, i))
                return -1;
        for (int i = 0; i < 4; i++)
            if (emit_plane_bands(j, i))
                return -1;
    } else {
        if (emit_start_plane(j, 1, 3) || emit_plane_bands(j, 3))
            return -1;
    }
    uint8_t end_rec[8];
    put_be32(end_rec + 0, 8);
    put_be32(end_rec + 4, 255); // HIPERC_END_PAGE
    return send_raw(j, end_rec, sizeof(end_rec));
}

static int job_end(void *job)
{
    hiperc_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    // A refused job still opened a PJL job in job_begin: close it, so the
    // printer is not left waiting inside HIPERC. The refusal is not a printer
    // link failure, so job_end still returns 0.
    if (!j->failed && (j->pages > 0 || j->refused)) {
        send_text(j, UEL "@PJL\r\n@PJL EOJ NAME = \"End \"\n" UEL);
        if (!j->failed && j->io.sync && j->io.sync(j->io.ctx, NULL) < 0)
            j->failed = true;
    }
    int r = j->failed ? -1 : 0;
    free_job(j);
    return r;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = dpi == 300 ? 2480 : 4960, h = dpi == 300 ? 3508 : 7016;
    uint8_t *row = malloc((size_t)w * 3u);
    void *j = row ? job_begin(d, io, dpi, 0) : NULL;
    int r = j ? page_begin(j, w, h, 3) : -1;
    for (int y = 0; y < h && !r; y++) {
        const bool frame = y > h / 4 && y < h * 3 / 4;
        if (frame) {
            memset(row, 255, (size_t)w * 3u);
            for (int x = w / 8; x < w * 7 / 8; x++) {
                uint8_t v = (uint8_t)((x - w / 8) * 255 / (w * 3 / 4));
                row[x * 3 + 0] = v;
                row[x * 3 + 1] = (uint8_t)(255 - v);
                row[x * 3 + 2] = 64;
            }
        }
        r = page_line(j, y, frame ? row : NULL);
        if (io->progress && (y & 63) == 0)
            io->progress(io->ctx, y, h);
    }
    if (!r)
        r = page_end(j);
    if (j && job_end(j))
        r = -1;
    free(row);
    return r;
}

const printer_driver_t oki_hiperc_driver = {
    .id = "oki-hiperc",
    .make_model = "OKI C301dn / C310dn / C3xxx / C5xxx (HIPERC)",
    .usb_mfg = "OKI DATA CORP",
    .usb_mdl = "C310dn",
    .color = true,
    .scanner = false,
    .duplex = DUPLEX_ROTATED,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = papers,
    .npapers = 2,
    .margin_left = 318,
    .margin_right = 318,
    .margin_top = 423,
    .margin_bottom = 423,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
