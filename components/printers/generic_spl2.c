// Generic Samsung / Xerox / Dell SPL2 (QPDL v2) monochrome laser printer driver.
// Streams @PJL ENTER LANGUAGE = QPDL + 128-row column-major bands compressed with algo 0x11.
#include "printer_driver.h"
#include "jbig1_enc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BAND_H 128
#define MARGIN_HMM 423
#define UEL "\033%-12345X"

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
// QPDL paperType: 2 = A4, 0 = Letter; 300 dpi grid dimensions for the QPDL page header.
static const uint8_t qpdl_paper_code[] = {2, 0};
static const uint16_t qpdl_w300[] = {2480, 2550};
static const uint16_t qpdl_h300[] = {3508, 3300};

// SpliX ML-1915 PPD: A4 595x842 pt, Letter 612x792 pt, 12.5 pt borders.
// Page header uses ceil(pt * 300/72); bands align the full 600 dpi width to bytes.
static const uint16_t ml1915_h300[] = {3509, 3300};
static const uint16_t ml1915_w600[] = {4959, 5100}; // before byte alignment
static const uint16_t ml1915_h600[] = {7017, 6600};
enum { ML1915_MARGIN_HMM = 441, ML1915_LEFT = 112, ML1915_TOP = 105 };
// B1163-dellPJL 0.4.9 uses a narrower raster than the physical page.
// Keep the original origin and send every band, including white bands.
static const uint16_t dell_h300[] = {3507, 3300};
static const uint16_t dell_w600[] = {4864, 5000};
static const uint16_t dell_h600[] = {7014, 6600};
extern const printer_driver_t samsung_ml1915_driver, samsung_ml191x_252x_driver, dell_b1163_driver,
    xerox_phaser_3140_driver, hp_laser_mfp_1136_driver;

// SpliX hp.drv.in special-bandwidth QPDL v3 group: 1200 dpi, 12.5 pt margins
// and the 2020-series band-width table (A4 1216 bytes, Letter 1248 bytes).
enum { HP1136_LEFT = 216, HP1136_TOP = 209 };
static const uint16_t hp1136_band_w1200[] = {1216 * 8, 1248 * 8};

typedef struct {
    printer_io_t io;
    int dpi, paper, width, height, row_bytes, band_nr, band_y, pages;
    int src_w, src_h, bpp, next_y;
    bool open, failed, ml1915, dell, hp1136, band_has_ink;
    size_t band_bytes, out_cap;
    uint8_t *col_buf;
    uint8_t *out_buf;
    int16_t *err_cur, *err_nxt;
} spl2_job_t;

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

static int raw_write(spl2_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static void build_dist_table(uint16_t dist[64])
{
    static const uint16_t base[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 24, 32, 48, 64};
    size_t n = 0;
    for (size_t i = 0; i < sizeof(base) / sizeof(base[0]) && n < 64; i++)
        dist[n++] = base[i];
    for (int k = 1; k <= 8 && n < 64; k++) {
        for (int delta = -2; delta <= 2 && n < 64; delta++) {
            uint16_t cand = (uint16_t)(k * BAND_H + delta);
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

// QPDL algorithm 0x11 band compressor (matches SpliX decompress0x11 wire layout).
static size_t encode_algo0x11(const uint8_t *in, size_t len, uint8_t *out)
{
    uint16_t dist[64];
    build_dist_table(dist);

    size_t k = 0;
    put_le32(out + k, 1); // lastOccur = 1 (we guard dist[i] <= w during search)
    k += 4;
    for (int i = 0; i < 64; i++) {
        // SpliX decompressor computes occurTable[i] = ~(uint16_t)stored, wanting -(dist + 1).
        int16_t off = (int16_t)(-(int)dist[i] - 1);
        uint16_t enc = (uint16_t)(~(uint16_t)off);
        put_le16(out + k, enc);
        k += 2;
    }
    out[k++] = in[0];

    size_t lit_cnt = 0;
    size_t lit_hdr = 0;
    for (size_t w = 1; w < len;) {
        size_t max_m = len - w;
        if (max_m > 514)
            max_m = 514;
        size_t best_len = 0;
        size_t best_idx = 0;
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
            size_t adj = best_len - 3; // 0..511
            out[k++] = (uint8_t)(0x80u | (adj & 0x7Fu));
            out[k++] = (uint8_t)(((adj >> 7) << 6) | (best_idx & 0x3Fu));
            w += best_len;
        } else {
            if (lit_cnt == 0) {
                lit_hdr = k++;
            }
            out[k++] = in[w++];
            lit_cnt++;
            if (lit_cnt == 128) {
                out[lit_hdr] = 0x7Fu;
                lit_cnt = 0;
            }
        }
    }
    if (lit_cnt)
        out[lit_hdr] = (uint8_t)(lit_cnt - 1);
    return k;
}

static int flush_band(spl2_job_t *j)
{
    if (j->band_nr >= 256)
        return -1;
    // SpliX emits only non-white bands, with their original sequence index.
    if ((j->ml1915 || j->hp1136) && !j->band_has_ink) {
        j->band_nr++;
        j->band_y = 0;
        return 0;
    }
    size_t comp_len = encode_algo0x11(j->col_buf, j->band_bytes, j->out_buf);
    uint32_t checksum = 0xEFu + 0xCDu + 0xABu + 0x09u;
    for (size_t i = 0; i < comp_len; i++)
        checksum += j->out_buf[i];

    uint8_t hdr[11];
    hdr[0] = 0x0C;
    hdr[1] = (uint8_t)j->band_nr;
    put_be16(hdr + 2, (uint16_t)j->width);
    put_be16(hdr + 4, BAND_H);
    hdr[6] = 0x11;
    put_be32(hdr + 7, (uint32_t)(4u + comp_len + 4u));

    static const uint8_t sig[4] = {0xEF, 0xCD, 0xAB, 0x09};
    uint8_t cksum[4];
    put_be32(cksum, checksum);

    if (raw_write(j, hdr, sizeof(hdr)) || raw_write(j, sig, sizeof(sig)) ||
        raw_write(j, j->out_buf, comp_len) || raw_write(j, cksum, sizeof(cksum)))
        return -1;

    j->band_nr++;
    j->band_y = 0;
    j->band_has_ink = false;
    memset(j->col_buf, 0xff, j->band_bytes);
    return 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    spl2_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->ml1915 = d == &samsung_ml1915_driver || d == &samsung_ml191x_252x_driver ||
                d == &xerox_phaser_3140_driver;
    j->dell = d == &dell_b1163_driver;
    j->hp1136 = d == &hp_laser_mfp_1136_driver;
    if (j->dell) {
        j->width = dell_w600[paper];
        j->height = dell_h600[paper];
    } else if (j->hp1136) {
        j->width = hp1136_band_w1200[paper];
        j->height = dots(d->papers[paper].height, dpi);
    } else {
        j->width = j->ml1915 ? (ml1915_w600[paper] + 7) & ~7 : (dots(d->papers[paper].width, dpi) + 31) & ~31;
        j->height = j->ml1915 ? ml1915_h600[paper] : dots(d->papers[paper].height, dpi);
    }
    j->row_bytes = j->width / 8;
    j->band_bytes = (size_t)j->row_bytes * BAND_H;
    j->out_cap = 4u + 128u + 1u + j->band_bytes + j->band_bytes / 128u + 32u;

    j->col_buf = malloc(j->band_bytes);
    j->out_buf = malloc(j->out_cap);
    j->err_cur = calloc((size_t)(j->width + 2), sizeof(int16_t));
    j->err_nxt = calloc((size_t)(j->width + 2), sizeof(int16_t));
    if (!j->col_buf || !j->out_buf || !j->err_cur || !j->err_nxt) {
        free(j->col_buf);
        free(j->out_buf);
        free(j->err_cur);
        free(j->err_nxt);
        free(j);
        return NULL;
    }

    static const char pjl[] =
        UEL "@PJL DEFAULT SERVICEDATE=20260101\n"
            "@PJL SET USERNAME=\"AirPrint\"\n"
            "@PJL SET JOBNAME=\"AirPrint\"\n"
            "@PJL SET JAMRECOVERY=OFF\n"
            "@PJL SET DUPLEX=OFF\n"
            "@PJL SET BINDING=LONGEDGE\n"
            "@PJL SET PAPERTYPE=OFF\n"
            "@PJL SET DENSITY=3\n"
            "@PJL SET RET=MEDIUM\n"
            "@PJL ENTER LANGUAGE = QPDL\n";
    static const char pjl_ml1915[] =
        UEL "@PJL SET USERNAME=\"OnePrint\"\n"
            "@PJL SET JOBNAME=\"OnePrint\"\n"
            "@PJL SET JAMRECOVERY=OFF\n"
            "@PJL SET DUPLEX=OFF\n"
            "@PJL SET PAPERTYPE=OFF\n"
            "@PJL SET ALTITUDE=LOW\n"
            "@PJL SET DENSITY=3\n"
            "@PJL SET RET=NORMAL\n"
            "@PJL ENTER LANGUAGE = QPDL\n";
    // Dell's job settings and CRLF framing are distinct from Samsung's.
    static const char pjl_dell[] =
        UEL "@PJL SET COPIES=1\r\n"
            "@PJL SET COLORMODE=MONO\r\n"
            "@PJL SET RESOLUTION=600\r\n"
            "@PJL SET IMAGEQUALITY=0\r\n"
            "@PJL SET DUPLEX=OFF\r\n"
            "@PJL SET PAPERTYPE=OFF\r\n"
            "@PJL SET BANNERSHEET=OFF\r\n"
            "@PJL SET TIMESTAMP=OFF\r\n"
            "@PJL SET ECONOMODE=OFF\r\n"
            "@PJL SET ALTITUDE=NORMAL\r\n"
            "@PJL SET DENSITY=3\r\n"
            "@PJL SET XIGNOREFF=OFF\r\n"
            "@PJL SET ECOPRINTING=PRINTERDEFAULT\r\n"
            "@PJL ENTER LANGUAGE = QPDL\r\n";
    const char *header = j->dell ? pjl_dell : (j->ml1915 || j->hp1136) ? pjl_ml1915 : pjl;
    if (raw_write(j, header, strlen(header))) {
        free(j->col_buf);
        free(j->out_buf);
        free(j->err_cur);
        free(j->err_nxt);
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    spl2_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    uint8_t phdr[17] = {0};
    phdr[0] = 0x00;
    phdr[1] = (uint8_t)(j->dpi / 100);
    put_be16(phdr + 2, 1);
    phdr[4] = qpdl_paper_code[j->paper];
    put_be16(phdr + 5, qpdl_w300[j->paper]);
    const bool v3 = j->ml1915 || j->hp1136 || j->dell;
    put_be16(phdr + 7, (j->dell ? dell_h300 : v3 ? ml1915_h300 : qpdl_h300)[j->paper]);
    phdr[9] = 1;  // Auto paper source
    phdr[11] = j->dell ? 0 : 1; // Dell sets DUPLEX=OFF in PJL.
    phdr[14] = v3 ? 3 : 2;
    phdr[15] = v3 ? 1 : 0;
    phdr[16] = (uint8_t)(j->dpi / 100);
    if (raw_write(j, phdr, sizeof(phdr)))
        return -1;

    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    if (j->hp1136)
        j->height = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->band_nr = 0;
    j->band_y = 0;
    j->band_has_ink = false;
    memset(j->col_buf, 0xff, j->band_bytes);
    memset(j->err_cur, 0, (size_t)(j->width + 2) * sizeof(int16_t));
    memset(j->err_nxt, 0, (size_t)(j->width + 2) * sizeof(int16_t));
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    spl2_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    // IPP supplies full-sheet pixels. SpliX's 0x11 band starts at the
    // hardware origin (byte-aligned left crop and rounded top crop).
    const int left = j->ml1915 ? ML1915_LEFT : (j->hp1136 ? HP1136_LEFT : 0);
    const int top = j->ml1915 ? ML1915_TOP : (j->hp1136 ? HP1136_TOP : 0);
    if (j->hp1136) {
        if (y < top || y >= j->height)
            return 0;
    } else if (y < top || y >= j->height - top)
        return 0;

    if (px && j->src_w > left) {
        int max_x = j->hp1136 ? j->width + left : (j->ml1915 ? ml1915_w600[j->paper] - left : j->width);
        int limit = (j->src_w < max_x ? j->src_w : max_x) - left;
        memset(j->err_nxt, 0, (size_t)(j->width + 2) * sizeof(int16_t));
        uint8_t acc = 0;
        for (int x = 0; x < j->width; x++) {
            int lum = 255;
            if (x < limit) {
                const uint8_t *p = px + (size_t)(x + left) * (size_t)j->bpp;
                lum = j->bpp == 1 ? p[0] : (int)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
            }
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
            if (black && (!j->ml1915 || x < limit)) {
                acc |= (uint8_t)(0x80u >> (x & 7));
                if (j->ml1915 || j->hp1136)
                    j->band_has_ink = true;
            }
            if ((x & 7) == 7) {
                // QPDL column-major inverted byte polarity: 0xff = white, 0x00 = black.
                j->col_buf[(size_t)(x >> 3) * BAND_H + (size_t)j->band_y] = (uint8_t)(~acc);
                acc = 0;
            }
        }
        int16_t *tmp = j->err_cur;
        j->err_cur = j->err_nxt;
        j->err_nxt = tmp;
    } else {
        memset(j->err_cur, 0, (size_t)(j->width + 2) * sizeof(int16_t));
        for (int col = 0; col < j->row_bytes; col++)
            j->col_buf[(size_t)col * BAND_H + (size_t)j->band_y] = 0xff;
    }

    if (++j->band_y == BAND_H)
        return flush_band(j);
    return 0;
}

static int page_end(void *job)
{
    spl2_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    if (j->band_y > 0 || j->band_nr == 0) {
        if (flush_band(j))
            return -1;
    }
    static const uint8_t pfooter[3] = {0x01, 0x00, 0x01};
    j->open = false;
    j->pages++;
    return raw_write(j, pfooter, sizeof(pfooter));
}

static int job_end(void *job)
{
    spl2_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed && j->pages) {
        static const char trailer[] = "\x09" UEL;
        if (raw_write(j, trailer, sizeof(trailer) - 1) || (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    free(j->col_buf);
    free(j->out_buf);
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

const printer_driver_t samsung_ml1915_driver = {
    .id = "samsung-ml1915",
    .make_model = "Samsung ML-1915",
    .usb_mfg = "Samsung",
    .usb_mdl = "ML-1915",
    .color = false,
    .scanner = false,
    .resolutions = {600},
    .nresolutions = 1,
    .papers = papers,
    .npapers = 2,
    .margin_left = ML1915_MARGIN_HMM,
    .margin_right = ML1915_MARGIN_HMM,
    .margin_top = ML1915_MARGIN_HMM,
    .margin_bottom = ML1915_MARGIN_HMM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};

// Shared-family candidate: use the ML-1915 transport and origin until
// physical family-model margin differences can be validated.
const printer_driver_t samsung_ml191x_252x_driver = {
    .id = "samsung-ml191x-252x",
    .make_model = "Samsung ML-191x / ML-252x (QPDL v3)",
    .usb_mfg = "Samsung",
    .usb_mdl = "ML-191x 252x",
    .color = false,
    .scanner = false,
    .resolutions = {600},
    .nresolutions = 1,
    .papers = papers,
    .npapers = 2,
    .margin_left = ML1915_MARGIN_HMM,
    .margin_right = ML1915_MARGIN_HMM,
    .margin_top = ML1915_MARGIN_HMM,
    .margin_bottom = ML1915_MARGIN_HMM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};

// Dell B1160 / B1163 / B1165 share the 0x11 encoder with Samsung but use
// Dell PJL and page geometry. B1163 was observed as 413c:523e with
// MDL "B1163 Mono MFP"; B1163w and B1165nfw use 413c:523d / 413c:523c.
const printer_driver_t dell_b1163_driver = {
    .id = "dell-b1163",
    .make_model = "Dell B1160 / B1163 / B1165 (SPL, QPDL v3)",
    .usb_mfg = "Dell",
    .usb_mdl = "B1163 Mono MFP",
    .usb_vid = 0x413c,  // Dell, observed from the cloud report (413c:523e)
    .usb_pid = 0x523e,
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
// Xerox Phaser 3140 / 3155: Samsung QPDL v3 rebadges (SpliX xerox.drv.in).
// No USB pair is pinned until a real device reports one; the model name
// selects this profile.
const printer_driver_t xerox_phaser_3140_driver = {
    .id = "xerox-phaser-3140",
    .make_model = "Xerox Phaser 3140 / 3155 (SPL, QPDL v3)",
    .usb_mfg = "Xerox",
    .usb_mdl = "Phaser 3140",
    .color = false,
    .scanner = false,
    .resolutions = {600},
    .nresolutions = 1,
    .papers = papers,
    .npapers = 2,
    .margin_left = ML1915_MARGIN_HMM,
    .margin_right = ML1915_MARGIN_HMM,
    .margin_top = ML1915_MARGIN_HMM,
    .margin_bottom = ML1915_MARGIN_HMM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
// HP Laser MFP 1136-1139 / 1188, HP Laser 10x/13x/1003-1008 and
// LaserJet MFP M433/M436 share the newer SpliX QPDL v3 special-bandwidth
// group. This profile is pinned to the observed 03f0:079e model name.
const printer_driver_t hp_laser_mfp_1136_driver = {
    .id = "hp-laser-mfp-1136-1188",
    .make_model = "HP Laser MFP 1136-1139 / 1188 (QPDL v3)",
    .usb_mfg = "HP",
    .usb_mdl = "HP Laser MFP 1136-1139 1188",
    .usb_vid = 0x03f0,
    .usb_pid = 0x079e,
    .color = false,
    .scanner = false,
    .resolutions = {1200},
    .nresolutions = 1,
    .papers = papers,
    .npapers = 2,
    .margin_left = ML1915_MARGIN_HMM,
    .margin_right = ML1915_MARGIN_HMM,
    .margin_top = ML1915_MARGIN_HMM,
    .margin_bottom = ML1915_MARGIN_HMM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
const printer_driver_t generic_spl2_driver = {
    .id = "generic-spl2",
    .make_model = "Generic SPL2 / QPDL Laser",
    .usb_mfg = "Samsung",
    .usb_mdl = "Generic SPL2 Laser",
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

// ---------------------------------------------------------------------------
// Model-table QPDL profiles ported from the reference print bridge
// (samsung_qpdl1, samsung_qpdl3, samsung_qpdl5, samsung_m2020,
// samsung_scx4000). They use their own encoder helpers so the ML-1915 / HP
// 1136 path above stays byte-for-byte unchanged.
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t version, planes;    // header bytes 14 and 15
    uint8_t comp;               // band encoding: 0x11, 0x0D (with 0x0E for dense bands), 0x15
    uint8_t left, top;          // unprintable dots at 600 dpi; left is a whole byte
    uint16_t bytes[2];          // bytes per band row at 600 dpi: A4, Letter
} qpdl_model_t;

static const qpdl_model_t qpdl_m_v1 = {1, 0, 0x11, 96, 125, {620, 620}};
static const qpdl_model_t qpdl_m_v3 = {3, 1, 0x11, 96, 125, {620, 638}};
static const qpdl_model_t qpdl_m_v3_2020 = {3, 1, 0x11, 112, 105, {608, 640}};    // M2020 generation
static const qpdl_model_t qpdl_m_scx4000 = {1, 1, 0x0d, 96, 125, {620, 620}};
static const qpdl_model_t qpdl_m_v5 = {5, 1, 0x15, 96, 125, {608, 640}};

// Page header geometry counts 300ths of an inch.
static const uint16_t qpdl_ph_w300[] = {2480, 2550};
static const uint16_t qpdl_ph_h300[] = {3509, 3300};

typedef struct {
    printer_io_t io;
    const qpdl_model_t *model;
    int left, top;
    int band_h;
    int dpi, paper, width, height, row_bytes, band_nr, band_y, pages;
    int src_w, src_h, bpp, next_y;
    bool open, failed, band_has_ink;
    bool bih_sent;
    size_t band_bytes, out_cap, jbig_len;
    uint8_t *col_buf;
    uint8_t *out_buf;
    int16_t *err_cur, *err_nxt;
    jbig1_enc_t jbig;
} qpdl_job_t;

static int qpdl_raw_write(qpdl_job_t *j, const void *data, size_t len)
{
    if (!j->failed && len && j->io.write(j->io.ctx, data, len) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static void qpdl_build_dist_table(uint16_t dist[64], int band_h)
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

// QPDL algorithm 0x11 band compressor (matches SpliX decompress0x11 wire layout).
static size_t qpdl_encode_algo0x11(const uint8_t *in, size_t len, uint8_t *out, int band_h)
{
    uint16_t dist[64];
    qpdl_build_dist_table(dist, band_h);

    size_t k = 0;
    put_le32(out + k, 1); // lastOccur = 1 (we guard dist[i] <= w during search)
    k += 4;
    for (int i = 0; i < 64; i++) {
        // SpliX decompressor computes occurTable[i] = ~(uint16_t)stored, wanting -(dist + 1).
        int16_t off = (int16_t)(-(int)dist[i] - 1);
        uint16_t enc = (uint16_t)(~(uint16_t)off);
        put_le16(out + k, enc);
        k += 2;
    }
    out[k++] = in[0];

    size_t lit_cnt = 0;
    size_t lit_hdr = 0;
    for (size_t w = 1; w < len;) {
        size_t max_m = len - w;
        if (max_m > 514)
            max_m = 514;
        size_t best_len = 0;
        size_t best_idx = 0;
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
            size_t adj = best_len - 3; // 0..511
            out[k++] = (uint8_t)(0x80u | (adj & 0x7Fu));
            out[k++] = (uint8_t)(((adj >> 7) << 6) | (best_idx & 0x3Fu));
            w += best_len;
        } else {
            if (lit_cnt == 0) {
                lit_hdr = k++;
            }
            out[k++] = in[w++];
            lit_cnt++;
            if (lit_cnt == 128) {
                out[lit_hdr] = 0x7Fu;
                lit_cnt = 0;
            }
        }
    }
    if (lit_cnt)
        out[lit_hdr] = (uint8_t)(lit_cnt - 1);
    return k;
}

// 0x0D: runs of black dots, each as a step from the start of the run before it.
// A line has room for a limited number of steps; false when the band needs 0x0E.
static bool qpdl_encode_runs(const qpdl_job_t *j, uint8_t *out, size_t *size)
{
    const int wrap = j->band_h == 64 ? 0x09a0 : 0x1360, line_max = j->band_h == 64 ? 250 : 122;
    int px = 0, py = 0;     // start of the last run
    size_t k = 0;
    for (int y = 0; y < j->band_h; y++) {
        const uint8_t *row = j->col_buf + (size_t)y * (size_t)j->row_bytes;
        const size_t line = k;
        for (int x = 0; x < j->width;) {
            if (!(x & 7) && !row[x >> 3]) {
                x += 8;
                continue;
            }
            if (!(row[x >> 3] & 0x80 >> (x & 7))) {
                x++;
                continue;
            }
            int run = 0;
            while (x + run < j->width && row[(x + run) >> 3] & 0x80 >> ((x + run) & 7))
                run++;
            int dx = x - px, dy = y - py;
            if (dx >= -128 && dx <= 127 && run <= 63 && dy <= 1) {
                out[k++] = (uint8_t)(dy << 6 | run);
                out[k++] = (uint8_t)dx;
            } else if (dx >= -8192 && dx <= 8191 && run <= 4095 && dy <= 3) {
                out[k++] = (uint8_t)(0x80 | (dx >> 8 & 0x3f));
                out[k++] = (uint8_t)dx;
                out[k++] = (uint8_t)(0x80 | dy << 4 | run >> 8);
                out[k++] = (uint8_t)run;
            } else {
                int step = dy * wrap + dx;
                out[k++] = 0xc0;
                out[k++] = (uint8_t)(step >> 16);
                out[k++] = (uint8_t)(step >> 8);
                out[k++] = (uint8_t)step;
                out[k++] = (uint8_t)(0xc0 | run >> 8);
                out[k++] = (uint8_t)run;
            }
            if (k - line > (size_t)line_max)
                return false;
            px = x;
            py = y;
            x += run;
        }
    }
    do
        out[k++] = 0;
    while (k & 3);
    *size = k;
    return true;
}

// 0x0E: bytes with 1 = white, each line packed into repeats and literals.
static size_t qpdl_encode_bytes(const qpdl_job_t *j, uint8_t *out)
{
    size_t k = 0;
    for (int y = 0; y < j->band_h; y++) {
        const uint8_t *row = j->col_buf + (size_t)y * (size_t)j->row_bytes;
        for (int x = 0; x < j->row_bytes;) {
            int run = 1;
            while (x + run < j->row_bytes && row[x + run] == row[x])
                run++;
            if (run > 65) {
                unsigned c = 0x10001u - (unsigned)run;
                out[k++] = (uint8_t)(c >> 8);
                out[k++] = (uint8_t)c;
                out[k++] = (uint8_t)~row[x];
                x += run;
            } else if (run >= 3) {
                out[k++] = (uint8_t)(0x7f & (1 - run));
                out[k++] = (uint8_t)~row[x];
                x += run;
            } else {
                int n = run;
                while (x + n < j->row_bytes &&
                       !(x + n + 2 < j->row_bytes && row[x + n] == row[x + n + 1] && row[x + n] == row[x + n + 2]))
                    n++;
                out[k++] = (uint8_t)(0x80 | (n - 1) >> 8);
                out[k++] = (uint8_t)(n - 1);
                while (n--)
                    out[k++] = (uint8_t)~row[x++];
            }
        }
    }
    while (k & 3)
        out[k++] = 0;
    return k;
}

static int qpdl_take_jbig(void *ctx, const uint8_t *data, size_t len)
{
    qpdl_job_t *j = ctx;
    if (len > j->out_cap - j->jbig_len)
        return -1;
    memcpy(j->out_buf + j->jbig_len, data, len);
    j->jbig_len += len;
    return 0;
}

// Encodings that keep rows as rows. The colour byte exists only with 0x15.
static int qpdl_send_row_band(qpdl_job_t *j)
{
    uint8_t hdr[12] = {0x0c, (uint8_t)j->band_nr};
    uint8_t comp = j->model->comp;
    size_t n = 0, h = 6;
    if (comp == 0x15) {
        jbig1_enc_t *e = &j->jbig;
        j->jbig_len = 0;
        if (jbig1_enc_init(e, j->width, j->band_h, (uint32_t)j->band_h, qpdl_take_jbig, j))
            return -1;
        e->no_tp = true;
        if (!j->bih_sent) {
            uint8_t aux[40] = {0x13, 0, 0, 0, 0x23, 0x15};
            aux[15] = 0x14;
            jbig1_enc_bih(e, aux + 16);
            uint32_t sum = 0;
            for (int i = 0; i < 20; i++)
                sum += aux[16 + i];
            put_be32(aux + 36, sum);
            if (qpdl_raw_write(j, aux, sizeof(aux))) {
                jbig1_enc_free(e);
                return -1;
            }
            j->bih_sent = true;
        }
        int r = 0;
        for (int y = 0; y < j->band_h && !r; y++)
            r = jbig1_enc_row(e, j->col_buf + (size_t)y * (size_t)j->row_bytes);
        r = r || jbig1_enc_finish(e, false);
        jbig1_enc_free(e);
        if (r)
            return -1;
        n = j->jbig_len;
        put_be16(hdr + 2, (uint16_t)j->row_bytes);
        hdr[h++] = 4;
    } else {
        put_be16(hdr + 2, (uint16_t)j->width);
        if (!qpdl_encode_runs(j, j->out_buf, &n)) {
            comp = 0x0e;
            n = qpdl_encode_bytes(j, j->out_buf);
        }
    }
    put_be16(hdr + 4, (uint16_t)j->band_h);
    hdr[h++] = comp;
    put_be32(hdr + h, (uint32_t)n + 4u);
    uint32_t sum = 0;
    for (size_t i = 0; i < n; i++)
        sum += j->out_buf[i];
    uint8_t tail[4];
    put_be32(tail, sum);
    return qpdl_raw_write(j, hdr, h + 4) || qpdl_raw_write(j, j->out_buf, n) || qpdl_raw_write(j, tail, sizeof(tail)) ? -1 : 0;
}

static int qpdl_flush_band(qpdl_job_t *j)
{
    if (j->band_nr >= 256)
        return -1;
    // SpliX emits only non-white bands, with their original sequence index.
    if (!j->band_has_ink) {
        j->band_nr++;
        j->band_y = 0;
        return 0;
    }
    if (j->model->comp != 0x11) {
        if (qpdl_send_row_band(j))
            return -1;
        j->band_nr++;
        j->band_y = 0;
        j->band_has_ink = false;
        memset(j->col_buf, 0, j->band_bytes);
        return 0;
    }
    size_t comp_len = qpdl_encode_algo0x11(j->col_buf, j->band_bytes, j->out_buf, j->band_h);
    uint32_t checksum = 0xEFu + 0xCDu + 0xABu + 0x09u;
    for (size_t i = 0; i < comp_len; i++)
        checksum += j->out_buf[i];

    uint8_t hdr[11];
    hdr[0] = 0x0C;
    hdr[1] = (uint8_t)j->band_nr;
    put_be16(hdr + 2, (uint16_t)j->width);
    put_be16(hdr + 4, (uint16_t)j->band_h);
    hdr[6] = 0x11;
    put_be32(hdr + 7, (uint32_t)(4u + comp_len + 4u));

    static const uint8_t sig[4] = {0xEF, 0xCD, 0xAB, 0x09};
    uint8_t cksum[4];
    put_be32(cksum, checksum);

    if (qpdl_raw_write(j, hdr, sizeof(hdr)) || qpdl_raw_write(j, sig, sizeof(sig)) ||
        qpdl_raw_write(j, j->out_buf, comp_len) || qpdl_raw_write(j, cksum, sizeof(cksum)))
        return -1;

    j->band_nr++;
    j->band_y = 0;
    j->band_has_ink = false;
    memset(j->col_buf, 0xff, j->band_bytes);
    return 0;
}

static void *qpdl_job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    qpdl_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->model = d->model;
    j->band_h = BAND_H * dpi / 600;
    j->left = j->model->left * dpi / 600;
    j->top = (j->model->top * dpi + 599) / 600;
    j->row_bytes = j->model->bytes[paper] * dpi / 600;
    j->width = j->row_bytes * 8;
    j->height = dots(d->papers[paper].height, dpi);
    j->band_bytes = (size_t)j->row_bytes * (size_t)j->band_h;
    j->out_cap = 4u + 128u + 1u + j->band_bytes + j->band_bytes / 128u + 32u;
    if (j->model->comp != 0x11)
        j->out_cap = 2 * j->band_bytes + 1024;  // noise makes JBIG grow

    j->col_buf = malloc(j->band_bytes);
    j->out_buf = malloc(j->out_cap);
    j->err_cur = calloc((size_t)(j->width + 2), sizeof(int16_t));
    j->err_nxt = calloc((size_t)(j->width + 2), sizeof(int16_t));
    if (!j->col_buf || !j->out_buf || !j->err_cur || !j->err_nxt) {
        free(j->col_buf);
        free(j->out_buf);
        free(j->err_cur);
        free(j->err_nxt);
        free(j);
        return NULL;
    }

    // No @PJL DEFAULT here: that would change the settings of the printer.
    // Duplex framing matches SpliX 2.0.2 Printer::sendPJLHeader(); simplex stays byte-identical.
    const char *dup_pjl = j->io.sides == 1 ? "@PJL SET DUPLEX=ON\n@PJL SET BINDING=LONGEDGE\n"
                        : j->io.sides == 2 ? "@PJL SET DUPLEX=ON\n@PJL SET BINDING=SHORTEDGE\n"
                                           : "@PJL SET DUPLEX=OFF\n";
    char pjl[320];
    int pjl_len = snprintf(pjl, sizeof(pjl),
        "%s@PJL SET USERNAME=\"OnePrint\"\n"
            "@PJL SET JOBNAME=\"OnePrint\"\n"
            "@PJL SET JAMRECOVERY=OFF\n"
            "%s"
            "@PJL SET PAPERTYPE=OFF\n"
            "@PJL SET ALTITUDE=LOW\n"
            "@PJL SET DENSITY=3\n"
            "@PJL SET RET=NORMAL\n"
            "@PJL ENTER LANGUAGE = QPDL\n", UEL, dup_pjl);
    static const char pjl_v5[] =
        UEL "@PJL COMMENT USERNAME=\"Username: OnePrint\"\n"
            "@PJL COMMENT DOCNAME=\"OnePrint\"\n"
            "@PJL JOB NAME=\"OnePrint\"\n"
            "@PJL SET USERNAME=\"OnePrint\"\n"
            "@PJL SET JOBNAME=\"OnePrint\"\n"
            "@PJL SET MULTIBINMODE=PRINTERDEFAULT\n"
            "@PJL SET JAMRECOVERY=OFF\n"
            "@PJL SET RESOLUTION=600\n"
            "@PJL SET IMAGEQUALITY=0\n"
            "@PJL SET RGBCOLOR=STANDARD\n"
            "@PJL SET DUPLEX=OFF\n"
            "@PJL SET PAPERTYPE=OFF\n"
            "@PJL SET ALTITUDE=LOW\n"
            "@PJL SET DENSITY=3\n"
            "@PJL SET RET=NORMAL\n"
            "@PJL SET BANNERSHEET=OFF\n"
            "@PJL SET TIMESTAMP=OFF\n"
            "@PJL ENTER LANGUAGE = QPDL\n";
    if (pjl_len < 0 || (size_t)pjl_len >= sizeof(pjl) ||
        (j->model->comp == 0x15 ? qpdl_raw_write(j, pjl_v5, sizeof(pjl_v5) - 1) : qpdl_raw_write(j, pjl, (size_t)pjl_len))) {
        free(j->col_buf);
        free(j->out_buf);
        free(j->err_cur);
        free(j->err_nxt);
        free(j);
        return NULL;
    }
    return j;
}

static int qpdl_page_begin(void *job, int src_w, int src_h, int bpp)
{
    qpdl_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    uint8_t phdr[17] = {0};
    phdr[0] = 0x00;
    phdr[1] = (uint8_t)(j->dpi / 100);
    put_be16(phdr + 2, 1);
    phdr[4] = qpdl_paper_code[j->paper];
    put_be16(phdr + 5, qpdl_ph_w300[j->paper]);
    put_be16(phdr + 7, qpdl_ph_h300[j->paper]);
    phdr[9] = 1;  // Auto paper source
    // SpliX 2.0.2 renderPage(): 1-based pageNr % 2 sets tumble on front faces.
    phdr[11] = j->io.sides ? (j->io.sides == 1 ? 1 : 0) : (j->model->comp != 0x15);
    phdr[12] = j->io.sides ? (uint8_t)(!(j->pages & 1)) : 0;
    phdr[13] = j->model->comp == 0x0d ? 2 : 0;
    phdr[14] = j->model->version;
    phdr[15] = j->model->planes;
    phdr[16] = (uint8_t)(j->dpi / 100);
    if (qpdl_raw_write(j, phdr, sizeof(phdr)))
        return -1;

    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = 0;
    j->band_nr = 0;
    j->band_y = 0;
    j->band_has_ink = j->bih_sent = false;
    memset(j->col_buf, j->model->comp == 0x11 ? 0xff : 0, j->band_bytes);
    memset(j->err_cur, 0, (size_t)(j->width + 2) * sizeof(int16_t));
    memset(j->err_nxt, 0, (size_t)(j->width + 2) * sizeof(int16_t));
    return 0;
}

static int qpdl_page_line(void *job, int y, const uint8_t *px)
{
    qpdl_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y < j->top || y >= j->height - j->top)
        return 0;
    const int left = j->left;

    if (px && j->src_w > left) {
        // Both margins are cut off; what is left may be wider than the band.
        int limit = dots(papers[j->paper].width, j->dpi) - left;
        limit = (j->src_w < limit ? j->src_w : limit) - left;
        memset(j->err_nxt, 0, (size_t)(j->width + 2) * sizeof(int16_t));
        uint8_t acc = 0;
        for (int x = 0; x < j->width; x++) {
            int lum = 255;
            if (x < limit) {
                const uint8_t *p = px + (size_t)(x + left) * (size_t)j->bpp;
                lum = j->bpp == 1 ? p[0] : (int)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
            }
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
            if (black && x < limit) {
                acc |= (uint8_t)(0x80u >> (x & 7));
                j->band_has_ink = true;
            }
            if ((x & 7) == 7) {
                // QPDL column-major inverted byte polarity: 0xff = white, 0x00 = black.
                if (j->model->comp == 0x11)
                    j->col_buf[(size_t)(x >> 3) * j->band_h + (size_t)j->band_y] = (uint8_t)(~acc);
                else
                    j->col_buf[(size_t)j->band_y * (size_t)j->row_bytes + (size_t)(x >> 3)] = acc;
                acc = 0;
            }
        }
        int16_t *tmp = j->err_cur;
        j->err_cur = j->err_nxt;
        j->err_nxt = tmp;
    } else {
        memset(j->err_cur, 0, (size_t)(j->width + 2) * sizeof(int16_t));
        for (int col = 0; col < j->row_bytes && j->model->comp == 0x11; col++)
            j->col_buf[(size_t)col * j->band_h + (size_t)j->band_y] = 0xff;
    }

    if (++j->band_y == j->band_h)
        return qpdl_flush_band(j);
    return 0;
}

static int qpdl_page_end(void *job)
{
    qpdl_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    if (j->band_y > 0 && qpdl_flush_band(j))
        return -1;
    static const uint8_t pfooter[3] = {0x01, 0x00, 0x01};
    j->open = false;
    j->pages++;
    return qpdl_raw_write(j, pfooter, sizeof(pfooter));
}

static int qpdl_job_end(void *job)
{
    qpdl_job_t *j = job;
    if (j->open && qpdl_page_end(j))
        j->failed = true;
    if (!j->failed && j->pages) {
        static const char trailer[] = "\x09" UEL;
        if (qpdl_raw_write(j, trailer, sizeof(trailer) - 1) || (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    free(j->col_buf);
    free(j->out_buf);
    free(j->err_cur);
    free(j->err_nxt);
    free(j);
    return rc;
}

static int qpdl_test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = dots(d->papers[0].width, dpi), h = dots(d->papers[0].height, dpi);
    uint8_t *row = malloc((size_t)w);
    if (!row)
        return -1;
    void *j = qpdl_job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = qpdl_page_begin(j, w, h, 1);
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
        rc = qpdl_page_line(j, y, px);
        if (io->progress && y % 64 == 0)
            io->progress(io->ctx, y, h);
    }
    if (!rc)
        rc = qpdl_page_end(j);
    free(row);
    int end = qpdl_job_end(j);
    return rc || end ? -1 : 0;
}

#define QPDL_DRIVER(symbol, name, title, maker, mdl, ndpi, dup, spec, x_hmm, y_hmm)                \
    const printer_driver_t symbol = {                                                              \
        .id = name, .make_model = title, .usb_mfg = maker, .usb_mdl = mdl, .color = false,         \
        .scanner = false, .duplex = dup, .resolutions = {(ndpi) == 2 ? 300 : 600, (ndpi) == 2 ? 600 : 0}, .nresolutions = ndpi, .papers = papers, \
        .npapers = 2, .margin_left = x_hmm, .margin_right = x_hmm, .margin_top = y_hmm,            \
        .margin_bottom = y_hmm, .model = &spec, .job_begin = qpdl_job_begin, .page_begin = qpdl_page_begin, \
        .page_line = qpdl_page_line, .page_end = qpdl_page_end, .job_end = qpdl_job_end, .test_page = qpdl_test_page, \
    }

QPDL_DRIVER(samsung_qpdl1_driver, "samsung-qpdl1", "Samsung ML-1510 / 1610 / 1710 / 2250 (QPDL v1)", "Samsung",
            "QPDL v1 Laser", 2, DUPLEX_NORMAL, qpdl_m_v1, 407, 530);
QPDL_DRIVER(samsung_qpdl3_driver, "samsung-qpdl3", "Samsung ML-1660 / 2160 / SCX-3400 / 4600 (QPDL v3)", "Samsung",
            "QPDL v3 Laser", 1, DUPLEX_NORMAL, qpdl_m_v3, 407, 530);
QPDL_DRIVER(samsung_m2020_driver, "samsung-m2020", "Samsung M2020 / M2070, HP Laser 100 / 130 (QPDL v3)", "Samsung",
            "M2020 Series", 1, DUPLEX_NORMAL, qpdl_m_v3_2020, 474, 445);
QPDL_DRIVER(samsung_scx4000_driver, "samsung-scx4000", "Samsung SCX-4100 / 4200 / 4300 / 4521F (QPDL v1 RLE)", "Samsung",
            "SCX-4200 Series", 2, DUPLEX_NONE, qpdl_m_scx4000, 407, 530);
QPDL_DRIVER(samsung_qpdl5_driver, "samsung-qpdl5", "Samsung ML-1670 / 1860 / 1865 (QPDL v5)", "Samsung",
            "ML-1860 Series", 1, DUPLEX_NONE, qpdl_m_v5, 407, 530);
