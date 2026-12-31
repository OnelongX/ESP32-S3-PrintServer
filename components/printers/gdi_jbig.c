// Host-based printers that take one JBIG image per plane, in five framings:
//   DDST   Ricoh SP 112 / SP 201                    mono, PJL text around the image
//   HBPL2  Fuji Xerox / Xerox / Epson / Dell        mono or CMYK
//   ZJS    HP Color LaserJet 1600 / 2600n / CP1215  CMYK in 100-line strips
//   LAVA   Konica Minolta magicolor / OKI C110 / Xerox Phaser 6115/6121 (foo2lava -z0/-z2)
//   OPL    Konica Minolta magicolor 2480 MF         (foo2lava -z1)
// The framings and margins are those of the foo2zjs drivers in CUPS.
#include "printer_driver.h"
#include "opd_engines.h"
#include "jbig1_enc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#define DPI 600
#define UEL "\033%-12345X"
#define PART 65536          // Ricoh, HBPL and LAVAFLOW printers dislike longer pieces
#define STRIP 100

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const int sheet_w[] = {4960, 5100}, sheet_h[] = {7016, 6600};

enum { DDST = OPD_GDI_DDST, HBPL2 = OPD_GDI_HBPL2, CLJ = OPD_GDI_CLJ, LAVA = OPD_GDI_LAVA, OPL = OPD_GDI_OPL };
typedef opd_gdi_jbig_t model_t;

static const model_t ddst = {DDST, 0, 0};
static const model_t hbpl2 = {HBPL2, 72, 100};    // 75 in foo2zjs, which cuts whole bytes
static const model_t hbpl2_color = {HBPL2, 74, 100};
static const model_t clj2600 = {CLJ, 88, 84};
static const model_t lava = {LAVA, 104, 100};
static const model_t opl = {OPL, 104, 100};

typedef struct job job_t;
typedef struct {
    job_t *job;
    jbig1_enc_t enc;
    bool started;
    uint8_t *row, *data;
    size_t len, cap;
    uint32_t dots;
    int16_t *err, *next;
} plane_t;

struct job {
    printer_io_t io;
    const model_t *m;
    int paper, left, width, height, padded, stride;
    int src_w, src_h, bpp, next_y, y, planes, pages;
    bool open, failed, refused, first_part;
    plane_t p[4];               // C, M, Y, K; a gray page uses only the last
    uint8_t ink[4][5120];       // port: per-row ink lives on the heap; 20 KB on the 16 KB stack would overflow
};

static int send(job_t *j, const void *d, size_t n)
{
    if (!j->failed && n && j->io.write(j->io.ctx, d, n) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int text(job_t *j, const char *s)
{
    return send(j, s, strlen(s));
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// ---------------------------------------------------------------- framings

// DDST: the image goes out in announced parts; the first one holds the BIH too.
static int ddst_part(job_t *j)
{
    plane_t *p = &j->p[3];
    char s[48];
    snprintf(s, sizeof(s), "@PJL SET IMAGELEN=%zu\r\n", p->len);
    int r = text(j, s) || send(j, p->data, p->len) ? -1 : 0;
    p->len = 0;
    j->first_part = false;
    return r;
}

static int ddst_page(job_t *j)
{
    char s[320];
    snprintf(s, sizeof(s), "@PJL SET PAGESTATUS=START\r\n@PJL SET COPIES=1\r\n@PJL SET MEDIASOURCE=TRAY1\r\n"
             "@PJL SET MEDIATYPE=PLAINRECYCLE\r\n@PJL SET PAPER=%s\r\n@PJL SET PAPERWIDTH=%d\r\n"
             "@PJL SET PAPERLENGTH=%d\r\n@PJL SET RESOLUTION=600\r\n",
             j->paper ? "LETTER" : "A4", j->width, j->height);
    return text(j, s);
}

static int hbpl_record(job_t *j, const char *type, uint8_t rec[64])
{
    rec[0] = 033;
    memcpy(rec + 1, type, 2);
    rec[3] = 60;
    return send(j, rec, 64);
}

static int hbpl_page(job_t *j)
{
    static const uint8_t order[4] = {2, 1, 0, 3};   // Y, M, C, K
    uint8_t r[64] = {0};
    size_t total = 0;
    for (int i = 0; i < 4; i++)
        total += j->p[i].len;
    const uint32_t dots = (uint32_t)j->padded * (uint32_t)j->height;
    le32(r + 4, (uint32_t)j->padded);
    le32(r + 8, (uint32_t)j->height);
    le32(r + 12, dots / (j->planes == 4 ? 2 : 8));
    le32(r + 16, (uint32_t)total);
    r[20] = j->paper ? 4 : 1;
    r[21] = 1;                      // plain paper
    r[22] = j->planes == 4;
    r[24] = DPI & 255;
    r[25] = DPI >> 8;
    for (int i = 0; i < 4; i++)     // gray: only the last one counts
        le32(r + 26 + 4 * i, (uint32_t)j->p[order[i]].len);
    if (hbpl_record(j, "PS", r))
        return -1;
    for (int i = 0; i < 4; i++)
        if (send(j, j->p[order[i]].data, j->p[order[i]].len))
            return -1;
    memset(r, 0, sizeof(r));
    return hbpl_record(j, "PE", r);
}

static int lava_plane(job_t *j, const plane_t *p, char c_ink, char c_white)
{
    if (p->len <= 20)
        return -1;
    static const uint8_t zero[32] = {0};
    char cmd[64];
    if (text(j, "\033*b20V") || send(j, p->data, 20))
        return -1;
    const uint8_t *bid = p->data + 20;
    size_t rem = p->len - 20;
    while (rem > PART) {
        if (text(j, "\033*b65536V") || send(j, bid, PART))
            return -1;
        bid += PART;
        rem -= PART;
    }
    size_t pad = (32 - (rem & 31u)) & 31u;
    snprintf(cmd, sizeof(cmd), "\033*b%zuW", rem + pad);
    if (text(j, cmd) || send(j, bid, rem) || (pad && send(j, zero, pad)))
        return -1;
    uint32_t total = (uint32_t)j->padded * (uint32_t)j->height;
    // uint32_t is unsigned long on the xtensa toolchain, so %u needs an explicit cast.
    snprintf(cmd, sizeof(cmd), "\033*x%u%c\033*x%u%c", (unsigned)p->dots, c_ink,
             (unsigned)(total - p->dots), c_white);
    return text(j, cmd);
}

static int lava_page(job_t *j)
{
    bool has_cmy = j->planes == 4 && (j->p[0].dots || j->p[1].dots || j->p[2].dots);
    int nbie = has_cmy ? 4 : 1;
    char hdr[160];
    snprintf(hdr, sizeof(hdr), "\033&l0O\033*r%dU\033*g%dW", nbie == 4 ? -1004 : 1, nbie == 4 ? 26 : 8);
    if (text(j, hdr))
        return -1;
    uint8_t gbuf[26];
    gbuf[0] = 2;
    gbuf[1] = (uint8_t)nbie;
    for (int i = 0; i < nbie; i++) {
        uint8_t *e = gbuf + 2 + 6 * i;
        e[0] = DPI >> 8;
        e[1] = DPI & 255;
        e[2] = DPI >> 8;
        e[3] = DPI & 255;
        e[4] = 0;
        e[5] = 2;
    }
    if (send(j, gbuf, (size_t)(2 + 6 * nbie)))
        return -1;
    snprintf(hdr, sizeof(hdr),
             "\033*b1234M\033&l%dA\033&l255H\033&l0M\033&l0E\033*r%dS\033*r%dT"
             "\033&l0U\033&l0Z\033*p%dX\033*p%dY\033*r1A",
             j->paper ? 2 : 26, j->padded, j->height, DPI / 6, DPI / 6);
    if (text(j, hdr))
        return -1;
    // foo2lava.c write_page(): Yellow (3), Magenta (2), Cyan (1), Black (4).
    if (nbie == 4) {
        if (lava_plane(j, &j->p[2], 'Y', 'U') || lava_plane(j, &j->p[1], 'M', 'V') ||
            lava_plane(j, &j->p[0], 'C', 'Z'))
            return -1;
    }
    if (lava_plane(j, &j->p[3], 'K', 'W'))
        return -1;
    return text(j, "\033*rC\033&l0H");
}

static int opl_plane(job_t *j, const plane_t *p, unsigned mask)
{
    if (p->len <= 20)
        return -1;
    static const uint8_t zero[32] = {0};
    char hdr[160];
    snprintf(hdr, sizeof(hdr),
             "RasterObject.Planes=%06X,0,0,0,0,0,0;RasterObject.Width=%d;RasterObject.Height=%d;"
             "RasterObject.Data#20=",
             mask, j->padded, j->height);
    if (text(j, hdr) || send(j, p->data, 20) || text(j, ";"))
        return -1;
    const uint8_t *bid = p->data + 20;
    size_t rem = p->len - 20;
    while (rem > 32768) {
        if (text(j, "RasterObject.Data#32768=") || send(j, bid, 32768) || text(j, ";"))
            return -1;
        bid += 32768;
        rem -= 32768;
    }
    size_t pad = (32 - (rem & 31u)) & 31u;
    snprintf(hdr, sizeof(hdr), "RasterObject.Data#%zu=", rem + pad);
    return text(j, hdr) || send(j, bid, rem) || (pad && send(j, zero, pad)) || text(j, ";") ? -1 : 0;
}

static int opl_page(job_t *j)
{
    bool has_cmy = j->planes == 4 && (j->p[0].dots || j->p[1].dots || j->p[2].dots);
    char hdr[160];
    snprintf(hdr, sizeof(hdr),
             "MediaSize=%s;MediaType=plain;MediaInputTrayCheck=top;RasterObject.BitsPerPixel=1;",
             j->paper ? "na_letter_8.5x11in" : "iso_a4_210x297mm");
    if (text(j, hdr))
        return -1;
    // foo2lava.c MODEL_2480MF: Cyan (00FFFF), Magenta (FF00FF), Yellow (FFFF00), Black (000000).
    if (has_cmy) {
        if (opl_plane(j, &j->p[0], 0x00FFFFu) || opl_plane(j, &j->p[1], 0xFF00FFu) ||
            opl_plane(j, &j->p[2], 0xFFFF00u))
            return -1;
    }
    return opl_plane(j, &j->p[3], 0x000000u) || text(j, "Event=EndOfPage;") ? -1 : 0;
}

static size_t item(uint8_t *b, size_t n, unsigned id, uint32_t v)
{
    be32(b + n, 12);
    b[n + 4] = (uint8_t)(id >> 8);
    b[n + 5] = (uint8_t)id;
    b[n + 6] = 1;
    b[n + 7] = 0;
    be32(b + n + 8, v);
    return n + 12;
}

static int chunk(job_t *j, unsigned type, unsigned items, unsigned reserved, const uint8_t *b, size_t n,
                 const uint8_t *data, size_t len)
{
    static const uint8_t zero[4];
    const size_t pad = (4 - len % 4) % 4;
    uint8_t h[16];
    be32(h, (uint32_t)(16 + n + len + pad));
    be32(h + 4, type);
    be32(h + 8, items);
    h[12] = (uint8_t)(reserved >> 8);
    h[13] = (uint8_t)reserved;
    h[14] = h[15] = 0x5a;
    return send(j, h, 16) || send(j, b, n) || send(j, data, len) || send(j, zero, pad) ? -1 : 0;
}

static int clj_page(job_t *j)
{
    uint8_t b[160];
    size_t n = item(b, 0, 0x14, (uint32_t)j->planes);
    n = item(b, n, 3, j->paper ? 1 : 9);
    n = item(b, n, 4, 1);           // copies
    n = item(b, n, 5, 7);           // automatic tray
    n = item(b, n, 6, 1);           // plain paper
    n = item(b, n, 7, (uint32_t)j->planes);
    n = item(b, n, 8, DPI);
    n = item(b, n, 9, DPI);
    n = item(b, n, 12, (uint32_t)j->width);
    n = item(b, n, 13, (uint32_t)j->height);
    n = item(b, n, 16, 1);
    n = item(b, n, 17, (uint32_t)j->width);
    n = item(b, n, 18, (uint32_t)j->height);
    if (chunk(j, 2, 13, 0x9c, b, n, NULL, 0))
        return -1;
    for (int i = 4 - j->planes; i < 4; i++) {
        n = item(b, 0, 0x65, 1);
        n = item(b, n, 0x68, (uint32_t)j->padded);
        n = item(b, n, 0x6b, (uint32_t)j->padded);
        n = item(b, n, 0x69, STRIP);
        n = item(b, n, 0x6a, 1);
        n = item(b, n, 0x10, 1);
        n = item(b, n, 0x14, (uint32_t)i + 1);
        static const uint8_t bih_item[12] = {0, 0, 0, 32, 0, 0x66, 4, 0, 0, 0, 0, 20};
        memcpy(b + n, bih_item, 12);
        uint8_t *h = b + n + 12;
        memset(h, 0, 20);
        h[2] = 1;
        be32(h + 4, (uint32_t)j->padded);
        be32(h + 8, STRIP);
        be32(h + 12, 128);
        h[16] = 16;
        h[18] = 3;
        h[19] = 0x5c;
        if (chunk(j, 12, 8, 0x74, b, n + 32, NULL, 0))
            return -1;
    }
    return 0;
}

static int clj_strip(job_t *j, int lines)
{
    const bool last = j->y == j->height;
    uint8_t b[36];
    for (int i = 4 - j->planes; i < 4; i++) {
        plane_t *p = &j->p[i];
        size_t n = item(b, 0, 0x14, (uint32_t)i + 1);
        if (last) {
            n = item(b, n, 0x69, (uint32_t)lines);
            n = item(b, n, 0x67, 1);
        }
        if (chunk(j, 12, last ? 3 : 1, last ? 0x24 : 0x0c, b, n, p->data, p->len))
            return -1;
        p->len = 0;
    }
    return 0;
}

static int clj_end_page(job_t *j)
{
    uint8_t b[96];
    size_t n = 0;
    for (unsigned i = 0; i < 8; i++)
        n = item(b, n, 0x8200 + i, i % 4 == 3 || j->planes == 4);
    return chunk(j, 3, 8, 0x60, b, n, NULL, 0);
}

// ---------------------------------------------------------------- raster

static int emit(void *ctx, const uint8_t *d, size_t n)
{
    plane_t *p = ctx;
    job_t *j = p->job;
    while (n) {
        // DDST knows a part is not the last one only when more data arrives.
        const size_t part = PART + (j->first_part ? 20 : 0);
        if (j->m->framing == DDST && p->len == part && ddst_part(j))
            return -1;
        size_t take = n;
        if (j->m->framing == DDST && take > part - p->len)
            take = p->len == part ? 0 : part - p->len;
        if (p->len + take > p->cap) {
            size_t cap = p->cap ? p->cap * 2 : PART + 20;
            while (cap < p->len + take)
                cap *= 2;
            uint8_t *q = realloc(p->data, cap);
            if (!q) {
                if (j->io.note)
                    j->io.note(j->io.ctx, "out-of-memory", 0, 0);
                j->failed = true;
                return -1;
            }
            p->data = q;
            p->cap = cap;
        }
        memcpy(p->data + p->len, d, take);
        p->len += take;
        d += take;
        n -= take;
    }
    return 0;
}

static int start_image(job_t *j, int lines, bool with_bih)
{
    for (int i = 4 - j->planes; i < 4; i++) {
        plane_t *p = &j->p[i];
        if (jbig1_enc_init(&p->enc, j->padded, lines, 128, emit, p))
            return -1;
        p->started = true;
        p->enc.no_tp = j->m->framing == HBPL2;
        uint8_t bih[20];
        jbig1_enc_bih(&p->enc, bih);
        if (j->m->framing == LAVA || j->m->framing == OPL)
            bih[19] = 0x5c; // LRLTWO | TPDON | TPBON | DPON (foo2lava JbgOptions)
        if (with_bih && emit(p, bih, sizeof(bih)))
            return -1;
    }
    return 0;
}

static int end_image(job_t *j)
{
    int r = 0;
    for (int i = 4 - j->planes; i < 4; i++) {
        plane_t *p = &j->p[i];
        if (!p->started || jbig1_enc_finish(&p->enc, false))
            r = -1;
        jbig1_enc_free(&p->enc);
        p->started = false;
    }
    return r;
}

static void dither(plane_t *p, const uint8_t *ink, int w)
{
    memset(p->next, 0, (size_t)(w + 2) * sizeof(int16_t));
    for (int x = 0; x < w; x++) {
        int v = 255 - ink[x] + p->err[x + 1];
        v = v < 0 ? 0 : v > 255 ? 255 : v;
        const bool black = v < 128;
        const int e = black ? v : v - 255;
        p->err[x + 2] = (int16_t)(p->err[x + 2] + e * 7 / 16);
        p->next[x] = (int16_t)(p->next[x] + e * 3 / 16);
        p->next[x + 1] = (int16_t)(p->next[x + 1] + e * 5 / 16);
        p->next[x + 2] = (int16_t)(p->next[x + 2] + e / 16);
        if (black) {
            p->row[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
            p->dots++;
        }
    }
    int16_t *t = p->err;
    p->err = p->next;
    p->next = t;
}

static int put_line(job_t *j, const uint8_t *px)
{
    if (j->y % STRIP == 0 && j->m->framing == CLJ &&
        start_image(j, j->height - j->y < STRIP ? j->height - j->y : STRIP, false))
        return -1;
    if (px) {
        memset(j->ink, 0, sizeof(j->ink));
        for (int x = 0; x < j->width && x + j->left < j->src_w; x++) {
            const uint8_t *s = px + (size_t)(x + j->left) * (size_t)j->bpp;
            if (j->planes == 4) {
                int c = 255 - s[0], m = 255 - s[1], y = 255 - s[2], k = c < m ? c : m;
                k = y < k ? y : k;
                j->ink[0][x] = (uint8_t)(c - k);
                j->ink[1][x] = (uint8_t)(m - k);
                j->ink[2][x] = (uint8_t)(y - k);
                j->ink[3][x] = (uint8_t)k;
            } else {
                j->ink[3][x] = (uint8_t)(255 - (j->bpp == 1 ? s[0] : (77u * s[0] + 150u * s[1] + 29u * s[2] + 128u) >> 8));
            }
        }
    }
    for (int i = 4 - j->planes; i < 4; i++) {
        plane_t *p = &j->p[i];
        memset(p->row, 0, (size_t)j->stride);
        if (px)
            dither(p, j->ink[i], j->width);
        else
            memset(p->err, 0, (size_t)(j->width + 2) * sizeof(int16_t));
        if (jbig1_enc_row(&p->enc, p->row))
            return -1;
    }
    j->y++;
    if (j->m->framing == CLJ && (j->y % STRIP == 0 || j->y == j->height))
        return end_image(j) || clj_strip(j, (j->y - 1) % STRIP + 1) ? -1 : 0;
    return 0;
}

// ---------------------------------------------------------------- driver

static void free_job(job_t *j)
{
    for (int i = 0; i < 4; i++) {
        if (j->p[i].started)
            jbig1_enc_free(&j->p[i].enc);
        free(j->p[i].row);
        free(j->p[i].data);
        free(j->p[i].err);
        free(j->p[i].next);
    }
    free(j);
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || dpi != DPI || paper < 0 || paper > 1)
        return NULL;
    job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->m = d->model;
    j->paper = paper;
    const bool is_lava = j->m->framing == LAVA || j->m->framing == OPL;
    // foo2lava-wrapper: A4 clips 104+104 px (4752), Letter clips 96+108 px (4896) at 600 dpi.
    j->left = is_lava && paper ? 96 : j->m->left;
    j->width = is_lava ? (paper ? 4896 : 4752) : sheet_w[paper] - 2 * j->m->left;
    j->height = sheet_h[paper] - 2 * j->m->top;
    j->padded = (j->m->framing == DDST || is_lava) ? j->width : (j->width + 127) & ~127;
    j->stride = (j->padded + 7) / 8;
    for (int i = d->color ? 0 : 3; i < 4; i++) {
        plane_t *p = &j->p[i];
        p->job = j;
        p->row = malloc((size_t)j->stride);
        p->err = calloc((size_t)j->width + 2, sizeof(int16_t));
        p->next = calloc((size_t)j->width + 2, sizeof(int16_t));
        if (!p->row || !p->err || !p->next)
            goto fail;
    }
    static const char ricoh[] = UEL "@PJL\r\n@PJL SET TIMESTAMP=2026/01/01 00:00:00\r\n@PJL SET FILENAME=OnePrint\r\n"
        "@PJL SET COMPRESS=JBIG\r\n@PJL SET USERNAME=OnePrint\r\n@PJL SET COVER=OFF\r\n";
    char hdr[512];
    int r = 0;
    if (j->m->framing == DDST) {
        r = text(j, ricoh);
    } else if (j->m->framing == HBPL2) {
        uint8_t jp[64] = {[4] = 1, [7] = 1};
        snprintf(hdr, sizeof(hdr), "%s@PJL JOB NAME=PRINTER\r\n@PJL JOBATTR=\"HOST:OnePrint\"\r\n"
                 "@PJL SET JOBATTR=\"USER:OnePrint\"\r\n@PJL SET JOBATTR=\"DOCU:OnePrint\"\r\n"
                 "@PJL SET JOBATTR=\"OWNR:OnePrint\"\r\n@PJL SET DUPLEX=OFF\r\n@PJL SET IWAMANUALDUP=OFF\r\n"
                 "@PJL SET MEDIASOURCE=0\r\n@PJL SET RENDERMODE=%s\r\n@PJL SET RESOLUTION=600\r\n"
                 "@PJL SET BITSPERPIXEL=1\r\n@PJL SET COPIES=1\r\n@PJL ENTER LANGUAGE=HBPL\r\n",
                 UEL, d->color ? "COLOR" : "GRAYSCALE");
        r = text(j, hdr) || hbpl_record(j, "JP", jp);
    } else if (j->m->framing == LAVA) {
        int dup = io->sides == 1 ? 1 : io->sides == 2 ? 2 : 0;
        snprintf(hdr, sizeof(hdr),
                 "%s@PJL JOB NAME=\"OnePrint\"\n%s@PJL JOB USERNAME=\"OnePrint\"\n"
                 "%s@PJL JOB TIMESTAMP=\"01/01/2026\"\n%s@PJL JOB OSINFO=\"Linux\"\n"
                 "%s@PJL ENTER LANGUAGE=LAVAFLOW\n\033E\033&l%dS\033&l0G\033&u%dD\033&l1X\033&x1X",
                 UEL, UEL, UEL, UEL, UEL, dup, DPI);
        r = text(j, hdr);
    } else if (j->m->framing == OPL) {
        snprintf(hdr, sizeof(hdr),
                 "Event=StartOfJob;OSVersion=Linux;DrvVersion=2.0.1410.0;Resolution=%dx%d;"
                 "RasterObject.Compression=JBIG;Sides=%sSided;",
                 DPI, DPI, io->sides ? "Two" : "One");
        r = text(j, hdr);
    } else {
        uint8_t doc[36];
        size_t n = item(doc, 0, 1, 0);
        n = item(doc, n, 2, 1);     // one-sided
        n = item(doc, n, 0, 0);
        r = text(j, "JZJZ") || chunk(j, 0, 3, 0x24, doc, n, NULL, 0);
    }
    if (!r)
        return j;
fail:
    free_job(j);
    return NULL;
}

#ifndef ESP_PLATFORM
static size_t s_test_free, s_test_largest;
void gdi_jbig_test_psram(size_t free_bytes, size_t largest_block);
void gdi_jbig_test_psram(size_t free_bytes, size_t largest_block)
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

static bool color_fits(const job_t *j)
{
    // Strip-framed CLJ flushes every 100 rows; whole-page HBPL2/LAVA/OPL buffer 4 JBIG planes.
    const size_t plane_budget = j->m->framing == CLJ ? 128u * 1024u : 512u * 1024u;
    size_t missing = 0;
    for (int i = 0; i < 4; i++)
        if (j->p[i].cap < plane_budget)
            missing += plane_budget - j->p[i].cap;
    return missing <= psram_free() && plane_budget <= psram_largest();
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    job_t *j = job;
    if (j->open || j->failed || j->refused || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    if (bpp == 3 && j->p[0].row && !color_fits(j)) {
        if (j->io.note)
            j->io.note(j->io.ctx, "color-out-of-memory", 0, 0);
        j->refused = true;
        return -1;
    }
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->planes = bpp == 3 && j->p[0].row ? 4 : 1;
    j->next_y = j->y = 0;
    j->first_part = true;
    for (int i = 0; i < 4; i++) {
        j->p[i].len = 0;
        j->p[i].dots = 0;
        if (j->p[i].err)
            memset(j->p[i].err, 0, (size_t)(j->width + 2) * sizeof(int16_t));
    }
    if ((j->m->framing == DDST && ddst_page(j)) || (j->m->framing == CLJ && clj_page(j)) ||
        (j->m->framing != CLJ && start_image(j, j->height, true)))
        return -1;
    j->open = true;
    j->pages++;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    y -= j->m->top;
    return y < 0 || y >= j->height ? 0 : put_line(j, px);
}

static int page_end(void *job)
{
    job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    while (j->y < j->height)
        if (put_line(j, NULL))
            return -1;
    j->open = false;
    if (j->m->framing == CLJ)
        return clj_end_page(j);
    if (end_image(j))
        return -1;
    if (j->m->framing == HBPL2)
        return hbpl_page(j);
    if (j->m->framing == LAVA)
        return lava_page(j);
    if (j->m->framing == OPL)
        return opl_page(j);
    return ddst_part(j) || text(j, "@PJL SET DOTCOUNT=12345\r\n@PJL SET PAGESTATUS=END\r\n") ? -1 : 0;
}

static int job_end(void *job)
{
    job_t *j = job;
    // A page cut short is completed white, so that the printer does not wait for it.
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed) {
        if (j->m->framing == DDST)
            text(j, "@PJL EOJ\r\n" UEL "\r\n");
        else if (j->m->framing == HBPL2)
            text(j, UEL "@PJL EOJ\r\n");
        else if (j->m->framing == LAVA)
            text(j, "\033E" UEL);
        else if (j->m->framing == OPL)
            text(j, "Event=EndOfJob;");
        else
            chunk(j, 1, 0, 0, NULL, 0, NULL, 0);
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
    const int w = sheet_w[0], h = sheet_h[0];
    uint8_t *row = malloc((size_t)w);
    void *j = row ? job_begin(d, io, dpi, 0) : NULL;
    int r = j ? page_begin(j, w, h, 1) : -1;
    for (int y = 0; y < h && !r; y++) {
        const bool frame = y > h / 4 && y < h * 3 / 4;
        for (int x = 0; x < w && frame; x++)
            row[x] = x < w / 8 || x >= w * 7 / 8 ? 255 : (uint8_t)((x - w / 8) * 255 / (w * 3 / 4));
        r = page_line(j, y, frame ? row : NULL);
        if (io->progress && (y & 63) == 63)
            io->progress(io->ctx, y, h);
    }
    if (!r)
        r = page_end(j);
    if (j && job_end(j))
        r = -1;
    free(row);
    return r;
}

#define GDI_EX(symbol, name, title, maker, mdl, col, dup, spec, x_hmm, y_hmm)                               \
    const printer_driver_t symbol = {                                                                       \
        .id = name, .make_model = title, .usb_mfg = maker, .usb_mdl = mdl, .color = col, .duplex = dup,     \
        .resolutions = {DPI}, .nresolutions = 1, .papers = papers, .npapers = 2,                            \
        .margin_left = x_hmm, .margin_right = x_hmm, .margin_top = y_hmm, .margin_bottom = y_hmm,           \
        .model = &spec, .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line,           \
        .page_end = page_end, .job_end = job_end, .test_page = test_page,                                   \
    }
#define GDI(symbol, name, title, maker, mdl, col, spec, x_hmm, y_hmm)                                       \
    GDI_EX(symbol, name, title, maker, mdl, col, DUPLEX_NONE, spec, x_hmm, y_hmm)

GDI(ricoh_ddst_driver, "ricoh-ddst", "Ricoh SP 112 / SP 201 (DDST)", "RICOH", "SP 112", false, ddst, 423, 423);
GDI(xerox_hbpl2_driver, "xerox-hbpl2", "Fuji Xerox P205 / Phaser 3010 / Epson M1400 (HBPL2)", "FUJI XEROX",
    "DocuPrint P205 b", false, hbpl2, 305, 423);
GDI(xerox_hbpl2_color_driver, "xerox-hbpl2-color", "Fuji Xerox CM205 / WorkCentre 6015 (HBPL2)", "FUJI XEROX",
    "DocuPrint CM205 b", true, hbpl2_color, 313, 423);
GDI(hp_clj2600_driver, "hp-clj2600", "HP Color LaserJet 1600 / 2600n / CP1215", "Hewlett-Packard",
    "HP Color LaserJet 2600n", true, clj2600, 373, 356);
GDI_EX(km_lavaflow_driver, "km-lavaflow", "Konica Minolta magicolor / OKI C110 / Phaser 6115 (LAVAFLOW)",
       "KONICA MINOLTA", "mc1600W", true, DUPLEX_ROTATED, lava, 440, 423);
GDI_EX(km_opl_driver, "km-opl", "Konica Minolta magicolor 2480 MF (OPL)",
       "KONICA MINOLTA", "magicolor 2480 MF", true, DUPLEX_ROTATED, opl, 440, 423);
