// Baseline JPEG decoder. Supports 8-bit sequential Huffman images with 1, 3 or
// 4 components, restart intervals, and the usual 4:4:4 / 4:2:2 / 4:2:0
// sampling factors. Decoding at 1/2, 1/4 or 1/8 size keeps the memory a print
// job needs proportional to the printed size rather than to the file.
#include "jpeg.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define JPG_MAX_COMP 4
#define JPG_MAX_BLOCKS 6      // per MCU: 4:2:0 uses 4 + 1 + 1

typedef struct {
    uint8_t bits[17];
    uint8_t vals[256];
    int mincode[17], maxcode[17], valptr[17];
} jpg_huff_t;

typedef struct {
    int id, h, v, tq, td, ta;
    int dc_pred;
    uint8_t *buf;             // one scaled MCU row
    int w, hgt;               // buffer size in samples
} jpg_comp_t;

typedef struct {
    const uint8_t *p, *end;
    uint16_t qt[4][64];
    jpg_huff_t dc[4], ac[4];
    jpg_comp_t comp[JPG_MAX_COMP];
    int ncomp;
    int width, height;
    int scale;                // 1, 2, 4 or 8
    int restart_interval;
    int adobe_transform;      // -1 when there is no Adobe APP14 marker
    uint32_t bitbuf;
    int bitcnt;
    bool marker_hit;
    int status;
} jpg_t;

static const uint8_t jpg_zz[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

// --- entropy-coded segment -----------------------------------------------

static int jpg_bit(jpg_t *j)
{
    if (j->bitcnt == 0) {
        if (j->marker_hit || j->p >= j->end) {
            j->marker_hit = true;
            return 0;                       // pad missing data with zeros
        }
        uint8_t b = *j->p++;
        if (b == 0xFF) {
            if (j->p >= j->end) {
                j->marker_hit = true;
                return 0;
            }
            if (*j->p == 0x00) {
                j->p++;                     // byte stuffing
            } else {
                j->p--;                     // a real marker ends the scan
                j->marker_hit = true;
                return 0;
            }
        }
        j->bitbuf = b;
        j->bitcnt = 8;
    }
    j->bitcnt--;
    return (int)((j->bitbuf >> j->bitcnt) & 1);
}

static int jpg_bits(jpg_t *j, int n)
{
    int v = 0;
    for (int i = 0; i < n; i++)
        v = (v << 1) | jpg_bit(j);
    return v;
}

static int jpg_extend(int v, int n)
{
    return v < (1 << (n - 1)) ? v - ((1 << n) - 1) : v;
}

static void huff_build(jpg_huff_t *h)
{
    int code = 0, k = 0;
    for (int len = 1; len <= 16; len++) {
        h->valptr[len] = k;
        h->mincode[len] = code;
        code += h->bits[len - 1];
        k += h->bits[len - 1];
        h->maxcode[len] = h->bits[len - 1] ? code - 1 : -1;
        code <<= 1;
    }
}

static int huff_decode(jpg_t *j, const jpg_huff_t *h)
{
    int code = 0;
    for (int len = 1; len <= 16; len++) {
        code = (code << 1) | jpg_bit(j);
        if (h->maxcode[len] >= 0 && code <= h->maxcode[len])
            return h->vals[h->valptr[len] + (code - h->mincode[len])];
    }
    return -1;
}

// --- inverse DCT ----------------------------------------------------------

static float jpg_cos_tab[3][64];            // n = 2, 4, 8
static bool jpg_tables_ready;

static void jpg_init_tables(void)
{
    if (jpg_tables_ready)
        return;
    static const int sizes[3] = {2, 4, 8};
    for (int s = 0; s < 3; s++) {
        int n = sizes[s];
        for (int x = 0; x < n; x++)
            for (int u = 0; u < n; u++)
                jpg_cos_tab[s][x * n + u] = (float)cos((2.0 * x + 1.0) * u * 3.14159265358979323846 / (2.0 * n));
    }
    jpg_tables_ready = true;
}

static int jpg_tab_index(int n)
{
    return n == 8 ? 2 : (n == 4 ? 1 : 0);
}

// coef is in natural order and already dequantised; writes n x n samples.
static void jpg_idct(const int32_t *coef, uint8_t *dst, int stride, int n)
{
    const float *tab = jpg_cos_tab[jpg_tab_index(n)];
    float tmp[64];

    for (int v = 0; v < n; v++) {
        const int32_t *row = coef + v * 8;
        bool any = false;
        for (int u = 0; u < n; u++)
            if (row[u]) {
                any = true;
                break;
            }
        for (int x = 0; x < n; x++) {
            float s = 0;
            if (any) {
                for (int u = 0; u < n; u++) {
                    if (!row[u])
                        continue;
                    float cu = u ? 1.0f : 0.70710678f;
                    s += cu * (float)row[u] * tab[x * n + u];
                }
            }
            tmp[v * n + x] = s;
        }
    }

    for (int x = 0; x < n; x++) {
        for (int y = 0; y < n; y++) {
            float s = 0;
            for (int v = 0; v < n; v++) {
                if (!tmp[v * n + x])
                    continue;
                float cv = v ? 1.0f : 0.70710678f;
                s += cv * tmp[v * n + x] * tab[y * n + v];
            }
            int val = (int)(s * 0.25f + 128.5f);
            dst[y * stride + x] = (uint8_t)(val < 0 ? 0 : (val > 255 ? 255 : val));
        }
    }
}

// --- blocks ---------------------------------------------------------------

static bool jpg_decode_block(jpg_t *j, jpg_comp_t *c, int32_t *coef)
{
    memset(coef, 0, 64 * sizeof(int32_t));
    const jpg_huff_t *dc = &j->dc[c->td];
    const jpg_huff_t *ac = &j->ac[c->ta];
    const uint16_t *q = j->qt[c->tq];

    int s = huff_decode(j, dc);
    if (s < 0 || s > 15)
        return false;
    int diff = s ? jpg_extend(jpg_bits(j, s), s) : 0;
    c->dc_pred += diff;
    coef[0] = (int32_t)q[0] * c->dc_pred;

    for (int k = 1; k < 64;) {
        int rs = huff_decode(j, ac);
        if (rs < 0)
            return false;
        int run = rs >> 4, size = rs & 15;
        if (size == 0) {
            if (run != 15)
                break;                      // end of block
            k += 16;
            continue;
        }
        k += run;
        if (k > 63)
            return false;
        int val = jpg_extend(jpg_bits(j, size), size);
        coef[jpg_zz[k]] = (int32_t)q[jpg_zz[k]] * val;
        k++;
    }
    return true;
}

// --- headers --------------------------------------------------------------

static bool jpg_u16(jpg_t *j, unsigned *out)
{
    if (j->p + 2 > j->end)
        return false;
    *out = ((unsigned)j->p[0] << 8) | j->p[1];
    j->p += 2;
    return true;
}

static void jpg_skip_to_marker(jpg_t *j)
{
    while (j->p + 1 < j->end) {
        if (j->p[0] == 0xFF && j->p[1] != 0x00 && !(j->p[1] >= 0xD0 && j->p[1] <= 0xD7))
            return;
        j->p++;
    }
    j->p = j->end;
}

static int jpg_read_dqt(jpg_t *j, unsigned len)
{
    const uint8_t *end = j->p + len - 2;
    while (j->p < end) {
        int pq = j->p[0] >> 4, tq = j->p[0] & 15;
        j->p++;
        if (tq > 3 || pq > 1)
            return PDF_ERR_FORMAT;
        for (int i = 0; i < 64; i++) {
            if (pq) {
                if (j->p + 2 > end)
                    return PDF_ERR_FORMAT;
                j->qt[tq][jpg_zz[i]] = (uint16_t)((j->p[0] << 8) | j->p[1]);
                j->p += 2;
            } else {
                if (j->p + 1 > end)
                    return PDF_ERR_FORMAT;
                j->qt[tq][jpg_zz[i]] = j->p[0];
                j->p++;
            }
        }
    }
    return PDF_OK;
}

static int jpg_read_dht(jpg_t *j, unsigned len)
{
    const uint8_t *end = j->p + len - 2;
    while (j->p < end) {
        int cls = j->p[0] >> 4, id = j->p[0] & 15;
        j->p++;
        if (id > 3 || cls > 1 || j->p + 16 > end)
            return PDF_ERR_FORMAT;
        jpg_huff_t *h = cls ? &j->ac[id] : &j->dc[id];
        memset(h, 0, sizeof(*h));
        int total = 0;
        for (int i = 0; i < 16; i++) {
            h->bits[i] = j->p[i];
            total += j->p[i];
        }
        j->p += 16;
        if (total > 256 || j->p + total > end)
            return PDF_ERR_FORMAT;
        memcpy(h->vals, j->p, (size_t)total);
        j->p += total;
        huff_build(h);
    }
    return PDF_OK;
}

static int jpg_read_sof(jpg_t *j, unsigned len)
{
    if (len < 8)
        return PDF_ERR_FORMAT;
    const uint8_t *end = j->p + len - 2;
    if (j->p[0] != 8)
        return PDF_ERR_UNSUPPORTED;         // only 8-bit samples
    j->height = (int)(((unsigned)j->p[1] << 8) | j->p[2]);
    j->width = (int)(((unsigned)j->p[3] << 8) | j->p[4]);
    j->ncomp = j->p[5];
    j->p += 6;
    if (j->width <= 0 || j->height <= 0 || j->ncomp < 1 || j->ncomp > JPG_MAX_COMP)
        return PDF_ERR_FORMAT;
    if (j->p + 3 * j->ncomp > end)
        return PDF_ERR_FORMAT;
    for (int i = 0; i < j->ncomp; i++) {
        jpg_comp_t *c = &j->comp[i];
        c->id = j->p[0];
        c->h = j->p[1] >> 4;
        c->v = j->p[1] & 15;
        c->tq = j->p[2];
        j->p += 3;
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4 || c->tq > 3)
            return PDF_ERR_FORMAT;
    }
    return PDF_OK;
}

static int jpg_read_sos(jpg_t *j, unsigned len)
{
    if (len < 6)
        return PDF_ERR_FORMAT;
    const uint8_t *end = j->p + len - 2;
    int ns = j->p[0];
    j->p++;
    if (ns < 1 || ns > j->ncomp || j->p + 2 * ns + 3 > end)
        return PDF_ERR_FORMAT;
    for (int i = 0; i < ns; i++) {
        int cs = j->p[0], td = j->p[1] >> 4, ta = j->p[1] & 15;
        j->p += 2;
        bool found = false;
        for (int k = 0; k < j->ncomp; k++) {
            if (j->comp[k].id == cs) {
                j->comp[k].td = td;
                j->comp[k].ta = ta;
                found = true;
                break;
            }
        }
        if (!found || td > 3 || ta > 3)
            return PDF_ERR_FORMAT;
    }
    j->p += 3;                              // Ss, Se, Ah/Al (baseline: 0, 63, 0)
    return PDF_OK;
}

static int jpg_parse(jpg_t *j, bool *have_sof, bool *have_sos)
{
    *have_sof = *have_sos = false;

    for (;;) {
        jpg_skip_to_marker(j);
        if (j->p + 2 > j->end)
            return PDF_ERR_FORMAT;
        unsigned marker = j->p[1];
        j->p += 2;
        if (marker == 0xD8)
            continue;                       // SOI
        if (marker == 0xD9)
            return PDF_ERR_FORMAT;          // EOI before any scan
        if (marker >= 0xD0 && marker <= 0xD7)
            continue;

        unsigned len = 0;
        if (!jpg_u16(j, &len) || len < 2 || j->p + len - 2 > j->end)
            return PDF_ERR_FORMAT;

        int st = PDF_OK;
        switch (marker) {
        case 0xC0:                          // SOF0 baseline
        case 0xC1:                          // SOF1 extended sequential
            st = jpg_read_sof(j, len);
            *have_sof = st == PDF_OK;
            break;
        case 0xC2:                          // SOF2 progressive
            st = PDF_ERR_UNSUPPORTED;
            break;
        case 0xC3: case 0xC5: case 0xC6: case 0xC7:
        case 0xC9: case 0xCA: case 0xCB:
        case 0xCD: case 0xCE: case 0xCF:
            st = PDF_ERR_UNSUPPORTED;       // arithmetic / lossless / hierarchical
            break;
        case 0xC4:
            st = jpg_read_dht(j, len);
            break;
        case 0xDB:
            st = jpg_read_dqt(j, len);
            break;
        case 0xDD:
            if (len >= 4) {
                j->restart_interval = (int)(((unsigned)j->p[0] << 8) | j->p[1]);
                j->p += len - 2;
            }
            break;
        case 0xDA:
            st = jpg_read_sos(j, len);
            *have_sos = st == PDF_OK;
            return st;                      // the scan data follows
        case 0xEE:                          // APP14 Adobe
            if (len >= 14 && !memcmp(j->p, "Adobe", 5)) {
                j->adobe_transform = j->p[11];
                j->p += len - 2;
            } else {
                j->p += len - 2;
            }
            break;
        default:
            j->p += len - 2;                // APPn, COM, ...
            break;
        }
        if (st != PDF_OK)
            return st;
        if (j->p > j->end)
            return PDF_ERR_FORMAT;
    }
}

// --- decoding -------------------------------------------------------------

static void jpg_free(jpg_t *j)
{
    for (int i = 0; i < j->ncomp; i++) {
        free(j->comp[i].buf);
        j->comp[i].buf = NULL;
    }
}

static int jpg_pick_scale(const jpg_t *j, int need_w, int need_h, size_t max_bytes, int comps, int *scale)
{
    static const int scales[4] = {8, 4, 2, 1};
    int fallback = 0;
    int max_h = 1, max_v = 1;
    for (int i = 0; i < j->ncomp; i++) {
        if (j->comp[i].h > max_h)
            max_h = j->comp[i].h;
        if (j->comp[i].v > max_v)
            max_v = j->comp[i].v;
    }
    for (int i = 0; i < 4; i++) {
        int s = scales[i];
        int w = (j->width + s - 1) / s;
        int h = (j->height + s - 1) / s;
        int n = 8 / s;
        int mcus_x = (j->width + 8 * max_h - 1) / (8 * max_h);
        if ((size_t)w * h > max_bytes / comps)
            continue;
        size_t bytes = (size_t)w * (size_t)h * (size_t)comps;
        for (int c = 0; c < j->ncomp; c++) {
            size_t cw = (size_t)mcus_x * (size_t)j->comp[c].h * (size_t)n;
            size_t ch = (size_t)j->comp[c].v * (size_t)n;
            if (cw && ch > SIZE_MAX / cw)
                return PDF_ERR_MEMORY;
            size_t plane = cw * ch;
            if (bytes > SIZE_MAX - plane)
                return PDF_ERR_MEMORY;
            bytes += plane;
        }
        if (bytes > max_bytes)
            continue;
        // Keep the highest resolution that fits. This is the fallback for a
        // camera image whose source resolution is larger than the page target.
        fallback = s;
        if ((need_w <= 0 || w >= need_w) && (need_h <= 0 || h >= need_h)) {
            *scale = s;
            return PDF_OK;
        }
    }
    if (fallback) {
        *scale = fallback;
        return PDF_OK;
    }
    return PDF_ERR_MEMORY;
}

int pdf_jpeg_decode(const uint8_t *data, size_t len, int need_w, int need_h, size_t max_bytes,
                    pdf_image_t *out)
{
    return pdf_jpeg_decode_ex(data, len, need_w, need_h, max_bytes, true, NULL, NULL, out);
}

int pdf_jpeg_decode_ex(const uint8_t *data, size_t len, int need_w, int need_h, size_t max_bytes,
                       bool color, int (*tick)(void *), void *user, pdf_image_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!data || len < 4)
        return PDF_ERR_FORMAT;

    jpg_t j;
    memset(&j, 0, sizeof(j));
    j.p = data;
    j.end = data + len;
    j.adobe_transform = -1;
    jpg_init_tables();

    bool have_sof = false, have_sos = false;
    int st = jpg_parse(&j, &have_sof, &have_sos);
    if (st != PDF_OK) {
        if (st == PDF_ERR_UNSUPPORTED)
            st = pdf_progressive_jpeg_decode(data, len, max_bytes, tick, user, out);
        jpg_free(&j);
        return st;
    }
    if (!have_sof || !have_sos) {
        jpg_free(&j);
        return PDF_ERR_FORMAT;
    }

    if (j.ncomp == 2)
        return PDF_ERR_UNSUPPORTED;
    bool rgb_ids = j.comp[0].id == 'R' && j.comp[1].id == 'G' && j.comp[2].id == 'B';
    bool luma = !color && j.ncomp == 3 && j.adobe_transform != 0 && !rgb_ids;
    int comps = j.ncomp == 1 || luma ? 1 : 3;
    int scale = 1;
    st = jpg_pick_scale(&j, need_w, need_h, max_bytes, comps, &scale);
    if (st != PDF_OK) {
        jpg_free(&j);
        return st;
    }
    j.scale = scale;
    int n = 8 / scale;

    int max_h = 1, max_v = 1;
    for (int i = 0; i < j.ncomp; i++) {
        if (j.comp[i].h > max_h)
            max_h = j.comp[i].h;
        if (j.comp[i].v > max_v)
            max_v = j.comp[i].v;
    }
    int mcu_w = 8 * max_h, mcu_h = 8 * max_v;
    int mcus_x = (j.width + mcu_w - 1) / mcu_w;
    int mcus_y = (j.height + mcu_h - 1) / mcu_h;

    for (int i = 0; i < j.ncomp; i++) {
        jpg_comp_t *c = &j.comp[i];
        c->w = mcus_x * c->h * n;
        c->hgt = c->v * n;
        c->buf = calloc((size_t)c->w * (size_t)c->hgt, 1);
        c->dc_pred = 0;
        if (!c->buf) {
            jpg_free(&j);
            return PDF_ERR_MEMORY;
        }
    }

    int out_w = (j.width + scale - 1) / scale;
    int out_h = (j.height + scale - 1) / scale;
    uint8_t *dst = malloc((size_t)out_w * (size_t)out_h * (size_t)comps);
    if (!dst) {
        jpg_free(&j);
        return PDF_ERR_MEMORY;
    }

    int32_t coef[64];
    int mcu_count = 0;
    bool ok = true;

    for (int my = 0; my < mcus_y && ok; my++) {
        if (!(my % 8) && tick && tick(user)) {
            free(dst);
            jpg_free(&j);
            return PDF_ERR_STOPPED;
        }
        for (int mx = 0; mx < mcus_x && ok; mx++) {
            if (j.restart_interval && mcu_count && mcu_count % j.restart_interval == 0) {
                j.bitcnt = 0;
                j.marker_hit = false;
                // skip the RSTn marker and any fill bytes before it
                while (j.p + 1 < j.end && !(j.p[0] == 0xFF && j.p[1] >= 0xD0 && j.p[1] <= 0xD7))
                    j.p++;
                if (j.p + 1 < j.end)
                    j.p += 2;
                for (int i = 0; i < j.ncomp; i++)
                    j.comp[i].dc_pred = 0;
            }
            for (int i = 0; i < j.ncomp && ok; i++) {
                jpg_comp_t *c = &j.comp[i];
                for (int v = 0; v < c->v && ok; v++) {
                    for (int h = 0; h < c->h && ok; h++) {
                        if (!jpg_decode_block(&j, c, coef)) {
                            ok = false;
                            break;
                        }
                        int bx = (mx * c->h + h) * n;
                        int by = v * n;
                        if ((!luma || !i) && bx + n <= c->w && by + n <= c->hgt)
                            jpg_idct(coef, c->buf + (size_t)by * c->w + bx, c->w, n);
                    }
                }
            }
            mcu_count++;
        }
        if (!ok)
            break;
        // Finish this strip before reusing its component planes.
        int y0 = my * max_v * n;
        for (int y = y0; y < out_h && y < y0 + max_v * n; y++) {
            for (int x = 0; x < out_w; x++) {
                uint8_t s[JPG_MAX_COMP];
                for (int i = 0; i < (luma ? 1 : j.ncomp); i++) {
                    const jpg_comp_t *c = &j.comp[i];
                    int sx = x * c->h / max_h;
                    int sy = (y - y0) * c->v / max_v;
                    if (sx >= c->w)
                        sx = c->w - 1;
                    if (sy >= c->hgt)
                        sy = c->hgt - 1;
                    s[i] = c->buf[(size_t)sy * c->w + sx];
                }
                uint8_t *o = dst + ((size_t)y * out_w + x) * comps;
                if (comps == 1) {
                    o[0] = s[0];
                } else if (j.ncomp == 3) {
                    if (j.adobe_transform == 0 || rgb_ids) {
                        o[0] = s[0];
                        o[1] = s[1];
                        o[2] = s[2];
                    } else {
                        float yv = s[0], cb = (float)s[1] - 128.0f, cr = (float)s[2] - 128.0f;
                        int r = (int)(yv + 1.402f * cr + 0.5f);
                        int g = (int)(yv - 0.344136f * cb - 0.714136f * cr + 0.5f);
                        int b = (int)(yv + 1.772f * cb + 0.5f);
                        o[0] = (uint8_t)(r < 0 ? 0 : (r > 255 ? 255 : r));
                        o[1] = (uint8_t)(g < 0 ? 0 : (g > 255 ? 255 : g));
                        o[2] = (uint8_t)(b < 0 ? 0 : (b > 255 ? 255 : b));
                    }
                } else {
                    // 4 components: Adobe CMYK with inverted samples, or YCCK. In
                    // both cases the stored sample is (1 - ink), so the output is
                    // (1 - C)(1 - K) and the fourth sample supplies (1 - K).
                    float r, g, b;
                    if (j.adobe_transform == 2) {
                        float yv = s[0], cb = (float)s[1] - 128.0f, cr = (float)s[2] - 128.0f;
                        r = yv + 1.402f * cr;
                        g = yv - 0.344136f * cb - 0.714136f * cr;
                        b = yv + 1.772f * cb;
                    } else {
                        r = (float)s[0];
                        g = (float)s[1];
                        b = (float)s[2];
                    }
                    float f = (float)s[3] / 255.0f;
                    int ri = (int)(r * f + 0.5f), gi = (int)(g * f + 0.5f), bi = (int)(b * f + 0.5f);
                    o[0] = (uint8_t)(ri < 0 ? 0 : (ri > 255 ? 255 : ri));
                    o[1] = (uint8_t)(gi < 0 ? 0 : (gi > 255 ? 255 : gi));
                    o[2] = (uint8_t)(bi < 0 ? 0 : (bi > 255 ? 255 : bi));
                }
            }
        }

    }

    if (!ok) {
        free(dst);
        jpg_free(&j);
        return PDF_ERR_FORMAT;
    }

    jpg_free(&j);
    out->width = out_w;
    out->height = out_h;
    out->comps = comps;
    out->data = dst;
    return PDF_OK;
}
