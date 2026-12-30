// Text rendering. Glyph outlines come from FreeType when the component is
// built with it (PDF_HAVE_FREETYPE); without a font program text is laid out
// from the PDF width tables but not drawn.
#include "render.h"

#include <math.h>

#ifdef PDF_HAVE_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#endif

#define PDF_MAX_CID_WIDTHS 4096

typedef struct pdf_font {
    pdf_obj_t *dict;
    bool two_byte;                 // Type0 with a two byte code space
    uint16_t gid[256];             // simple fonts: code -> glyph index
    uint8_t *cid_gid;              // CIDToGIDMap stream, big-endian 2 bytes per CID
    size_t cid_gid_len;            // number of 2-byte CID entries (stream_bytes / 2)
    float upem;
    float *widths;                 // /Widths or /W, in 1/1000 text units
    int first_char, nwidths;
    float def_width;               // /DW of a CIDFont
    bool has_def_width;
#ifdef PDF_HAVE_FREETYPE
    FT_Face face;
#endif
} pdf_font_t;

unsigned pdf_cid_to_gid(const uint8_t *cid_gid, size_t cid_gid_len, unsigned code)
{
    if (cid_gid && code < cid_gid_len)
        return ((unsigned)cid_gid[code * 2] << 8) | cid_gid[code * 2 + 1];
    return code;
}

// --- width tables ---------------------------------------------------------

// /Widths of a simple font, indexed from /FirstChar.
static void load_simple_widths(pdf_doc_t *doc, pdf_font_t *f, pdf_obj_t *dict)
{
    pdf_obj_t *w = pdf_resolve(doc, pdf_dict_get(doc, dict, "Widths"));
    if (!w || w->type != PDF_T_ARRAY || w->u.arr.n <= 0)
        return;
    int first = (int)pdf_obj_num(doc, pdf_dict_get(doc, dict, "FirstChar"), 0);
    if (first < 0 || first > 255)
        return;
    int n = w->u.arr.n;
    if (first + n > 256)
        n = 256 - first;
    float *widths = calloc((size_t)n, sizeof(*widths));
    if (!widths)
        return;
    for (int i = 0; i < n; i++)
        widths[i] = (float)pdf_obj_num(doc, w->u.arr.v[i], 0);
    f->widths = widths;
    f->first_char = first;
    f->nwidths = n;
}

// /DW and /W of a CIDFont. /W is either [ c [w ...] ... ] or [ cfirst clast w ]
// entries; unspecified codes keep -1 so the face metrics can fill in.
static void load_cid_widths(pdf_doc_t *doc, pdf_font_t *f, pdf_obj_t *cid)
{
    pdf_obj_t *dw = pdf_dict_get(doc, cid, "DW");
    if (dw) {
        f->def_width = (float)pdf_obj_num(doc, dw, 1000);
        f->has_def_width = true;
    }
    pdf_obj_t *w = pdf_resolve(doc, pdf_dict_get(doc, cid, "W"));
    if (!w || w->type != PDF_T_ARRAY || w->u.arr.n < 2)
        return;

    int max_cid = 0;
    for (int i = 0; i + 1 < w->u.arr.n; i++) {
        pdf_obj_t *a = pdf_resolve(doc, w->u.arr.v[i]);
        if (!a || a->type != PDF_T_NUM)
            continue;
        pdf_obj_t *b = pdf_resolve(doc, w->u.arr.v[i + 1]);
        if (b && b->type == PDF_T_ARRAY) {
            if (isfinite(a->u.num) && a->u.num >= 0.0 && a->u.num < (double)PDF_MAX_CID_WIDTHS) {
                long last = (long)a->u.num + (long)b->u.arr.n - 1;
                if (last >= PDF_MAX_CID_WIDTHS)
                    return;
                if (last > max_cid)
                    max_cid = (int)last;
            }
            i++;
        } else if (b && b->type == PDF_T_NUM && i + 2 < w->u.arr.n) {
            pdf_obj_t *c = pdf_resolve(doc, w->u.arr.v[i + 2]);
            if (c && c->type == PDF_T_NUM) {
                if (isfinite(b->u.num) && b->u.num >= (double)PDF_MAX_CID_WIDTHS)
                    return;
                if (isfinite(b->u.num) && b->u.num >= 0.0 && (int)b->u.num > max_cid)
                    max_cid = (int)b->u.num;
                i += 2;
            }
        }
    }
    if (max_cid < 0 || max_cid >= PDF_MAX_CID_WIDTHS)
        return;

    float *widths = malloc(((size_t)max_cid + 1) * sizeof(*widths));
    if (!widths)
        return;
    for (int i = 0; i <= max_cid; i++)
        widths[i] = -1.0f;

    for (int i = 0; i + 1 < w->u.arr.n; i++) {
        pdf_obj_t *a = pdf_resolve(doc, w->u.arr.v[i]);
        if (!a || a->type != PDF_T_NUM)
            continue;
        bool valid_first = isfinite(a->u.num) && a->u.num >= 0.0 && a->u.num <= (double)max_cid;
        int first = valid_first ? (int)a->u.num : -1;
        pdf_obj_t *b = pdf_resolve(doc, w->u.arr.v[i + 1]);
        if (b && b->type == PDF_T_ARRAY) {
            if (valid_first) {
                int limit = b->u.arr.n;
                if (limit > max_cid - first + 1)
                    limit = max_cid - first + 1;
                for (int k = 0; k < limit; k++)
                    widths[first + k] = (float)pdf_obj_num(doc, b->u.arr.v[k], 0);
            }
            i++;
        } else if (b && b->type == PDF_T_NUM && i + 2 < w->u.arr.n) {
            pdf_obj_t *c = pdf_resolve(doc, w->u.arr.v[i + 2]);
            if (c && c->type == PDF_T_NUM) {
                if (isfinite(a->u.num) && isfinite(b->u.num) && b->u.num >= 0.0) {
                    int lo = a->u.num < 0.0 ? 0 : (a->u.num > (double)max_cid ? max_cid + 1 : (int)a->u.num);
                    int hi = b->u.num > (double)max_cid ? max_cid : (int)b->u.num;
                    for (int code = lo; code <= hi; code++)
                        widths[code] = (float)c->u.num;
                }
                i += 2;
            }
        }
    }
    f->widths = widths;
    f->first_char = 0;
    f->nwidths = max_cid + 1;
}

// Width of one code in 1/1000 text units. face_w is the advance FreeType
// reports, or negative when there is no face.
static double glyph_width(const pdf_font_t *f, unsigned code, double face_w)
{
    if (f->widths) {
        int idx = f->two_byte ? (int)code : (int)code - f->first_char;
        if (idx >= 0 && idx < f->nwidths && f->widths[idx] >= 0)
            return f->widths[idx];
    }
    if (f->two_byte && f->has_def_width)
        return f->def_width;
    if (face_w >= 0)
        return face_w;
    return 500.0;
}

// --- font programs --------------------------------------------------------

#ifdef PDF_HAVE_FREETYPE
static FT_Library s_ft;
static bool s_ft_ready;

static FT_Library ft_lib(void)
{
    if (!s_ft_ready) {
        if (FT_Init_FreeType(&s_ft))
            return NULL;
        s_ft_ready = true;
    }
    return s_ft;
}

// The high half of WinAnsiEncoding, used to reach the font cmap when the
// glyph name does not resolve.
static const uint16_t s_winansi[128] = {
    0x20AC, 0x0000, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039,
    0x0152, 0x0000, 0x017D, 0x0000, 0x0000, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x0000, 0x017E, 0x0178, 0x00A0, 0x00A1, 0x00A2, 0x00A3,
    0x00A4, 0x00A5, 0x00A6, 0x00A7, 0x00A8, 0x00A9, 0x00AA, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x00AF,
    0x00B0, 0x00B1, 0x00B2, 0x00B3, 0x00B4, 0x00B5, 0x00B6, 0x00B7, 0x00B8, 0x00B9, 0x00BA, 0x00BB,
    0x00BC, 0x00BD, 0x00BE, 0x00BF, 0x00C0, 0x00C1, 0x00C2, 0x00C3, 0x00C4, 0x00C5, 0x00C6, 0x00C7,
    0x00C8, 0x00C9, 0x00CA, 0x00CB, 0x00CC, 0x00CD, 0x00CE, 0x00CF, 0x00D0, 0x00D1, 0x00D2, 0x00D3,
    0x00D4, 0x00D5, 0x00D6, 0x00D7, 0x00D8, 0x00D9, 0x00DA, 0x00DB, 0x00DC, 0x00DD, 0x00DE, 0x00DF,
    0x00E0, 0x00E1, 0x00E2, 0x00E3, 0x00E4, 0x00E5, 0x00E6, 0x00E7, 0x00E8, 0x00E9, 0x00EA, 0x00EB,
    0x00EC, 0x00ED, 0x00EE, 0x00EF, 0x00F0, 0x00F1, 0x00F2, 0x00F3, 0x00F4, 0x00F5, 0x00F6, 0x00F7,
    0x00F8, 0x00F9, 0x00FA, 0x00FB, 0x00FC, 0x00FD, 0x00FE, 0x00FF,
};

static uint16_t name_to_gid(FT_Face face, const char *name)
{
    FT_UInt g = FT_Get_Name_Index(face, (FT_String *)name);
    if (g)
        return (uint16_t)g;
    return 0;
}

static void apply_simple_encoding(pdf_doc_t *doc, pdf_font_t *f, pdf_obj_t *enc)
{
    FT_Face face = f->face;
    // default: the font own cmap, through the code point
    for (int c = 0; c < 256; c++) {
        unsigned uni = c < 128 ? (unsigned)c : s_winansi[c - 128];
        f->gid[c] = uni ? (uint16_t)FT_Get_Char_Index(face, uni) : 0;
    }
    if (!enc)
        return;
    enc = pdf_resolve(doc, enc);
    if (!enc)
        return;

    if (enc->type == PDF_T_NAME) {
        const char *n = pdf_obj_name(enc);
        bool win = !strcmp(n, "WinAnsiEncoding");
        bool mac = !strcmp(n, "MacRomanEncoding");
        if (win || mac) {
            for (int c = 128; c < 256; c++) {
                unsigned uni = win ? s_winansi[c - 128] : 0;
                if (uni)
                    f->gid[c] = (uint16_t)FT_Get_Char_Index(face, uni);
            }
        }
        return;
    }
    if (enc->type != PDF_T_DICT)
        return;

    pdf_obj_t *base = pdf_resolve(doc, pdf_dict_get(doc, enc, "BaseEncoding"));
    if (base && pdf_name_is(base, "WinAnsiEncoding")) {
        for (int c = 128; c < 256; c++)
            if (s_winansi[c - 128])
                f->gid[c] = (uint16_t)FT_Get_Char_Index(face, s_winansi[c - 128]);
    }

    pdf_obj_t *diff = pdf_resolve(doc, pdf_dict_get(doc, enc, "Differences"));
    if (!diff || diff->type != PDF_T_ARRAY)
        return;
    int code = 0;
    for (int i = 0; i < diff->u.arr.n; i++) {
        pdf_obj_t *item = pdf_resolve(doc, diff->u.arr.v[i]);
        if (!item)
            continue;
        if (item->type == PDF_T_NUM) {
            code = (int)item->u.num;
        } else if (item->type == PDF_T_NAME && code >= 0 && code < 256) {
            f->gid[code] = name_to_gid(face, item->u.name.p);
            code++;
        }
    }
}
#endif

#ifdef PDF_HAVE_FREETYPE
// The embedded font program, if any. The decoded bytes belong to the
// document, so the stream is pinned for the lifetime of the face.
static bool font_program(pdf_doc_t *doc, pdf_obj_t *font, size_t *len, const uint8_t **out)
{
    pdf_obj_t *desc = pdf_resolve(doc, pdf_dict_get(doc, font, "FontDescriptor"));
    if (!desc)
        return false;
    const char *keys[3] = {"FontFile2", "FontFile3", "FontFile"};
    for (int i = 0; i < 3; i++) {
        pdf_obj_t *s = pdf_resolve(doc, pdf_dict_get(doc, desc, keys[i]));
        if (s && s->type == PDF_T_STREAM) {
            const uint8_t *data = NULL;
            size_t n = 0;
            if (pdf_stream_data(doc, s, &data, &n) == PDF_OK && data && n) {
                pdf_stream_pin(doc, s);
                *out = data;
                *len = n;
                return true;
            }
        }
    }
    return false;
}
#endif

static pdf_font_t *font_load(pdf_render_t *r, pdf_obj_t *dict)
{
    pdf_doc_t *doc = r->doc;
    for (int i = 0; i < doc->nfonts; i++) {
        pdf_font_t *f = doc->fonts[i];
        if (f && f->dict == dict)
            return f;
    }

    pdf_font_t *f = calloc(1, sizeof(*f));
    if (!f)
        return NULL;
    f->dict = dict;
    f->upem = 1000.0f;

    pdf_obj_t *sub = pdf_resolve(doc, pdf_dict_get(doc, dict, "Subtype"));
    f->two_byte = pdf_name_is(sub, "Type0");

    pdf_obj_t *desc_fonts = pdf_resolve(doc, pdf_dict_get(doc, dict, "DescendantFonts"));
    pdf_obj_t *cid_font = dict;
    if (f->two_byte && desc_fonts && desc_fonts->type == PDF_T_ARRAY && desc_fonts->u.arr.n > 0)
        cid_font = pdf_resolve(doc, desc_fonts->u.arr.v[0]);

    if (f->two_byte)
        load_cid_widths(doc, f, cid_font);
    else
        load_simple_widths(doc, f, dict);

#ifdef PDF_HAVE_FREETYPE
    FT_Library lib = ft_lib();
    const uint8_t *data = NULL;
    size_t len = 0;
    if (lib && font_program(doc, cid_font, &len, &data)) {
        if (!FT_New_Memory_Face(lib, (const FT_Byte *)data, (FT_Long)len, 0, &f->face)) {
            f->upem = f->face->units_per_EM ? (float)f->face->units_per_EM : 1000.0f;
            if (f->two_byte) {
                pdf_obj_t *map = pdf_resolve(doc, pdf_dict_get(doc, cid_font, "CIDToGIDMap"));
                if (map && map->type == PDF_T_STREAM) {
                    const uint8_t *md = NULL;
                    size_t ml = 0;
                    if (pdf_stream_data(doc, map, &md, &ml) == PDF_OK && ml >= 2) {
                        f->cid_gid = malloc(ml);
                        if (f->cid_gid) {
                            memcpy(f->cid_gid, md, ml);
                            f->cid_gid_len = ml / 2;
                        }
                    }
                    pdf_stream_release(doc, map);     // the copy is ours now
                }
            } else {
                apply_simple_encoding(doc, f, pdf_dict_get(doc, dict, "Encoding"));
            }
        }
    }
#endif

    if (doc->nfonts == doc->fonts_cap) {
        int cap = doc->fonts_cap ? doc->fonts_cap * 2 : 8;
        void **n = realloc(doc->fonts, (size_t)cap * sizeof(*n));
        if (!n) {
            free(f->widths);
            free(f->cid_gid);
#ifdef PDF_HAVE_FREETYPE
            if (f->face)
                FT_Done_Face(f->face);
#endif
            free(f);
            return NULL;
        }
        doc->fonts = n;
        doc->fonts_cap = cap;
    }
    doc->fonts[doc->nfonts++] = f;
    return f;
}

void pdf_font_close_all(pdf_doc_t *doc)
{
    if (!doc)
        return;
    for (int i = 0; i < doc->nfonts; i++) {
        pdf_font_t *f = doc->fonts[i];
        if (!f)
            continue;
#ifdef PDF_HAVE_FREETYPE
        if (f->face)
            FT_Done_Face(f->face);       // the font bytes are freed with the document
#endif
        free(f->widths);
        free(f->cid_gid);
        free(f);
    }
    free(doc->fonts);
    doc->fonts = NULL;
    doc->nfonts = doc->fonts_cap = 0;
}

// --- outlines -------------------------------------------------------------

#ifdef PDF_HAVE_FREETYPE
typedef struct {
    pdf_path_t *path;
    float m[6];
    float last_x, last_y;
} outline_ctx_t;

static int outline_move(const FT_Vector *to, void *user)
{
    outline_ctx_t *c = user;
    float x, y;
    pdf_mat_apply(c->m, (float)to->x, (float)to->y, &x, &y);
    pdf_path_subpath(c->path);
    pdf_path_point(c->path, x, y);
    c->last_x = x;
    c->last_y = y;
    return 0;
}

static int outline_line(const FT_Vector *to, void *user)
{
    outline_ctx_t *c = user;
    float x, y;
    pdf_mat_apply(c->m, (float)to->x, (float)to->y, &x, &y);
    pdf_path_point(c->path, x, y);
    c->last_x = x;
    c->last_y = y;
    return 0;
}

// Flattening steps from the size of the curve in device space: small glyphs
// stay cheap, which keeps a page of text inside the display list budget.
static int curve_steps(float x0, float y0, float cx, float cy, float ex, float ey)
{
    float len = fabsf(cx - x0) + fabsf(cy - y0) + fabsf(ex - cx) + fabsf(ey - cy);
    int steps = (int)(len / 4.0f);
    if (steps < 2)
        steps = 2;
    if (steps > 8)
        steps = 8;
    return steps;
}

static int outline_conic(const FT_Vector *ctrl, const FT_Vector *to, void *user)
{
    outline_ctx_t *c = user;
    float x0 = c->last_x, y0 = c->last_y;
    float cx, cy, ex, ey;
    pdf_mat_apply(c->m, (float)ctrl->x, (float)ctrl->y, &cx, &cy);
    pdf_mat_apply(c->m, (float)to->x, (float)to->y, &ex, &ey);
    // raise the quadratic to a cubic
    float c1x = x0 + 2.0f / 3.0f * (cx - x0), c1y = y0 + 2.0f / 3.0f * (cy - y0);
    float c2x = ex + 2.0f / 3.0f * (cx - ex), c2y = ey + 2.0f / 3.0f * (cy - ey);
    int steps = curve_steps(x0, y0, cx, cy, ex, ey);
    for (int i = 1; i <= steps; i++) {
        float t = (float)i / (float)steps, u = 1.0f - t;
        pdf_path_point(c->path,
                       u * u * u * x0 + 3 * u * u * t * c1x + 3 * u * t * t * c2x + t * t * t * ex,
                       u * u * u * y0 + 3 * u * u * t * c1y + 3 * u * t * t * c2y + t * t * t * ey);
    }
    c->last_x = ex;
    c->last_y = ey;
    return 0;
}

static int outline_cubic(const FT_Vector *c1, const FT_Vector *c2, const FT_Vector *to, void *user)
{
    outline_ctx_t *c = user;
    float x0 = c->last_x, y0 = c->last_y;
    float ax, ay, bx, by, ex, ey;
    pdf_mat_apply(c->m, (float)c1->x, (float)c1->y, &ax, &ay);
    pdf_mat_apply(c->m, (float)c2->x, (float)c2->y, &bx, &by);
    pdf_mat_apply(c->m, (float)to->x, (float)to->y, &ex, &ey);
    int steps = curve_steps(x0, y0, ax, ay, ex, ey);
    for (int i = 1; i <= steps; i++) {
        float t = (float)i / (float)steps, u = 1.0f - t;
        pdf_path_point(c->path,
                       u * u * u * x0 + 3 * u * u * t * ax + 3 * u * t * t * bx + t * t * t * ex,
                       u * u * u * y0 + 3 * u * u * t * ay + 3 * u * t * t * by + t * t * t * ey);
    }
    c->last_x = ex;
    c->last_y = ey;
    return 0;
}
#endif

// Draws a text run and returns its advance in text space units. The glyph
// outlines of the whole run become one filled op, so overlapping glyphs and
// counters come out right under the nonzero rule.
int pdf_font_show(pdf_render_t *r, const uint8_t *text, size_t len, double *advance_out)
{
    if (advance_out)
        *advance_out = 0;
    if (!r->gs.font || !text || !len)
        return PDF_OK;

    pdf_font_t *f = font_load(r, r->gs.font);
    if (!f)
        return PDF_ERR_MEMORY;

    const float tfs = r->gs.tfs;
    const float th = r->gs.tz / 100.0f;
#ifdef PDF_HAVE_FREETYPE
    const bool draw = r->gs.tmode != 3 && r->gs.tmode != 7;
#endif
    double advance = 0;

    pdf_path_t glyphs;
    memset(&glyphs, 0, sizeof(glyphs));

#ifdef PDF_HAVE_FREETYPE
    FT_Face face = f->face;
    outline_ctx_t ctx;
    FT_Outline_Funcs funcs;
    float base[6];                     // device matrix of the run, without the pen
    float g[6] = {tfs * th / f->upem, 0, 0, tfs / f->upem, 0, r->gs.ts};
    bool ready = false;
    if (face) {
        pdf_mat_mul(r->gs.ctm, r->text_tm, base);
        memset(&ctx, 0, sizeof(ctx));
        ctx.path = &glyphs;
        memset(&funcs, 0, sizeof(funcs));
        funcs.move_to = outline_move;
        funcs.line_to = outline_line;
        funcs.conic_to = outline_conic;
        funcs.cubic_to = outline_cubic;
        ready = true;
    }
#endif

    size_t i = 0;
    while (i < len) {
        unsigned code;
        if (f->two_byte && i + 1 < len) {
            code = ((unsigned)text[i] << 8) | text[i + 1];
            i += 2;
        } else {
            code = text[i++];
        }

        double face_w = -1.0;
#ifdef PDF_HAVE_FREETYPE
        if (ready) {
            unsigned gid;
            if (f->two_byte) {
                gid = pdf_cid_to_gid(f->cid_gid, f->cid_gid_len, code);
            } else {
                gid = code < 256 ? f->gid[code] : 0;
            }
            if (!FT_Load_Glyph(face, gid, FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING)) {
                face_w = (double)face->glyph->metrics.horiAdvance * 1000.0 / (double)f->upem;
                if (draw && face->glyph->format == FT_GLYPH_FORMAT_OUTLINE &&
                    face->glyph->outline.n_contours > 0) {
                    // every glyph sits at the pen position reached so far
                    float t[6] = {1, 0, 0, 1, (float)advance, 0};
                    float tm[6], m[6];
                    pdf_mat_mul(base, t, tm);
                    pdf_mat_mul(tm, g, m);
                    memcpy(ctx.m, m, sizeof(m));
                    FT_Outline_Decompose(&face->glyph->outline, &funcs, &ctx);
                }
            }
        }
#endif

        double w1000 = glyph_width(f, code, face_w);
        double tx = (w1000 / 1000.0 * (double)tfs + (double)r->gs.tc +
                     (!f->two_byte && code == 32 ? (double)r->gs.tw : 0.0)) * (double)th;
        advance += tx;
    }

    if (glyphs.npts) {
        // the display list takes the buffers over, so nothing is copied
        int st = pdf_render_take_fill(r, &glyphs, r->gs.fill, false);
        if (st != PDF_OK) {
            pdf_path_free(&glyphs);
            return st;
        }
    }
    if (advance_out)
        *advance_out = advance;
    return PDF_OK;
}
