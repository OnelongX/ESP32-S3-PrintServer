// Banded scanline rasteriser. The display list is walked once per band, and a
// band is emitted as soon as it is complete, so the page never has to fit in
// memory. Coverage is exact horizontally and sampled PDF_SUBLINES times
// vertically.
#include "render.h"

#include <math.h>

typedef struct {
    float x0, x1;      // x at ymin and at ymax
    float ymin, ymax;
    int dir;           // +1 when the edge runs downwards
} edge_t;

typedef struct {
    float x;
    int dir;
} crossing_t;

typedef struct {
    int width, bpp;
    uint8_t *band;
    uint16_t *cov;
    crossing_t *cross;
    int cap_cross;
} rast_t;

static int cmp_crossing(const void *a, const void *b)
{
    float xa = ((const crossing_t *)a)->x, xb = ((const crossing_t *)b)->x;
    return xa < xb ? -1 : (xa > xb ? 1 : 0);
}

static int clamp_floor_int(float v, int lo, int hi)
{
    if (!isfinite(v))
        return hi;
    float f = floorf(v);
    if (f <= (float)lo)
        return lo;
    if (f >= (float)hi)
        return hi;
    return (int)f;
}

static int clamp_ceil_int(float v, int lo, int hi)
{
    if (!isfinite(v))
        return lo;
    float c = ceilf(v);
    if (c <= (float)lo)
        return lo;
    if (c >= (float)hi)
        return hi;
    return (int)c;
}

static bool build_edges(const pdf_path_t *p, edge_t **out, int *nout)
{
    int cap = 64, n = 0;
    edge_t *edges = malloc((size_t)cap * sizeof(*edges));
    if (!edges)
        return false;

    int base = 0;
    for (int s = 0; s < p->nsub; s++) {
        int count = p->sub[s];
        if (count < 0)
            count = -count;
        const pdf_pt_t *pts = p->pts + base;
        base += count;
        if (count < 2)
            continue;
        for (int i = 0; i < count; i++) {
            const pdf_pt_t *a = &pts[i];
            const pdf_pt_t *b = &pts[(i + 1) % count];    // fills close every subpath
            if (!isfinite(a->x) || !isfinite(a->y) || !isfinite(b->x) || !isfinite(b->y) ||
                fabsf(a->x) > 1e7f || fabsf(a->y) > 1e7f || fabsf(b->x) > 1e7f || fabsf(b->y) > 1e7f)
                continue;
            if (a->y == b->y)
                continue;
            if (n == cap) {
                int ncap = cap * 2;
                edge_t *ne = realloc(edges, (size_t)ncap * sizeof(*ne));
                if (!ne) {
                    free(edges);
                    return false;
                }
                edges = ne;
                cap = ncap;
            }
            if (n >= PDF_MAX_EDGES)
                break;
            edge_t *e = &edges[n++];
            if (a->y < b->y) {
                e->x0 = a->x;
                e->x1 = b->x;
                e->ymin = a->y;
                e->ymax = b->y;
                e->dir = 1;
            } else {
                e->x0 = b->x;
                e->x1 = a->x;
                e->ymin = b->y;
                e->ymax = a->y;
                e->dir = -1;
            }
        }
    }
    *out = edges;
    *nout = n;
    return true;
}

static void add_span(uint16_t *cov, int width, float xa, float xb, int cx0, int cx1)
{
    if (!isfinite(xa) || !isfinite(xb) || xb <= xa)
        return;
    if (xa < (float)cx0)
        xa = (float)cx0;
    if (xb > (float)cx1)
        xb = (float)cx1;
    if (xb <= xa)
        return;
    int ia = (int)xa;
    int ib = (int)xb;
    if (ia < 0)
        ia = 0;
    if (ib >= width)
        ib = width - 1;
    if (ia > ib)
        return;
    if (ia == ib) {
        cov[ia] = (uint16_t)(cov[ia] + (int)(255.0f * (xb - xa)));
        return;
    }
    cov[ia] = (uint16_t)(cov[ia] + (int)(255.0f * ((float)(ia + 1) - xa)));
    for (int i = ia + 1; i < ib; i++)
        cov[i] = (uint16_t)(cov[i] + 255);
    cov[ib] = (uint16_t)(cov[ib] + (int)(255.0f * (xb - (float)ib)));
}

static void blend_row(uint8_t *row, int bpp, const uint16_t *cov, int width, const uint8_t src[3])
{
    const int full = PDF_SUBLINES * 255;
    for (int i = 0; i < width; i++) {
        int c = cov[i];
        if (!c)
            continue;
        uint8_t *p = row + (size_t)i * bpp;
        if (c >= full) {
            for (int k = 0; k < bpp; k++)
                p[k] = src[k];
        } else {
            for (int k = 0; k < bpp; k++)
                p[k] = (uint8_t)(p[k] + ((int)src[k] - (int)p[k]) * c / full);
        }
    }
}

static void fill_op(rast_t *rs, const pdf_op_t *op, int band_y0, int band_y1)
{
    // a row y covers [y, y + 1), so the last row is ceil(bound) - 1
    int y0 = clamp_floor_int(op->bbox[1], band_y0, band_y1);
    int y1 = clamp_ceil_int(op->bbox[3], band_y0, band_y1);
    int cy0 = clamp_floor_int(op->clip[1], band_y0, band_y1);
    int cy1 = clamp_ceil_int(op->clip[3], band_y0, band_y1);
    if (y0 < cy0)
        y0 = cy0;
    if (y1 > cy1)
        y1 = cy1;
    if (y0 >= y1)
        return;

    int cx0 = clamp_floor_int(op->clip[0], 0, rs->width);
    int cx1 = clamp_ceil_int(op->clip[2], 0, rs->width);
    if (cx0 >= cx1)
        return;

    edge_t *edges = NULL;
    int nedges = 0;
    if (!build_edges(&op->path, &edges, &nedges))
        return;
    if (nedges < 2) {
        free(edges);
        return;
    }

    uint8_t src[3];
    if (rs->bpp == 1) {
        uint8_t g = (uint8_t)(0.299f * op->r + 0.587f * op->g + 0.114f * op->b + 0.5f);
        src[0] = src[1] = src[2] = g;
    } else {
        src[0] = op->r;
        src[1] = op->g;
        src[2] = op->b;
    }

    for (int y = y0; y < y1; y++) {
        memset(rs->cov, 0, (size_t)rs->width * sizeof(uint16_t));
        bool any = false;
        for (int s = 0; s < PDF_SUBLINES; s++) {
            float sy = (float)y + ((float)s + 0.5f) / (float)PDF_SUBLINES;
            int nc = 0;
            for (int e = 0; e < nedges; e++) {
                const edge_t *ed = &edges[e];
                if (sy < ed->ymin || sy >= ed->ymax)
                    continue;
                if (nc == rs->cap_cross) {
                    int ncap = rs->cap_cross * 2;
                    crossing_t *ncr = realloc(rs->cross, (size_t)ncap * sizeof(*ncr));
                    if (!ncr)
                        break;
                    rs->cross = ncr;
                    rs->cap_cross = ncap;
                }
                float t = (sy - ed->ymin) / (ed->ymax - ed->ymin);
                rs->cross[nc].x = ed->x0 + t * (ed->x1 - ed->x0);
                rs->cross[nc].dir = ed->dir;
                nc++;
            }
            if (nc < 2)
                continue;
            qsort(rs->cross, (size_t)nc, sizeof(crossing_t), cmp_crossing);
            int wind = 0;
            for (int i = 0; i + 1 < nc; i++) {
                wind += rs->cross[i].dir;
                bool inside = op->evenodd ? (wind & 1) : (wind != 0);
                if (!inside)
                    continue;
                add_span(rs->cov, rs->width, rs->cross[i].x, rs->cross[i + 1].x, cx0, cx1);
                any = true;
            }
        }
        if (!any)
            continue;
        uint8_t *row = rs->band + (size_t)(y - band_y0) * rs->width * rs->bpp;
        blend_row(row, rs->bpp, rs->cov, rs->width, src);
    }
    free(edges);
}

// A single gray sample is already the final luminance. For straight or
// quarter-turn transforms, the source coordinates are independent. Reuse
// the fill coverage scratch (cleared by fill_op) as a column index table.
static void gray_image_band(rast_t *rs, const pdf_op_t *op, int band_y0,
                            int x0, int x1, int y0, int y1)
{
    const pdf_image_t *img = &op->img;
    const bool swap = op->m[0] == 0;
    const int cols = swap ? img->height : img->width;
    const int rows = swap ? img->width : img->height;
    const size_t dx = swap ? img->width : 1;
    const size_t dy = swap ? 1 : img->width;
    const float a = op->m[swap ? 1 : 0], tx = op->m[swap ? 5 : 4];
    const float b = op->m[swap ? 2 : 3], ty = op->m[swap ? 4 : 5];
    uint16_t *map = rs->cov;
    // Valid pixel centres form a single interval, even when mirrored.
    int left = x1, right = x0;
    for (int x = x0; x < x1; x++) {
        float u = a * ((float)x + 0.5f) + tx;
        if (u >= 0 && u < (float)cols) {
            if (left == x1)
                left = x;
            right = x + 1;
            map[x] = (uint16_t)u;
        }
    }
    if (left >= right)
        return;

    int opaque_row = -1;
    for (int y = y0; y < y1; y++) {
        float v = b * ((float)y + 0.5f) + ty;
        if (!(v >= 0 && v < (float)rows)) {
            opaque_row = -1;
            continue;
        }
        int line = (int)v;
        uint8_t *dst = rs->band + (size_t)(y - band_y0) * rs->width;
        if (line == opaque_row) {
            memcpy(dst + left, dst - rs->width + left, (size_t)(right - left));
            continue;
        }
        const uint8_t *src = img->data + line * dy;
        opaque_row = line;
        if (!op->alpha) {
            for (int x = left; x < right; x++)
                dst[x] = src[map[x] * dx];
        } else {
            const uint8_t *alpha = op->alpha + line * dy;
            for (int x = left; x < right; x++) {
                size_t i = map[x] * dx;
                int coverage = alpha[i];
                if (coverage == 255) {
                    dst[x] = src[i];
                } else {
                    // Translucent pixels must use this row's own background.
                    opaque_row = -1;
                    if (coverage)
                        dst[x] = (uint8_t)(dst[x] + ((int)src[i] - dst[x]) * coverage / 255);
                }
            }
        }
    }
}

static void image_op(rast_t *rs, const pdf_op_t *op, int band_y0, int band_y1)
{
    const pdf_image_t *img = &op->img;
    if (!img->data || img->width <= 0 || img->height <= 0)
        return;

    int y0 = clamp_floor_int(op->bbox[1], band_y0, band_y1);
    int y1 = clamp_ceil_int(op->bbox[3], band_y0, band_y1);
    int cy0 = clamp_floor_int(op->clip[1], band_y0, band_y1);
    int cy1 = clamp_ceil_int(op->clip[3], band_y0, band_y1);
    if (y0 < cy0)
        y0 = cy0;
    if (y1 > cy1)
        y1 = cy1;
    if (y0 >= y1)
        return;

    int x0 = clamp_floor_int(op->bbox[0], 0, rs->width);
    int x1 = clamp_ceil_int(op->bbox[2], 0, rs->width);
    int cx0 = clamp_floor_int(op->clip[0], 0, rs->width);
    int cx1 = clamp_ceil_int(op->clip[2], 0, rs->width);
    if (x0 < cx0)
        x0 = cx0;
    if (x1 > cx1)
        x1 = cx1;
    if (x0 >= x1)
        return;

    // one device pixel covering several image pixels is averaged
    float det = fabsf(op->m[0] * op->m[3] - op->m[1] * op->m[2]);
    int k = 1;
    if (det > 1.0f) {
        k = (int)ceilf(sqrtf(det));
        if (k > 4)
            k = 4;
    }
    if (k == 1 && rs->bpp == 1 && img->comps == 1 && !op->stencil &&
        img->width <= UINT16_MAX && img->height <= UINT16_MAX &&
        ((op->m[1] == 0 && op->m[2] == 0 && op->m[0] != 0 && op->m[3] != 0) ||
         (op->m[0] == 0 && op->m[3] == 0 && op->m[1] != 0 && op->m[2] != 0))) {
        gray_image_band(rs, op, band_y0, x0, x1, y0, y1);
        return;
    }
    const float inv_k = 1.0f / (float)k;
    const int total = k * k;

    for (int y = y0; y < y1; y++) {
        uint8_t *row = rs->band + (size_t)(y - band_y0) * rs->width * rs->bpp;
        for (int x = x0; x < x1; x++) {
            int acc[3] = {0, 0, 0};
            int asum = 0, painted = 0;
            for (int sy = 0; sy < k; sy++) {
                for (int sx = 0; sx < k; sx++) {
                    float dx = (float)x + ((float)sx + 0.5f) * inv_k;
                    float dy = (float)y + ((float)sy + 0.5f) * inv_k;
                    float u, v;
                    pdf_mat_apply(op->m, dx, dy, &u, &v);
                    if (u < 0 || v < 0 || u >= (float)img->width || v >= (float)img->height)
                        continue;
                    size_t idx = (size_t)(int)v * (size_t)img->width + (size_t)(int)u;
                    const uint8_t *px = img->data + idx * (size_t)img->comps;
                    if (op->stencil) {
                        if (px[0] < 128)
                            continue;
                        acc[0] += op->r;
                        acc[1] += op->g;
                        acc[2] += op->b;
                        asum += 255;
                        painted++;
                    } else {
                        if (img->comps == 1) {
                            acc[0] += px[0];
                            acc[1] += px[0];
                            acc[2] += px[0];
                        } else {
                            acc[0] += px[0];
                            acc[1] += px[1];
                            acc[2] += px[2];
                        }
                        asum += op->alpha ? op->alpha[idx] : 255;
                        painted++;
                    }
                }
            }
            if (!painted || !asum)
                continue;
            int alpha = asum / total;
            if (!alpha)
                continue;
            uint8_t src[3];
            for (int c = 0; c < 3; c++)
                src[c] = (uint8_t)(acc[c] / painted);
            if (rs->bpp == 1) {
                uint8_t g = (uint8_t)(0.299f * src[0] + 0.587f * src[1] + 0.114f * src[2] + 0.5f);
                src[0] = src[1] = src[2] = g;
            }
            uint8_t *p = row + (size_t)x * rs->bpp;
            for (int c = 0; c < rs->bpp; c++)
                p[c] = (uint8_t)(p[c] + ((int)src[c] - (int)p[c]) * alpha / 255);
        }
    }
}

int pdf_render_run(pdf_render_t *r, int bytes_pp, const pdf_sink_t *sink, void *user)
{
    if (!r || !sink || (bytes_pp != 1 && bytes_pp != 3))
        return PDF_ERR_FORMAT;

    pdf_page_raster_t pg = {
        .page = r->page,
        .width = r->width,
        .height = r->height,
        .dpi = r->dpi,
        .bytes_pp = bytes_pp,
    };

    rast_t rs;
    memset(&rs, 0, sizeof(rs));
    rs.width = r->width;
    rs.bpp = bytes_pp;
    size_t line_bytes = (size_t)rs.width * (size_t)bytes_pp;
    int band_h = (int)(262144u / (unsigned)line_bytes);
    if (band_h < 8)
        band_h = 8;
    if (band_h > 128)
        band_h = 128;

    rs.band = malloc(line_bytes * (size_t)band_h);
    rs.cov = malloc((size_t)rs.width * sizeof(uint16_t));
    rs.cap_cross = 256;
    rs.cross = malloc((size_t)rs.cap_cross * sizeof(crossing_t));
    if (!rs.band || !rs.cov || !rs.cross) {
        free(rs.band);
        free(rs.cov);
        free(rs.cross);
        r->error_stage = "pdf-band-memory";
        return PDF_ERR_MEMORY;
    }

    int status = PDF_OK;
    if (sink->page_begin && sink->page_begin(user, &pg))
        status = PDF_ERR_STOPPED;
    for (int y0 = 0; y0 < r->height && status == PDF_OK; y0 += band_h) {
        if (r->tick && r->tick(r->tick_user)) {
            status = PDF_ERR_STOPPED;
            break;
        }
        int y1 = y0 + band_h;
        if (y1 > r->height)
            y1 = r->height;
        memset(rs.band, 0xff, line_bytes * (size_t)(y1 - y0));

        for (int i = 0; i < r->nops; i++) {
            const pdf_op_t *op = &r->ops[i];
            if (op->bbox[3] < (float)y0 || op->bbox[1] > (float)y1)
                continue;
            if (op->type == PDF_OP_FILL)
                fill_op(&rs, op, y0, y1);
            else if (op->type == PDF_OP_IMAGE)
                image_op(&rs, op, y0, y1);
        }

        for (int y = y0; y < y1; y++) {
            const uint8_t *row = rs.band + (size_t)(y - y0) * line_bytes;
            bool white = true;
            for (size_t i = 0; i < line_bytes; i++) {
                if (row[i] != 0xff) {
                    white = false;
                    break;
                }
            }
            int rc = sink->line ? sink->line(user, y, white ? NULL : row) : 0;
            if (rc) {
                status = PDF_ERR_STOPPED;
                break;
            }
        }
    }

    free(rs.band);
    free(rs.cov);
    free(rs.cross);

    if (status == PDF_OK && sink->page_end) {
        int rc = sink->page_end(user, &pg);
        if (rc)
            status = PDF_ERR_STOPPED;
    }
    return status;
}

int pdf_render_page(pdf_doc_t *doc, int page, int dpi, bool color, const pdf_sink_t *sink, void *user)
{
    if (!doc)
        return PDF_ERR_RANGE;
    doc->last_error_stage = NULL;
    pdf_render_t r = {0};
    int st = pdf_render_build_ex(doc, page, dpi, color, &r, sink ? sink->tick : NULL, user);
    if (st != PDF_OK) {
        doc->last_error_stage = r.error_stage;
        return st;
    }
    st = pdf_render_run(&r, color ? 3 : 1, sink, user);
    if (st != PDF_OK)
        doc->last_error_stage = r.error_stage;
    pdf_render_free(&r);
    return st;
}
