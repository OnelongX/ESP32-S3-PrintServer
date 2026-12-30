// Content stream interpreter, display list and banded rasteriser.
//
// The interpreter runs once per page and produces a display list of filled
// paths and images in device space; the rasteriser then walks that list once
// per band, so a page never has to fit in memory.
#include "render.h"

#include <math.h>

// --- small helpers --------------------------------------------------------

static void mat_mul(const float a[6], const float b[6], float out[6])
{
    float r[6];
    r[0] = a[0] * b[0] + a[2] * b[1];
    r[1] = a[1] * b[0] + a[3] * b[1];
    r[2] = a[0] * b[2] + a[2] * b[3];
    r[3] = a[1] * b[2] + a[3] * b[3];
    r[4] = a[0] * b[4] + a[2] * b[5] + a[4];
    r[5] = a[1] * b[4] + a[3] * b[5] + a[5];
    memcpy(out, r, sizeof(r));
}

void pdf_mat_identity(float m[6])
{
    m[0] = 1;
    m[1] = 0;
    m[2] = 0;
    m[3] = 1;
    m[4] = 0;
    m[5] = 0;
}

void pdf_mat_mul(const float a[6], const float b[6], float out[6])
{
    mat_mul(a, b, out);
}

void pdf_mat_apply(const float m[6], float x, float y, float *ox, float *oy)
{
    *ox = m[0] * x + m[2] * y + m[4];
    *oy = m[1] * x + m[3] * y + m[5];
}

bool pdf_mat_invert(const float m[6], float out[6])
{
    float det = m[0] * m[3] - m[1] * m[2];
    if (det > -1e-9f && det < 1e-9f)
        return false;
    float inv = 1.0f / det;
    out[0] = m[3] * inv;
    out[1] = -m[1] * inv;
    out[2] = -m[2] * inv;
    out[3] = m[0] * inv;
    out[4] = (m[2] * m[5] - m[3] * m[4]) * inv;
    out[5] = (m[1] * m[4] - m[0] * m[5]) * inv;
    return true;
}

// --- paths ----------------------------------------------------------------

void pdf_path_free(pdf_path_t *p)
{
    free(p->pts);
    free(p->sub);
    memset(p, 0, sizeof(*p));
}

void pdf_path_clear(pdf_path_t *p)
{
    p->npts = 0;
    p->nsub = 0;
}

bool pdf_path_subpath(pdf_path_t *p)
{
    if (p->nsub == p->sub_cap) {
        int cap = p->sub_cap ? p->sub_cap * 2 : 16;
        int *n = realloc(p->sub, (size_t)cap * sizeof(*n));
        if (!n)
            return false;
        p->sub = n;
        p->sub_cap = cap;
    }
    p->sub[p->nsub++] = 0;
    return true;
}

bool pdf_path_point(pdf_path_t *p, float x, float y)
{
    if (!p->nsub && !pdf_path_subpath(p))
        return false;
    if (p->npts == p->cap) {
        int cap = p->cap ? p->cap * 2 : 64;
        pdf_pt_t *n = realloc(p->pts, (size_t)cap * sizeof(*n));
        if (!n)
            return false;
        p->pts = n;
        p->cap = cap;
    }
    p->pts[p->npts].x = x;
    p->pts[p->npts].y = y;
    p->npts++;
    p->sub[p->nsub - 1]++;
    return true;
}

// --- display list ---------------------------------------------------------

pdf_op_t *pdf_render_push(pdf_render_t *r, uint8_t type)
{
    if (r->nops >= PDF_MAX_OPS)
        return NULL;
    if (r->nops == r->cap) {
        int cap = r->cap ? r->cap * 2 : 32;
        pdf_op_t *n = realloc(r->ops, (size_t)cap * sizeof(*n));
        if (!n) {
            r->error_stage = "pdf-display-list-memory";
            return NULL;
        }
        r->ops = n;
        r->cap = cap;
    }
    pdf_op_t *op = &r->ops[r->nops++];
    memset(op, 0, sizeof(*op));
    op->type = type;
    memcpy(op->clip, r->gs.clip, sizeof(op->clip));
    return op;
}

void pdf_render_free(pdf_render_t *r)
{
    for (int i = 0; i < r->nops; i++) {
        pdf_path_free(&r->ops[i].path);
        free(r->ops[i].img.data);
        free(r->ops[i].alpha);
    }
    free(r->ops);
    pdf_path_free(&r->cur);
    memset(r, 0, sizeof(*r));
}

// --- content stream tokens -----------------------------------------------

enum { TK_END = 0, TK_NUM, TK_NAME, TK_STR, TK_ARR, TK_DICT, TK_OP };

typedef struct {
    const uint8_t *buf;
    size_t len, pos;
} cs_t;

static void cs_skip_ws(cs_t *cs)
{
    while (cs->pos < cs->len) {
        uint8_t c = cs->buf[cs->pos];
        if (c == '%') {
            while (cs->pos < cs->len && cs->buf[cs->pos] != '\n' && cs->buf[cs->pos] != '\r')
                cs->pos++;
        } else if (pdf_is_ws(c)) {
            cs->pos++;
        } else {
            return;
        }
    }
}

static bool cs_is_delim(uint8_t c)
{
    return pdf_is_delim(c);
}

// Decodes a literal or hex string into a fresh buffer (caller frees it).
static uint8_t *cs_string(cs_t *cs, size_t *out_len)
{
    pdf_buf_t b;
    pdf_buf_init(&b, 1u << 20);
    if (cs->buf[cs->pos] == '(') {
        cs->pos++;
        int depth = 1;
        while (cs->pos < cs->len) {
            uint8_t c = cs->buf[cs->pos++];
            if (c == '\\') {
                if (cs->pos >= cs->len)
                    break;
                uint8_t e = cs->buf[cs->pos++];
                switch (e) {
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case '(': case ')': case '\\': c = e; break;
                case '\r':
                    if (cs->pos < cs->len && cs->buf[cs->pos] == '\n')
                        cs->pos++;
                    continue;
                case '\n':
                    continue;
                default:
                    if (e >= '0' && e <= '7') {
                        int v = e - '0';
                        for (int k = 0; k < 2 && cs->pos < cs->len; k++) {
                            uint8_t d = cs->buf[cs->pos];
                            if (d < '0' || d > '7')
                                break;
                            v = v * 8 + (d - '0');
                            cs->pos++;
                        }
                        c = (uint8_t)v;
                    } else {
                        c = e;
                    }
                    break;
                }
            } else if (c == '(') {
                depth++;
            } else if (c == ')') {
                if (--depth == 0)
                    break;
            }
            if (!pdf_buf_put(&b, c))
                break;
        }
    } else {
        cs->pos++;                              // '<'
        int hi = -1;
        while (cs->pos < cs->len) {
            uint8_t c = cs->buf[cs->pos++];
            if (c == '>')
                break;
            int v;
            if (c >= '0' && c <= '9')
                v = c - '0';
            else if (c >= 'a' && c <= 'f')
                v = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F')
                v = c - 'A' + 10;
            else
                continue;
            if (hi < 0) {
                hi = v;
            } else {
                if (!pdf_buf_put(&b, (uint8_t)((hi << 4) | v)))
                    break;
                hi = -1;
            }
        }
        if (hi >= 0 && !pdf_buf_put(&b, (uint8_t)(hi << 4))) {
            free(b.p);
            return NULL;
        }
    }
    size_t n = 0;
    uint8_t *p = pdf_buf_finish(&b, &n);
    *out_len = n;
    return p;
}

static int cs_next(cs_t *cs, int *kind, double *num, const uint8_t **p, size_t *len,
                   uint8_t **owned, size_t *arr_start, size_t *arr_end)
{
    cs_skip_ws(cs);
    *owned = NULL;
    *p = NULL;
    *len = 0;
    if (cs->pos >= cs->len) {
        *kind = TK_END;
        return 0;
    }
    uint8_t c = cs->buf[cs->pos];

    if (c == '/') {
        cs->pos++;
        size_t start = cs->pos;
        while (cs->pos < cs->len && !pdf_is_ws(cs->buf[cs->pos]) && !cs_is_delim(cs->buf[cs->pos]))
            cs->pos++;
        *kind = TK_NAME;
        *p = cs->buf + start;
        *len = cs->pos - start;
        return 1;
    }
    if (c == '(' || c == '<') {
        if (c == '<' && cs->pos + 1 < cs->len && cs->buf[cs->pos + 1] == '<') {
            // dictionary: skip it, the value is not needed by any operator here
            int depth = 0;
            size_t start = cs->pos;
            while (cs->pos + 1 < cs->len) {
                if (cs->buf[cs->pos] == '<' && cs->buf[cs->pos + 1] == '<') {
                    depth++;
                    cs->pos += 2;
                } else if (cs->buf[cs->pos] == '>' && cs->buf[cs->pos + 1] == '>') {
                    cs->pos += 2;
                    if (--depth == 0)
                        break;
                } else {
                    cs->pos++;
                }
            }
            *kind = TK_DICT;
            *arr_start = start;
            *arr_end = cs->pos;
            return 1;
        }
        *kind = TK_STR;
        *owned = cs_string(cs, len);
        return *owned != NULL;
    }
    if (c == '[') {
        int depth = 0;
        size_t start = cs->pos;
        while (cs->pos < cs->len) {
            uint8_t d = cs->buf[cs->pos];
            if (d == '(') {
                int sub = 1;
                cs->pos++;
                while (cs->pos < cs->len && sub) {
                    if (cs->buf[cs->pos] == '\\')
                        cs->pos++;
                    else if (cs->buf[cs->pos] == '(')
                        sub++;
                    else if (cs->buf[cs->pos] == ')')
                        sub--;
                    cs->pos++;
                }
                continue;
            }
            if (d == '[')
                depth++;
            else if (d == ']') {
                cs->pos++;
                if (--depth == 0)
                    break;
                continue;
            }
            cs->pos++;
        }
        *kind = TK_ARR;
        *arr_start = start + 1;
        *arr_end = cs->pos ? cs->pos - 1 : 0;
        return 1;
    }
    if (c == ']' || c == '>' || c == ')' || c == '}') {
        cs->pos++;
        *kind = TK_END;
        return 1;
    }
    if (c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9')) {
        size_t start = cs->pos;
        double v = 0;
        bool neg = false;
        if (c == '+' || c == '-') {
            neg = c == '-';
            cs->pos++;
        }
        bool any = false;
        while (cs->pos < cs->len && cs->buf[cs->pos] >= '0' && cs->buf[cs->pos] <= '9') {
            v = v * 10 + (cs->buf[cs->pos++] - '0');
            any = true;
        }
        if (cs->pos < cs->len && cs->buf[cs->pos] == '.') {
            cs->pos++;
            double scale = 0.1;
            while (cs->pos < cs->len && cs->buf[cs->pos] >= '0' && cs->buf[cs->pos] <= '9') {
                v += (cs->buf[cs->pos++] - '0') * scale;
                scale /= 10;
                any = true;
            }
        }
        if (!any) {
            cs->pos = start;
            return 0;
        }
        *kind = TK_NUM;
        *num = neg ? -v : v;
        return 1;
    }

    size_t start = cs->pos;
    while (cs->pos < cs->len && !pdf_is_ws(cs->buf[cs->pos]) && !cs_is_delim(cs->buf[cs->pos]))
        cs->pos++;
    *kind = TK_OP;
    *p = cs->buf + start;
    *len = cs->pos - start;
    return 1;
}

// --- operands -------------------------------------------------------------

enum { OPK_NUM = 0, OPK_NAME, OPK_STR, OPK_ARR, OPK_DICT };

typedef struct {
    uint8_t kind;
    double num;
    const uint8_t *p;
    size_t len;
    uint8_t *owned;
    size_t arr_start, arr_end;
} operand_t;

#define MAX_OPERANDS 32

static void operands_clear(operand_t *ops, int *n)
{
    for (int i = 0; i < *n; i++)
        free(ops[i].owned);
    *n = 0;
}

static double op_num(const operand_t *ops, int n, int i, double def)
{
    return (i < n && ops[i].kind == OPK_NUM) ? ops[i].num : def;
}

// --- colour ---------------------------------------------------------------

static void cmyk_to_rgb(double c, double m, double y, double k, uint8_t out[3])
{
    out[0] = (uint8_t)(255.0 * (1 - c) * (1 - k) + 0.5);
    out[1] = (uint8_t)(255.0 * (1 - m) * (1 - k) + 0.5);
    out[2] = (uint8_t)(255.0 * (1 - y) * (1 - k) + 0.5);
}

// Resolves a colour space name to a component count; unknown spaces fall back
// to the number of operands a colour operator was given.
static int colorspace_components(pdf_render_t *r, pdf_obj_t *cs)
{
    cs = pdf_resolve(r->doc, cs);
    if (!cs)
        return 0;
    if (cs->type == PDF_T_NAME) {
        const char *n = pdf_obj_name(cs);
        if (!strcmp(n, "DeviceGray") || !strcmp(n, "CalGray") || !strcmp(n, "G"))
            return 1;
        if (!strcmp(n, "DeviceRGB") || !strcmp(n, "CalRGB") || !strcmp(n, "RGB"))
            return 3;
        if (!strcmp(n, "DeviceCMYK") || !strcmp(n, "CMYK"))
            return 4;
        return 0;
    }
    if (cs->type == PDF_T_ARRAY && cs->u.arr.n >= 1) {
        pdf_obj_t *base = pdf_resolve(r->doc, cs->u.arr.v[0]);
        const char *n = pdf_obj_name(base);
        if (!strcmp(n, "ICCBased")) {
            pdf_obj_t *s = cs->u.arr.n > 1 ? pdf_resolve(r->doc, cs->u.arr.v[1]) : NULL;
            if (s && s->type == PDF_T_STREAM)
                return (int)pdf_obj_num(r->doc, pdf_dict_get(r->doc, s->u.stream.dict, "N"), 3);
            return 3;
        }
        if (!strcmp(n, "Indexed") || !strcmp(n, "Separation") || !strcmp(n, "DeviceN"))
            return 1;
        if (!strcmp(n, "CalRGB") || !strcmp(n, "Lab"))
            return 3;
        if (!strcmp(n, "CalGray"))
            return 1;
        if (!strcmp(n, "Pattern"))
            return 0;
    }
    return 0;
}

static void set_colour(pdf_render_t *r, const operand_t *ops, int n, bool stroke, int ncomp_hint)
{
    uint8_t *dst = stroke ? r->gs.stroke : r->gs.fill;
    int count = n;
    for (int i = 0; i < n; i++)
        if (ops[i].kind != OPK_NUM)
            count = i;
    if (count <= 0)
        return;
    if (ncomp_hint == 1 && count == 1) {
        double g = op_num(ops, n, 0, 0);
        uint8_t v = (uint8_t)(g < 0 ? 0 : (g > 1 ? 255 : g * 255 + 0.5));
        dst[0] = dst[1] = dst[2] = v;
    } else if (ncomp_hint == 4 || count >= 4) {
        cmyk_to_rgb(op_num(ops, n, 0, 0), op_num(ops, n, 1, 0), op_num(ops, n, 2, 0),
                    op_num(ops, n, 3, 0), dst);
    } else if (count >= 3) {
        for (int i = 0; i < 3; i++) {
            double v = op_num(ops, n, i, 0);
            dst[i] = (uint8_t)(v < 0 ? 0 : (v > 1 ? 255 : v * 255 + 0.5));
        }
    } else if (count == 1) {
        double g = op_num(ops, n, 0, 0);
        uint8_t v = (uint8_t)(g < 0 ? 0 : (g > 1 ? 255 : g * 255 + 0.5));
        dst[0] = dst[1] = dst[2] = v;
    }
}

// --- path construction ----------------------------------------------------

static void path_move(pdf_render_t *r, float x, float y)
{
    if (!isfinite(x) || !isfinite(y))
        return;
    float dx, dy;
    pdf_mat_apply(r->gs.ctm, x, y, &dx, &dy);
    if (!isfinite(dx) || !isfinite(dy))
        return;
    pdf_path_subpath(&r->cur);
    pdf_path_point(&r->cur, dx, dy);
    r->start.x = r->last.x = dx;
    r->start.y = r->last.y = dy;
    r->open = true;
}

static void path_line(pdf_render_t *r, float x, float y)
{
    if (!isfinite(x) || !isfinite(y))
        return;
    float dx, dy;
    pdf_mat_apply(r->gs.ctm, x, y, &dx, &dy);
    if (!isfinite(dx) || !isfinite(dy))
        return;
    if (!r->open) {
        path_move(r, x, y);
        return;
    }
    pdf_path_point(&r->cur, dx, dy);
    r->last.x = dx;
    r->last.y = dy;
}

static void path_curve(pdf_render_t *r, float x1, float y1, float x2, float y2, float x3, float y3)
{
    if (!isfinite(x1) || !isfinite(y1) || !isfinite(x2) || !isfinite(y2) || !isfinite(x3) || !isfinite(y3))
        return;
    float ax, ay, bx, by, cx, cy, p0x, p0y;
    pdf_mat_apply(r->gs.ctm, x1, y1, &ax, &ay);
    pdf_mat_apply(r->gs.ctm, x2, y2, &bx, &by);
    pdf_mat_apply(r->gs.ctm, x3, y3, &cx, &cy);
    p0x = r->last.x;
    p0y = r->last.y;
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(bx) || !isfinite(by) ||
        !isfinite(cx) || !isfinite(cy) || !isfinite(p0x) || !isfinite(p0y))
        return;

    float len = fabsf(ax - p0x) + fabsf(ay - p0y) + fabsf(bx - ax) + fabsf(by - ay) +
                fabsf(cx - bx) + fabsf(cy - by);
    int steps = (int)(len / 3.0f);
    if (steps < 4)
        steps = 4;
    if (steps > 32)
        steps = 32;
    for (int i = 1; i <= steps; i++) {
        float t = (float)i / (float)steps;
        float u = 1.0f - t;
        float px = u * u * u * p0x + 3 * u * u * t * ax + 3 * u * t * t * bx + t * t * t * cx;
        float py = u * u * u * p0y + 3 * u * u * t * ay + 3 * u * t * t * by + t * t * t * cy;
        pdf_path_point(&r->cur, px, py);
    }
    r->last.x = cx;
    r->last.y = cy;
}

static void path_close(pdf_render_t *r)
{
    if (!r->open)
        return;
    if (r->cur.npts && r->cur.nsub) {
        // make the subpath explicitly closed
        pdf_path_point(&r->cur, r->start.x, r->start.y);
        r->cur.sub[r->cur.nsub - 1] = -r->cur.sub[r->cur.nsub - 1];   // negative marks a closed run
    }
    r->last = r->start;
    r->open = false;
}

static void path_rect(pdf_render_t *r, float x, float y, float w, float h)
{
    path_move(r, x, y);
    path_line(r, x + w, y);
    path_line(r, x + w, y + h);
    path_line(r, x, y + h);
    path_close(r);
    r->open = false;
}

// --- emitting ops ---------------------------------------------------------

static bool path_bbox(const pdf_path_t *p, float out[4])
{
    if (!p->npts)
        return false;
    out[0] = out[2] = p->pts[0].x;
    out[1] = out[3] = p->pts[0].y;
    for (int i = 1; i < p->npts; i++) {
        if (p->pts[i].x < out[0])
            out[0] = p->pts[i].x;
        if (p->pts[i].x > out[2])
            out[2] = p->pts[i].x;
        if (p->pts[i].y < out[1])
            out[1] = p->pts[i].y;
        if (p->pts[i].y > out[3])
            out[3] = p->pts[i].y;
    }
    return true;
}

static bool path_copy(pdf_path_t *dst, const pdf_path_t *src)
{
    memset(dst, 0, sizeof(*dst));
    if (!src->npts)
        return true;
    dst->pts = malloc((size_t)src->npts * sizeof(*dst->pts));
    dst->sub = malloc((size_t)src->nsub * sizeof(*dst->sub));
    if (!dst->pts || !dst->sub) {
        pdf_path_free(dst);
        return false;
    }
    memcpy(dst->pts, src->pts, (size_t)src->npts * sizeof(*dst->pts));
    memcpy(dst->sub, src->sub, (size_t)src->nsub * sizeof(*dst->sub));
    dst->npts = dst->cap = src->npts;
    dst->nsub = dst->sub_cap = src->nsub;
    return true;
}

// Turns the current path into a stroked outline: one quad per segment plus a
// small polygon at every joint, all wound the same way so a nonzero fill of
// the result is their union.
static bool stroke_path(pdf_render_t *r, pdf_path_t *out)
{
    memset(out, 0, sizeof(*out));
    float lw = r->gs.line_width;
    float det = r->gs.ctm[0] * r->gs.ctm[3] - r->gs.ctm[1] * r->gs.ctm[2];
    float scale = (float)sqrt(det < 0 ? -det : det);
    float hw = lw * scale * 0.5f;
    if (hw < 0.35f)
        hw = 0.35f;                      // hairlines still have to be visible

    int base = 0;
    for (int s = 0; s < r->cur.nsub; s++) {
        int count = r->cur.sub[s];
        bool closed = count < 0;
        if (count < 0)
            count = -count;
        const pdf_pt_t *pts = r->cur.pts + base;
        base += count;
        if (count < 2)
            continue;

        for (int i = 0; i + 1 < count; i++) {
            float x0 = pts[i].x, y0 = pts[i].y, x1 = pts[i + 1].x, y1 = pts[i + 1].y;
            float dx = x1 - x0, dy = y1 - y0;
            float len = (float)sqrt(dx * dx + dy * dy);
            if (len < 1e-4f)
                continue;
            float nx = -dy / len * hw, ny = dx / len * hw;
            pdf_path_subpath(out);
            pdf_path_point(out, x0 + nx, y0 + ny);
            pdf_path_point(out, x1 + nx, y1 + ny);
            pdf_path_point(out, x1 - nx, y1 - ny);
            pdf_path_point(out, x0 - nx, y0 - ny);
            pdf_path_point(out, x0 + nx, y0 + ny);
            out->sub[out->nsub - 1] = -out->sub[out->nsub - 1];
        }

        // joints and caps: a small regular polygon of the stroke radius
        int from = closed ? 0 : 0;
        int to = closed ? count : count;
        for (int i = from; i < to; i++) {
            bool is_end = !closed && (i == 0 || i == count - 1);
            if (is_end && r->gs.line_cap == 0)
                continue;                // butt cap
            pdf_path_subpath(out);
            for (int k = 0; k < 8; k++) {
                float a = (float)k * 0.7853981634f;
                pdf_path_point(out, pts[i].x + hw * (float)cos(a), pts[i].y + hw * (float)sin(a));
            }
            out->sub[out->nsub - 1] = -out->sub[out->nsub - 1];
        }
    }
    return true;
}

static int emit_fill(pdf_render_t *r, const pdf_path_t *path, const uint8_t colour[3], bool evenodd)
{
    float bbox[4];
    if (!path_bbox(path, bbox))
        return PDF_OK;
    size_t bytes = (size_t)path->npts * sizeof(pdf_pt_t) + (size_t)path->nsub * sizeof(int);
    if (bytes > PDF_DISPLAY_MEM || r->mem > PDF_DISPLAY_MEM - bytes)
        return PDF_ERR_MEMORY;
    pdf_op_t *op = pdf_render_push(r, PDF_OP_FILL);
    if (!op)
        return PDF_ERR_MEMORY;
    op->evenodd = evenodd;
    op->r = colour[0];
    op->g = colour[1];
    op->b = colour[2];
    memcpy(op->bbox, bbox, sizeof(bbox));
    if (!path_copy(&op->path, path)) {
        r->nops--;
        return PDF_ERR_MEMORY;
    }
    r->mem += bytes;
    return PDF_OK;
}

int pdf_render_emit_fill(pdf_render_t *r, const pdf_path_t *path, const uint8_t colour[3], bool evenodd)
{
    return emit_fill(r, path, colour, evenodd);
}

int pdf_render_take_fill(pdf_render_t *r, pdf_path_t *path, const uint8_t colour[3], bool evenodd)
{
    float bbox[4];
    if (!path_bbox(path, bbox)) {
        pdf_path_free(path);
        return PDF_OK;
    }
    size_t bytes = (size_t)path->npts * sizeof(pdf_pt_t) + (size_t)path->nsub * sizeof(int);
    if (bytes > PDF_DISPLAY_MEM || r->mem > PDF_DISPLAY_MEM - bytes) {
        pdf_path_free(path);
        return PDF_ERR_MEMORY;
    }
    pdf_op_t *op = pdf_render_push(r, PDF_OP_FILL);
    if (!op) {
        pdf_path_free(path);
        return PDF_ERR_MEMORY;
    }
    op->evenodd = evenodd;
    op->r = colour[0];
    op->g = colour[1];
    op->b = colour[2];
    memcpy(op->bbox, bbox, sizeof(bbox));
    op->path = *path;
    memset(path, 0, sizeof(*path));
    r->mem += bytes;
    return PDF_OK;
}

static int paint(pdf_render_t *r, bool fill, bool stroke, bool evenodd)
{
    int st = PDF_OK;
    if (fill)
        st = emit_fill(r, &r->cur, r->gs.fill, evenodd);
    if (st == PDF_OK && stroke) {
        pdf_path_t outline;
        if (stroke_path(r, &outline)) {
            st = emit_fill(r, &outline, r->gs.stroke, false);
            pdf_path_free(&outline);
        }
    }
    if (r->clip_rule) {
        // A clip request narrows the clip to the bounding box of the path:
        // exact for the rectangles that make up almost every real clip.
        float bbox[4];
        if (path_bbox(&r->cur, bbox)) {
            if (bbox[0] > r->gs.clip[0])
                r->gs.clip[0] = bbox[0];
            if (bbox[1] > r->gs.clip[1])
                r->gs.clip[1] = bbox[1];
            if (bbox[2] < r->gs.clip[2])
                r->gs.clip[2] = bbox[2];
            if (bbox[3] < r->gs.clip[3])
                r->gs.clip[3] = bbox[3];
            if (r->gs.clip[0] > r->gs.clip[2] || r->gs.clip[1] > r->gs.clip[3]) {
                r->gs.clip[0] = r->gs.clip[1] = 0;
                r->gs.clip[2] = r->gs.clip[3] = 0;
            }
        }
        r->clip_rule = 0;
    }
    pdf_path_clear(&r->cur);
    r->open = false;
    return st;
}

// --- text -----------------------------------------------------------------

// --- resources ------------------------------------------------------------

static pdf_obj_t *resource_lookup(pdf_render_t *r, const char *category, const operand_t *name)
{
    pdf_obj_t *res = r->gs.resources;
    if (!res)
        return NULL;
    pdf_obj_t *cat = pdf_resolve(r->doc, pdf_dict_get(r->doc, res, category));
    if (!cat || cat->type != PDF_T_DICT)
        return NULL;
    for (int i = 0; i < cat->u.dict.n; i++) {
        if (cat->u.dict.kv[i].key_len == name->len &&
            !memcmp(cat->u.dict.kv[i].key, name->p, name->len))
            return cat->u.dict.kv[i].val;
    }
    return NULL;
}

// --- interpreter ----------------------------------------------------------

static int interpret(pdf_render_t *r, const uint8_t *buf, size_t len, int depth);

static int do_xobject(pdf_render_t *r, const operand_t *name, int depth)
{
    pdf_obj_t *xo = resource_lookup(r, "XObject", name);
    if (!xo)
        return PDF_OK;
    pdf_obj_t *obj = pdf_resolve(r->doc, xo);
    if (!obj || obj->type != PDF_T_STREAM)
        return PDF_OK;
    pdf_obj_t *d = obj->u.stream.dict;
    pdf_obj_t *sub = pdf_resolve(r->doc, pdf_dict_get(r->doc, d, "Subtype"));

    if (pdf_name_is(sub, "Image")) {
        pdf_obj_t *im = pdf_dict_get(r->doc, d, "ImageMask");
        bool mask = im && pdf_resolve(r->doc, im) && pdf_resolve(r->doc, im)->type == PDF_T_BOOL &&
                    pdf_resolve(r->doc, im)->u.b;
        int iw = (int)pdf_obj_num(r->doc, pdf_dict_get(r->doc, d, "Width"), 0);
        int ih = (int)pdf_obj_num(r->doc, pdf_dict_get(r->doc, d, "Height"), 0);
        if (iw <= 0 || ih <= 0)
            return PDF_OK;

        // image space (unit square, y down) -> device
        float dev[6];
        pdf_mat_identity(dev);
        dev[0] = 1.0f / (float)iw;
        dev[3] = -1.0f / (float)ih;
        dev[5] = 1.0f;
        mat_mul(r->gs.ctm, dev, dev);

        float p0x, p0y, p1x, p1y;
        pdf_mat_apply(dev, 0, 0, &p0x, &p0y);
        pdf_mat_apply(dev, (float)iw, (float)ih, &p1x, &p1y);
        if (!isfinite(p0x) || !isfinite(p0y) || !isfinite(p1x) || !isfinite(p1y))
            return PDF_OK;
        float bbox[4] = {p0x < p1x ? p0x : p1x, p0y < p1y ? p0y : p1y,
                         p0x > p1x ? p0x : p1x, p0y > p1y ? p0y : p1y};

        pdf_op_t *op = pdf_render_push(r, PDF_OP_IMAGE);
        if (!op)
            return PDF_ERR_MEMORY;
        memcpy(op->bbox, bbox, sizeof(bbox));
        op->r = r->gs.fill[0];
        op->g = r->gs.fill[1];
        op->b = r->gs.fill[2];
        op->stencil = mask;

        float span_w = bbox[2] - bbox[0], span_h = bbox[3] - bbox[1];
        int need_w = (span_w > 0.0f && span_w < 1e6f) ? (int)span_w + 1 : 1000000;
        int need_h = (span_h > 0.0f && span_h < 1e6f) ? (int)span_h + 1 : 1000000;
        int st = pdf_image_prepare(r, obj, dev, need_w, need_h, op);
        if (st != PDF_OK) {
            r->nops--;                  // never turn an unreadable image into a white page
            return st;
        }
        return PDF_OK;
    }

    if (pdf_name_is(sub, "Form") && depth < 8) {
        pdf_gstate_t saved = r->gs;
        pdf_obj_t *m = pdf_resolve(r->doc, pdf_dict_get(r->doc, d, "Matrix"));
        if (m && m->type == PDF_T_ARRAY && m->u.arr.n >= 6) {
            float fm[6];
            for (int i = 0; i < 6; i++)
                fm[i] = (float)pdf_obj_num(r->doc, m->u.arr.v[i], i == 0 || i == 3 ? 1 : 0);
            mat_mul(r->gs.ctm, fm, r->gs.ctm);
        }
        pdf_obj_t *bbox = pdf_resolve(r->doc, pdf_dict_get(r->doc, d, "BBox"));
        if (bbox && bbox->type == PDF_T_ARRAY && bbox->u.arr.n >= 4) {
            double b[4];
            for (int i = 0; i < 4; i++)
                b[i] = pdf_obj_num(r->doc, bbox->u.arr.v[i], 0);
            float x0, y0, x1, y1;
            pdf_mat_apply(r->gs.ctm, (float)b[0], (float)b[1], &x0, &y0);
            pdf_mat_apply(r->gs.ctm, (float)b[2], (float)b[3], &x1, &y1);
            float c[4] = {x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, x0 > x1 ? x0 : x1, y0 > y1 ? y0 : y1};
            for (int i = 0; i < 4; i++)
                if (i < 2 ? c[i] > r->gs.clip[i] : c[i] < r->gs.clip[i])
                    r->gs.clip[i] = c[i];
        }
        pdf_obj_t *res = pdf_dict_get(r->doc, d, "Resources");
        if (res)
            r->gs.resources = pdf_resolve(r->doc, res);

        const uint8_t *content = NULL;
        size_t clen = 0;
        int st = pdf_stream_data(r->doc, obj, &content, &clen);
        if (st == PDF_OK)
            st = interpret(r, content, clen, depth + 1);
        else if (st == PDF_ERR_MEMORY)
            r->error_stage = "pdf-form-memory";
        pdf_stream_release(r->doc, obj);
        r->gs = saved;
        return st;
    }
    return PDF_OK;
}

static int do_inline_image(pdf_render_t *r, cs_t *cs, int depth)
{
    (void)depth;
    // collect the key/value pairs up to ID
    char key[64] = {0};
    size_t klen = 0;
    int width = 0, height = 0, bpc = 8, comps = 1;
    bool has_bpc = false, mask = false, jpeg = false, filtered = false, reverse_decode = false;
    size_t data_start = 0;

    for (;;) {
        cs_skip_ws(cs);
        if (cs->pos >= cs->len)
            return PDF_OK;
        if (!key[0] && cs->buf[cs->pos] == '/') {
            cs->pos++;
            size_t start = cs->pos;
            while (cs->pos < cs->len && !pdf_is_ws(cs->buf[cs->pos]) && !cs_is_delim(cs->buf[cs->pos]))
                cs->pos++;
            klen = cs->pos - start;
            if (klen >= sizeof(key))
                klen = sizeof(key) - 1;
            memcpy(key, cs->buf + start, klen);
            key[klen] = 0;
            continue;
        }
        if (cs->pos + 2 <= cs->len && !memcmp(cs->buf + cs->pos, "ID", 2) &&
            (cs->pos + 2 == cs->len || pdf_is_ws(cs->buf[cs->pos + 2]))) {
            cs->pos += 2;
            if (cs->pos < cs->len)
                cs->pos++;                       // the single whitespace after ID
            data_start = cs->pos;
            break;
        }
        // a value: number, name, keyword (true/false), array or string
        int kind;
        double num = 0;
        const uint8_t *p = NULL;
        size_t len = 0;
        uint8_t *owned = NULL;
        size_t as = 0, ae = 0;
        if (!cs_next(cs, &kind, &num, &p, &len, &owned, &as, &ae)) {
            cs->pos++;
            key[0] = 0;
            continue;
        }
        free(owned);
        if (!strcmp(key, "F") || !strcmp(key, "Filter"))
            filtered = true;
        if (kind == TK_NUM) {
            int iv = (num >= -1e8 && num <= 1e8) ? (int)num : -1;
            if (!strcmp(key, "W") || !strcmp(key, "Width"))
                width = iv;
            else if (!strcmp(key, "H") || !strcmp(key, "Height"))
                height = iv;
            else if (!strcmp(key, "BPC") || !strcmp(key, "BitsPerComponent")) {
                bpc = iv;
                has_bpc = true;
            }
        } else if (kind == TK_NAME || kind == TK_OP) {
            if (!strcmp(key, "IM") || !strcmp(key, "ImageMask")) {
                mask = len == 4 && !memcmp(p, "true", 4);
            } else if (kind == TK_NAME && (!strcmp(key, "F") || !strcmp(key, "Filter"))) {
                jpeg = (len == 3 && !memcmp(p, "DCT", 3)) || (len == 9 && !memcmp(p, "DCTDecode", 9));
            } else if (kind == TK_NAME && (!strcmp(key, "CS") || !strcmp(key, "ColorSpace"))) {
                if ((len == 1 && p[0] == 'G') || (len == 10 && !memcmp(p, "DeviceGray", 10)))
                    comps = 1;
                else if ((len == 3 && !memcmp(p, "RGB", 3)) || (len == 9 && !memcmp(p, "DeviceRGB", 9)))
                    comps = 3;
                else if ((len == 4 && !memcmp(p, "CMYK", 4)) || (len == 10 && !memcmp(p, "DeviceCMYK", 10)))
                    comps = 4;
            }
        } else if (kind == TK_ARR && (!strcmp(key, "D") || !strcmp(key, "Decode"))) {
            cs_t sub = {.buf = cs->buf, .len = ae, .pos = as};
            int k0 = 0, k1 = 0;
            double d0 = 0, d1 = 1;
            const uint8_t *sp = NULL;
            size_t sl = 0, sas = 0, sae = 0;
            uint8_t *so0 = NULL, *so1 = NULL;
            bool ok0 = cs_next(&sub, &k0, &d0, &sp, &sl, &so0, &sas, &sae) != 0;
            bool ok1 = ok0 && cs_next(&sub, &k1, &d1, &sp, &sl, &so1, &sas, &sae) != 0;
            free(so0);
            free(so1);
            if (ok0 && ok1 && k0 == TK_NUM && k1 == TK_NUM && d0 == 1.0 && d1 == 0.0)
                reverse_decode = true;
        }
        key[0] = 0;
    }
    if (mask) {
        comps = 1;
        if (!has_bpc)
            bpc = 1;
    }

    // In an unfiltered image even " EI " and a trailing CR are pixel data.
    // Use the byte-aligned row size before looking for the separator.
    if (width > 32767 || height > 32767)
        return PDF_ERR_FORMAT;
    size_t end = data_start;
    size_t raw_len = 0;
    if (!filtered && width > 0 && height > 0 && (bpc == 1 || bpc == 2 || bpc == 4 || bpc == 8)) {
        uint64_t row = ((uint64_t)width * comps * bpc + 7u) / 8u;
        uint64_t bytes = row * height;
        if (bytes > cs->len - data_start)
            return PDF_ERR_FORMAT;
        raw_len = (size_t)bytes;
        end += raw_len;
        if (end == cs->len || !pdf_is_ws(cs->buf[end]))
            return PDF_ERR_FORMAT;
        while (end < cs->len && pdf_is_ws(cs->buf[end]))
            end++;
        if (cs->len - end < 2)
            return PDF_ERR_FORMAT;
    }
    while (end + 1 < cs->len) {
        if (cs->buf[end] == 'E' && cs->buf[end + 1] == 'I' && end > data_start &&
            pdf_is_ws(cs->buf[end - 1]) &&
            (end + 2 >= cs->len || pdf_is_ws(cs->buf[end + 2]) || cs_is_delim(cs->buf[end + 2])))
            break;
        if (raw_len)
            return PDF_ERR_FORMAT;
        end++;
    }
    if (end + 1 >= cs->len)
        end = cs->len;
    size_t data_len = end > data_start ? end - data_start : 0;
    if (raw_len) {
        data_len = raw_len;
    } else if (data_len && cs->buf[data_start + data_len - 1] == '\n') {
        data_len--;
        if (data_len && cs->buf[data_start + data_len - 1] == '\r')
            data_len--;
    } else if (data_len && pdf_is_ws(cs->buf[data_start + data_len - 1])) {
        data_len--;
    }
    cs->pos = end + 2 <= cs->len ? end + 2 : cs->len;

    if (width <= 0 || height <= 0 || !data_len)
        return PDF_OK;
    float dev[6];
    pdf_mat_identity(dev);
    dev[0] = 1.0f / (float)width;
    dev[3] = -1.0f / (float)height;
    dev[5] = 1.0f;
    mat_mul(r->gs.ctm, dev, dev);

    float p0x, p0y, p1x, p1y;
    pdf_mat_apply(dev, 0, 0, &p0x, &p0y);
    pdf_mat_apply(dev, (float)width, (float)height, &p1x, &p1y);
    if (!isfinite(p0x) || !isfinite(p0y) || !isfinite(p1x) || !isfinite(p1y))
        return PDF_OK;
    float bbox[4] = {p0x < p1x ? p0x : p1x, p0y < p1y ? p0y : p1y,
                     p0x > p1x ? p0x : p1x, p0y > p1y ? p0y : p1y};

    pdf_op_t *op = pdf_render_push(r, PDF_OP_IMAGE);
    if (!op)
        return PDF_ERR_MEMORY;
    memcpy(op->bbox, bbox, sizeof(bbox));
    op->r = r->gs.fill[0];
    op->g = r->gs.fill[1];
    op->b = r->gs.fill[2];
    op->stencil = mask;

    float span_w = bbox[2] - bbox[0], span_h = bbox[3] - bbox[1];
    int need_w = (span_w > 0.0f && span_w < 1e6f) ? (int)span_w + 1 : 1000000;
    int need_h = (span_h > 0.0f && span_h < 1e6f) ? (int)span_h + 1 : 1000000;

    int st;
    if (jpeg) {
        st = pdf_jpeg_decode_ex(cs->buf + data_start, data_len, need_w, need_h, 3u << 20,
                                r->color, r->tick, r->tick_user, &op->img);
        if (st == PDF_OK) {
            pdf_mat_invert(dev, op->m);
            if (op->img.width > 0 && op->img.height > 0) {
                // the decoder may have produced a reduced size
                float s[6] = {(float)op->img.width / (float)width, 0, 0,
                              (float)op->img.height / (float)height, 0, 0};
                float m[6];
                pdf_mat_mul(s, op->m, m);
                memcpy(op->m, m, sizeof(m));
            }
        }
    } else {
        if ((bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8) || (mask && bpc != 1)) {
            r->nops--;
            return PDF_ERR_UNSUPPORTED;
        }
        uint64_t row64 = ((uint64_t)width * (uint64_t)comps * (uint64_t)bpc + 7u) / 8u;
        uint64_t need64 = row64 * (uint64_t)height;
        if (row64 > SIZE_MAX || need64 > (uint64_t)data_len) {
            r->nops--;
            return PDF_ERR_FORMAT;
        }
        size_t row = (size_t)row64;
        int outc = (!mask && comps >= 3) ? 3 : 1;
        uint64_t px_bytes64 = (uint64_t)width * (uint64_t)height * (uint64_t)outc;
        if (px_bytes64 > PDF_DISPLAY_MEM || r->mem > PDF_DISPLAY_MEM - (size_t)px_bytes64) {
            r->nops--;
            return PDF_ERR_MEMORY;
        }
        size_t px_bytes = (size_t)px_bytes64;
        uint8_t *px = malloc(px_bytes);
        if (!px) {
            r->nops--;
            return PDF_ERR_MEMORY;
        }
        const unsigned maxval = (1u << bpc) - 1u;
        const bool invert = comps == 1 && (reverse_decode != mask);
        for (int y = 0; y < height; y++) {
            const uint8_t *src = cs->buf + data_start + (size_t)y * row;
            for (int x = 0; x < width; x++) {
                uint8_t vals[4] = {0, 0, 0, 0};
                if (bpc == 8) {
                    for (int c = 0; c < comps; c++)
                        vals[c] = src[(size_t)x * (size_t)comps + (size_t)c];
                } else {
                    for (int c = 0; c < comps; c++) {
                        size_t bit = ((size_t)x * (size_t)comps + (size_t)c) * (size_t)bpc;
                        unsigned v = (src[bit >> 3] >> (8 - (int)(bit & 7u) - bpc)) & maxval;
                        vals[c] = (uint8_t)(v * 255u / maxval);
                    }
                }
                uint8_t *o = px + ((size_t)y * (size_t)width + (size_t)x) * (size_t)outc;
                if (comps == 4 && outc == 3) {
                    for (int c = 0; c < 3; c++)
                        o[c] = (uint8_t)(((255 - vals[c]) * (255 - vals[3]) + 127) / 255);
                } else if (outc == 3) {
                    o[0] = vals[0];
                    o[1] = vals[1];
                    o[2] = vals[2];
                } else {
                    o[0] = invert ? (uint8_t)(255 - vals[0]) : vals[0];
                }
            }
        }
        op->img.width = width;
        op->img.height = height;
        op->img.comps = outc;
        op->img.data = px;
        r->mem += px_bytes;
        pdf_mat_invert(dev, op->m);
        st = PDF_OK;
    }
    if (st != PDF_OK) {
        r->nops--;
        return st;
    }
    return PDF_OK;
}

// Calls the optional hook every PDF_TICK_TOKENS tokens; true = stop.
bool pdf_render_ticked(pdf_render_t *r)
{
    if (!r->tick)
        return false;
    if (++r->tick_count < PDF_TICK_TOKENS)
        return false;
    r->tick_count = 0;
    return r->tick(r->tick_user) != 0;
}

static int interpret(pdf_render_t *r, const uint8_t *buf, size_t len, int depth)
{
    cs_t cs = {.buf = buf, .len = len, .pos = 0};
    operand_t ops[MAX_OPERANDS];
    int nops = 0;
    int status = PDF_OK;

    for (;;) {
        if (pdf_render_ticked(r)) {
            status = PDF_ERR_STOPPED;
            break;
        }
        int kind;
        double num = 0;
        const uint8_t *p = NULL;
        size_t tlen = 0;
        uint8_t *owned = NULL;
        size_t as = 0, ae = 0;
        if (!cs_next(&cs, &kind, &num, &p, &tlen, &owned, &as, &ae))
            break;
        if (kind == TK_END)
            continue;

        if (kind != TK_OP) {
            if (nops < MAX_OPERANDS) {
                ops[nops].kind = kind == TK_NUM ? OPK_NUM : (kind == TK_NAME ? OPK_NAME :
                                  (kind == TK_STR ? OPK_STR : (kind == TK_ARR ? OPK_ARR : OPK_DICT)));
                ops[nops].num = num;
                ops[nops].p = p;
                ops[nops].len = tlen;
                ops[nops].owned = owned;
                ops[nops].arr_start = as;
                ops[nops].arr_end = ae;
                nops++;
            } else {
                free(owned);
            }
            continue;
        }

        // an operator
        const char *op = (const char *)p;
        size_t oplen = tlen;
        bool handled = true;

#define IS(name) (oplen == strlen(name) && !memcmp(op, name, oplen))
        if (IS("q")) {
            if (r->depth < 32)
                r->stack[r->depth++] = r->gs;
        } else if (IS("Q")) {
            if (r->depth > 0)
                r->gs = r->stack[--r->depth];
        } else if (IS("cm")) {
            if (nops >= 6) {
                float m[6];
                bool ok = true;
                for (int i = 0; i < 6; i++) {
                    m[i] = (float)op_num(ops, nops, nops - 6 + i, i == 0 || i == 3 ? 1 : 0);
                    if (!isfinite(m[i]))
                        ok = false;
                }
                if (ok) {
                    float next[6];
                    mat_mul(r->gs.ctm, m, next);
                    for (int i = 0; i < 6; i++)
                        if (!isfinite(next[i]))
                            ok = false;
                    if (ok)
                        memcpy(r->gs.ctm, next, sizeof(next));
                }
            }
        } else if (IS("w")) {
            r->gs.line_width = (float)op_num(ops, nops, 0, 1);
        } else if (IS("J")) {
            r->gs.line_cap = (int)op_num(ops, nops, 0, 0);
        } else if (IS("j")) {
            r->gs.line_join = (int)op_num(ops, nops, 0, 0);
        } else if (IS("d")) {
            r->gs.ndash = 0;
            r->gs.dash_phase = (float)op_num(ops, nops, 1, 0);
            if (nops >= 1 && ops[0].kind == OPK_ARR) {
                cs_t sub = {.buf = buf, .len = len, .pos = ops[0].arr_start};
                for (;;) {
                    int k2;
                    double n2 = 0;
                    const uint8_t *p2 = NULL;
                    size_t l2 = 0;
                    uint8_t *o2 = NULL;
                    size_t s2 = 0, e2 = 0;
                    if (sub.pos >= ops[0].arr_end || !cs_next(&sub, &k2, &n2, &p2, &l2, &o2, &s2, &e2))
                        break;
                    free(o2);
                    if (k2 == TK_NUM && r->gs.ndash < 16)
                        r->gs.dash[r->gs.ndash++] = (float)n2;
                }
            }
        } else if (IS("m")) {
            path_move(r, (float)op_num(ops, nops, nops - 2, 0), (float)op_num(ops, nops, nops - 1, 0));
        } else if (IS("l")) {
            path_line(r, (float)op_num(ops, nops, nops - 2, 0), (float)op_num(ops, nops, nops - 1, 0));
        } else if (IS("c")) {
            if (nops >= 6)
                path_curve(r, (float)op_num(ops, nops, nops - 6, 0), (float)op_num(ops, nops, nops - 5, 0),
                           (float)op_num(ops, nops, nops - 4, 0), (float)op_num(ops, nops, nops - 3, 0),
                           (float)op_num(ops, nops, nops - 2, 0), (float)op_num(ops, nops, nops - 1, 0));
        } else if (IS("v")) {
            if (nops >= 4) {
                float x1 = r->last.x, y1 = r->last.y;
                // the first control point is the current point (device space),
                // so build the curve in user space instead
                float inv[6];
                if (pdf_mat_invert(r->gs.ctm, inv)) {
                    float ux, uy;
                    pdf_mat_apply(inv, x1, y1, &ux, &uy);
                    path_curve(r, ux, uy, (float)op_num(ops, nops, nops - 4, 0),
                               (float)op_num(ops, nops, nops - 3, 0),
                               (float)op_num(ops, nops, nops - 2, 0),
                               (float)op_num(ops, nops, nops - 1, 0));
                }
            }
        } else if (IS("y")) {
            if (nops >= 4) {
                float x3 = (float)op_num(ops, nops, nops - 2, 0);
                float y3 = (float)op_num(ops, nops, nops - 1, 0);
                path_curve(r, (float)op_num(ops, nops, nops - 4, 0), (float)op_num(ops, nops, nops - 3, 0),
                           x3, y3, x3, y3);
            }
        } else if (IS("h")) {
            path_close(r);
        } else if (IS("re")) {
            if (nops >= 4)
                path_rect(r, (float)op_num(ops, nops, nops - 4, 0), (float)op_num(ops, nops, nops - 3, 0),
                          (float)op_num(ops, nops, nops - 2, 0), (float)op_num(ops, nops, nops - 1, 0));
        } else if (IS("W")) {
            r->clip_rule = 1;
        } else if (IS("W*")) {
            r->clip_rule = 2;
        } else if (IS("n")) {
            status = paint(r, false, false, false);
        } else if (IS("f") || IS("F")) {
            status = paint(r, true, false, false);
        } else if (IS("f*")) {
            status = paint(r, true, false, true);
        } else if (IS("S")) {
            status = paint(r, false, true, false);
        } else if (IS("s")) {
            path_close(r);
            status = paint(r, false, true, false);
        } else if (IS("B")) {
            status = paint(r, true, true, false);
        } else if (IS("B*")) {
            status = paint(r, true, true, true);
        } else if (IS("b")) {
            path_close(r);
            status = paint(r, true, true, false);
        } else if (IS("b*")) {
            path_close(r);
            status = paint(r, true, true, true);
        } else if (IS("g") || IS("G")) {
            set_colour(r, ops, nops, IS("G"), 1);
        } else if (IS("rg") || IS("RG")) {
            set_colour(r, ops, nops, IS("RG"), 3);
        } else if (IS("k") || IS("K")) {
            set_colour(r, ops, nops, IS("K"), 4);
        } else if (IS("cs") || IS("CS") || IS("sc") || IS("SC") || IS("scn") || IS("SCN")) {
            bool stroke = IS("CS") || IS("SC") || IS("SCN");
            int ncomp = 0;
            if (IS("cs") || IS("CS")) {
                if (nops >= 1 && ops[nops - 1].kind == OPK_NAME) {
                    pdf_obj_t *res = r->gs.resources;
                    pdf_obj_t *csd = res ? pdf_resolve(r->doc, pdf_dict_get(r->doc, res, "ColorSpace")) : NULL;
                    if (csd && csd->type == PDF_T_DICT) {
                        for (int i = 0; i < csd->u.dict.n; i++)
                            if (csd->u.dict.kv[i].key_len == ops[nops - 1].len &&
                                !memcmp(csd->u.dict.kv[i].key, ops[nops - 1].p, ops[nops - 1].len))
                                ncomp = colorspace_components(r, csd->u.dict.kv[i].val);
                    }
                    if (!ncomp) {
                        const uint8_t *nm = ops[nops - 1].p;
                        size_t nl = ops[nops - 1].len;
                        if (nl == 1 && nm[0] == 'G')
                            ncomp = 1;
                        else if (nl == 3 && !memcmp(nm, "RGB", 3))
                            ncomp = 3;
                        else if (nl == 4 && !memcmp(nm, "CMYK", 4))
                            ncomp = 4;
                    }
                }
                if (ncomp == 0)
                    ncomp = 3;
                if (stroke)
                    r->stroke_comps = ncomp;
                else
                    r->fill_comps = ncomp;
            } else {
                ncomp = stroke ? r->stroke_comps : r->fill_comps;
                set_colour(r, ops, nops, stroke, ncomp ? ncomp : 3);
            }
        } else if (IS("BT")) {
            r->text_tm[0] = 1;
            r->text_tm[1] = 0;
            r->text_tm[2] = 0;
            r->text_tm[3] = 1;
            r->text_tm[4] = 0;
            r->text_tm[5] = 0;
            memcpy(r->text_tlm, r->text_tm, sizeof(r->text_tm));
        } else if (IS("ET")) {
            // nothing to do
        } else if (IS("Tc")) {
            r->gs.tc = (float)op_num(ops, nops, 0, 0);
        } else if (IS("Tw")) {
            r->gs.tw = (float)op_num(ops, nops, 0, 0);
        } else if (IS("Tz")) {
            r->gs.tz = (float)op_num(ops, nops, 0, 100);
        } else if (IS("TL")) {
            r->gs.tl = (float)op_num(ops, nops, 0, 0);
        } else if (IS("Ts")) {
            r->gs.ts = (float)op_num(ops, nops, 0, 0);
        } else if (IS("Tr")) {
            r->gs.tmode = (int)op_num(ops, nops, 0, 0);
        } else if (IS("Tf")) {
            if (nops >= 2) {
                r->gs.tfs = (float)op_num(ops, nops, 1, 12);
                pdf_obj_t *f = resource_lookup(r, "Font", &ops[nops - 2]);
                r->gs.font = f ? pdf_resolve(r->doc, f) : NULL;
            }
        } else if (IS("Td") || IS("TD")) {
            if (nops >= 2) {
                float tx = (float)op_num(ops, nops, nops - 2, 0);
                float ty = (float)op_num(ops, nops, nops - 1, 0);
                if (IS("TD"))
                    r->gs.tl = -ty;
                float t[6] = {1, 0, 0, 1, tx, ty};
                mat_mul(r->text_tlm, t, r->text_tlm);
                memcpy(r->text_tm, r->text_tlm, sizeof(r->text_tm));
            }
        } else if (IS("Tm")) {
            if (nops >= 6) {
                for (int i = 0; i < 6; i++)
                    r->text_tlm[i] = (float)op_num(ops, nops, nops - 6 + i, i == 0 || i == 3 ? 1 : 0);
                memcpy(r->text_tm, r->text_tlm, sizeof(r->text_tm));
            }
        } else if (IS("T*")) {
            float t[6] = {1, 0, 0, 1, 0, -r->gs.tl};
            mat_mul(r->text_tlm, t, r->text_tlm);
            memcpy(r->text_tm, r->text_tlm, sizeof(r->text_tm));
        } else if (IS("Tj") || IS("'") || IS("\"")) {
            if (IS("'") || IS("\"")) {
                float t[6] = {1, 0, 0, 1, 0, -r->gs.tl};
                mat_mul(r->text_tlm, t, r->text_tlm);
                memcpy(r->text_tm, r->text_tlm, sizeof(r->text_tm));
            }
            if (nops >= 1 && ops[nops - 1].kind == OPK_STR) {
                double adv = 0;
                status = pdf_font_show(r, ops[nops - 1].owned, ops[nops - 1].len, &adv);
                if (status == PDF_OK) {
                    float t[6] = {1, 0, 0, 1, (float)adv, 0};
                    mat_mul(r->text_tm, t, r->text_tm);
                }
            }
        } else if (IS("TJ")) {
            if (nops >= 1 && ops[nops - 1].kind == OPK_ARR) {
                cs_t sub = {.buf = buf, .len = len, .pos = ops[nops - 1].arr_start};
                for (;;) {
                    int k2;
                    double n2 = 0;
                    const uint8_t *p2 = NULL;
                    size_t l2 = 0;
                    uint8_t *o2 = NULL;
                    size_t s2 = 0, e2 = 0;
                    if (sub.pos >= ops[nops - 1].arr_end ||
                        !cs_next(&sub, &k2, &n2, &p2, &l2, &o2, &s2, &e2))
                        break;
                    if (k2 == TK_STR) {
                        double adv = 0;
                        status = pdf_font_show(r, o2, l2, &adv);
                        if (status == PDF_OK) {
                            float t[6] = {1, 0, 0, 1, (float)adv, 0};
                            mat_mul(r->text_tm, t, r->text_tm);
                        }
                    } else if (k2 == TK_NUM) {
                        // a negative adjustment moves the pen to the right
                        float t[6] = {1, 0, 0, 1, (float)(-n2 / 1000.0 * r->gs.tfs * r->gs.tz / 100.0f), 0};
                        mat_mul(r->text_tm, t, r->text_tm);
                    }
                    free(o2);
                    if (status != PDF_OK)
                        break;
                }
            }
        } else if (IS("Do")) {
            if (nops >= 1 && ops[nops - 1].kind == OPK_NAME)
                status = do_xobject(r, &ops[nops - 1], depth);
        } else if (IS("BI")) {
            status = do_inline_image(r, &cs, depth);
            if (status == PDF_ERR_MEMORY)
                r->error_stage = "pdf-inline-memory";
        } else if (IS("sh") || IS("gs") || IS("ri") || IS("i") || IS("MP") || IS("DP") ||
                   IS("BMC") || IS("BDC") || IS("EMC") || IS("BX") || IS("EX") ||
                   IS("d0") || IS("d1")) {
            // shadings, ExtGState and marked content are not rendered
        } else {
            handled = false;
        }
#undef IS

        operands_clear(ops, &nops);
        if (status != PDF_OK)
            break;
        if (!handled)
            continue;
    }
    operands_clear(ops, &nops);
    return status;
}

// --- page setup -----------------------------------------------------------

int pdf_render_build(pdf_doc_t *doc, int page, int dpi, pdf_render_t *r)
{
    return pdf_render_build_ex(doc, page, dpi, true, r, NULL, NULL);
}

int pdf_render_build_ex(pdf_doc_t *doc, int page, int dpi, bool color, pdf_render_t *r, int (*tick)(void *), void *tick_user)
{
    if (!doc || page < 0 || page >= doc->npages)
        return PDF_ERR_RANGE;
    if (dpi < 30 || dpi > 1200)
        return PDF_ERR_RANGE;

    memset(r, 0, sizeof(*r));
    r->color = color;
    r->tick = tick;
    r->tick_user = tick_user;
    r->error_stage = "pdf-render";
    r->doc = doc;
    r->page = page + 1;
    r->dpi = dpi;
    const pdf_page_t *pg = &doc->pages[page];

    double w_pt = 0, h_pt = 0;
    pdf_page_size(doc, page, &w_pt, &h_pt);
    r->scale = (float)dpi / 72.0f;
    r->width = (int)(w_pt * r->scale + 0.5f);
    r->height = (int)(h_pt * r->scale + 0.5f);
    if (r->width <= 0 || r->height <= 0 || r->width > 20000 || r->height > 30000)
        return PDF_ERR_LIMIT;

    // base matrix: PDF user space (y up) to device pixels (y down), with /Rotate
    float s = r->scale;
    float x0 = (float)pg->box[0], y0 = (float)pg->box[1];
    float x1 = (float)pg->box[2], y1 = (float)pg->box[3];
    float base[6];
    switch (pg->rotate) {
    case 90:
        base[0] = 0;
        base[1] = s;
        base[2] = s;
        base[3] = 0;
        base[4] = -y0 * s;
        base[5] = -x0 * s;
        break;
    case 180:
        base[0] = -s;
        base[1] = 0;
        base[2] = 0;
        base[3] = -s;
        base[4] = x1 * s;
        base[5] = y1 * s;
        break;
    case 270:
        base[0] = 0;
        base[1] = -s;
        base[2] = -s;
        base[3] = 0;
        base[4] = y1 * s;
        base[5] = x1 * s;
        break;
    default:
        base[0] = s;
        base[1] = 0;
        base[2] = 0;
        base[3] = -s;
        base[4] = -x0 * s;
        base[5] = y1 * s;
        break;
    }

    pdf_mat_identity(r->gs.ctm);
    memcpy(r->gs.ctm, base, sizeof(base));
    r->gs.clip[0] = 0;
    r->gs.clip[1] = 0;
    r->gs.clip[2] = (float)r->width;
    r->gs.clip[3] = (float)r->height;
    r->gs.line_width = 1.0f;
    r->gs.fill[0] = r->gs.fill[1] = r->gs.fill[2] = 0;
    r->gs.stroke[0] = r->gs.stroke[1] = r->gs.stroke[2] = 0;
    r->gs.tz = 100;
    r->gs.tfs = 12;
    r->gs.resources = pg->resources;
    r->fill_comps = 3;
    r->stroke_comps = 3;

    const uint8_t *content = NULL;
    size_t len = 0;
    int st = pdf_page_content(doc, page, &content, &len);
    if (st != PDF_OK) {
        if (st == PDF_ERR_MEMORY)
            r->error_stage = "pdf-content-memory";
        return st;
    }
    if (content && len)
        st = interpret(r, content, len, 0);
    pdf_release_page_content(doc);
    if (st != PDF_OK) {
        const char *stage = r->error_stage;
        pdf_render_free(r);
        r->error_stage = stage;
        return st;
    }
    return PDF_OK;
}
