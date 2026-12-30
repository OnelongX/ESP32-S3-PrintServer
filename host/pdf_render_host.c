// Renders synthetic PDFs whose geometry is known analytically, checks the
// pixels, and round-trips a page through the PWG writer and the airprint
// raster decoder. File names on the command line are rendered as a smoke
// test (status and ink coverage only).
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jpeg_enc.h"
#include "pdf.h"
#include "raster.h"
#include "render.h"      // internal: display list statistics

#ifdef PDF_HAVE_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#endif

static int failures, checks;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
            failures++;                                                        \
        }                                                                      \
    } while (0)

// --- buffers --------------------------------------------------------------

typedef struct {
    uint8_t *p;
    size_t n, cap;
    int oom;
} buf_t;

static void buf_add(buf_t *b, const void *data, size_t len)
{
    if (b->oom || !len)
        return;
    if (b->n + len > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        while (cap < b->n + len)
            cap *= 2;
        uint8_t *p = realloc(b->p, cap);
        if (!p) {
            b->oom = 1;
            return;
        }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, data, len);
    b->n += len;
}

static void buf_str(buf_t *b, const char *s)
{
    buf_add(b, s, strlen(s));
}

static void buf_printf(buf_t *b, const char *fmt, ...)
{
    char tmp[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n >= sizeof(tmp))
        n = (int)sizeof(tmp) - 1;
    buf_add(b, tmp, (size_t)n);
}

// --- a very small PDF writer ---------------------------------------------
//
// Object numbering is fixed: 1 catalog, 2 page tree, 3 page, 4 content
// stream, then the extra objects of the fixture starting at 5.

typedef struct {
    buf_t buf;
    int off[64];
    int n;
} pdfw_t;

static void pw_init(pdfw_t *w)
{
    memset(w, 0, sizeof(*w));
    buf_str(&w->buf, "%PDF-1.4\n");
}

static int pw_obj(pdfw_t *w, const char *body)
{
    if (w->n + 1 >= (int)(sizeof(w->off) / sizeof(w->off[0]))) {
        w->buf.oom = 1;
        return 0;
    }
    w->n++;
    w->off[w->n] = (int)w->buf.n;
    buf_printf(&w->buf, "%d 0 obj\n", w->n);
    buf_str(&w->buf, body);
    buf_str(&w->buf, "\nendobj\n");
    return w->n;
}

static int pw_stream(pdfw_t *w, const char *dict_extra, const uint8_t *data, size_t len)
{
    if (w->n + 1 >= (int)(sizeof(w->off) / sizeof(w->off[0]))) {
        w->buf.oom = 1;
        return 0;
    }
    w->n++;
    w->off[w->n] = (int)w->buf.n;
    buf_printf(&w->buf, "%d 0 obj\n<< /Length %zu %s >>\nstream\n", w->n, len,
               dict_extra ? dict_extra : "");
    buf_add(&w->buf, data, len);
    buf_str(&w->buf, "\nendstream\nendobj\n");
    return w->n;
}

static void pw_finish(pdfw_t *w, int root)
{
    int xref = (int)w->buf.n;
    buf_printf(&w->buf, "xref\n0 %d\n", w->n + 1);
    buf_str(&w->buf, "0000000000 65535 f \n");
    for (int i = 1; i <= w->n; i++)
        buf_printf(&w->buf, "%010d 00000 n \n", w->off[i]);
    buf_printf(&w->buf, "trailer\n<< /Size %d /Root %d 0 R >>\nstartxref\n%d\n%%%%EOF\n",
               w->n + 1, root, xref);
}

#define FIXTURE_OBJS 8

typedef struct {
    const char *mediabox;
    const char *page_extra;
    const char *resources;
    const char *content;
    const char *obj_body[FIXTURE_OBJS];     // plain objects
    const char *obj_dict[FIXTURE_OBJS];     // stream objects
    const uint8_t *obj_data[FIXTURE_OBJS];
    size_t obj_len[FIXTURE_OBJS];
    int nobj;
} fixture_t;

static void build_pdf(const fixture_t *f, buf_t *out)
{
    pdfw_t w;
    pw_init(&w);
    int catalog = pw_obj(&w, "<< /Type /Catalog /Pages 2 0 R >>");
    pw_obj(&w, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");

    char page[2048];
    int n = snprintf(page, sizeof(page),
                     "<< /Type /Page /Parent 2 0 R /MediaBox %s /Contents 4 0 R", f->mediabox);
    if (f->page_extra && n > 0 && (size_t)n < sizeof(page))
        n += snprintf(page + n, sizeof(page) - (size_t)n, " %s", f->page_extra);
    if (f->resources && n > 0 && (size_t)n < sizeof(page))
        n += snprintf(page + n, sizeof(page) - (size_t)n, " /Resources << %s >>", f->resources);
    if (n > 0 && (size_t)n < sizeof(page))
        snprintf(page + n, sizeof(page) - (size_t)n, " >>");
    pw_obj(&w, page);
    pw_stream(&w, "", (const uint8_t *)f->content, strlen(f->content));

    for (int i = 0; i < f->nobj; i++) {
        if (f->obj_data[i])
            pw_stream(&w, f->obj_dict[i], f->obj_data[i], f->obj_len[i]);
        else
            pw_obj(&w, f->obj_body[i]);
    }
    pw_finish(&w, catalog);
    *out = w.buf;
}

// --- capturing a rendered page -------------------------------------------

typedef struct {
    int width, height, bpp;
    uint8_t *px;
    int lines, pages;
} page_t;

static int cap_begin(void *user, const pdf_page_raster_t *pg)
{
    page_t *p = user;
    p->width = pg->width;
    p->height = pg->height;
    p->bpp = pg->bytes_pp;
    free(p->px);
    p->px = malloc((size_t)pg->width * (size_t)pg->height * (size_t)pg->bytes_pp);
    if (!p->px)
        return 1;
    memset(p->px, 0xff, (size_t)pg->width * (size_t)pg->height * (size_t)pg->bytes_pp);
    p->pages++;
    return 0;
}

static int cap_line(void *user, int y, const uint8_t *pixels)
{
    page_t *p = user;
    p->lines++;
    if (pixels && y >= 0 && y < p->height)
        memcpy(p->px + (size_t)y * (size_t)p->width * (size_t)p->bpp, pixels,
               (size_t)p->width * (size_t)p->bpp);
    return 0;
}

static int cap_end(void *user, const pdf_page_raster_t *pg)
{
    (void)user;
    (void)pg;
    return 0;
}

static const pdf_sink_t cap_sink = {cap_begin, cap_line, cap_end, NULL};

static int render(const buf_t *pdf, int page, int dpi, bool color, page_t *out)
{
    memset(out, 0, sizeof(*out));
    pdf_doc_t *doc = NULL;
    int st = pdf_open(&doc, pdf->p, pdf->n, NULL);
    if (st != PDF_OK)
        return st;
    st = pdf_render_page(doc, page, dpi, color, &cap_sink, out);
    pdf_close(doc);
    return st;
}

static void page_free(page_t *p)
{
    free(p->px);
    memset(p, 0, sizeof(*p));
}

static void check_px(const char *what, const page_t *p, int x, int y, int r, int g, int b, int tol)
{
    if (!p->px || x < 0 || y < 0 || x >= p->width || y >= p->height) {
        CHECK(0, "%s: pixel (%d,%d) is outside the %dx%d page", what, x, y, p->width, p->height);
        return;
    }
    const uint8_t *q = p->px + ((size_t)y * (size_t)p->width + (size_t)x) * (size_t)p->bpp;
    int pr = q[0];
    int pgn = p->bpp == 3 ? q[1] : q[0];
    int pb = p->bpp == 3 ? q[2] : q[0];
    CHECK(abs(pr - r) <= tol && abs(pgn - g) <= tol && abs(pb - b) <= tol,
          "%s: pixel (%d,%d) is %d,%d,%d, expected %d,%d,%d", what, x, y, pr, pgn, pb, r, g, b);
}

static int count_colour(const page_t *p, int r, int g, int b, int tol)
{
    int n = 0;
    for (int y = 0; y < p->height; y++) {
        for (int x = 0; x < p->width; x++) {
            const uint8_t *q = p->px + ((size_t)y * (size_t)p->width + (size_t)x) * (size_t)p->bpp;
            int pr = q[0];
            int pgn = p->bpp == 3 ? q[1] : q[0];
            int pb = p->bpp == 3 ? q[2] : q[0];
            if (abs(pr - r) <= tol && abs(pgn - g) <= tol && abs(pb - b) <= tol)
                n++;
        }
    }
    return n;
}

static int ink_in(const page_t *p, int x0, int y0, int x1, int y1)
{
    int n = 0;
    for (int y = y0; y < y1 && y < p->height; y++) {
        for (int x = x0; x < x1 && x < p->width; x++) {
            const uint8_t *q = p->px + ((size_t)y * (size_t)p->width + (size_t)x) * (size_t)p->bpp;
            if (q[0] != 0xff || (p->bpp == 3 && (q[1] != 0xff || q[2] != 0xff)))
                n++;
        }
    }
    return n;
}

// Bounding box of the inked pixels; returns 0 when the page is blank.
static int ink_bbox(const page_t *p, int out[4])
{
    int x0 = p->width, y0 = p->height, x1 = -1, y1 = -1;
    for (int y = 0; y < p->height; y++) {
        for (int x = 0; x < p->width; x++) {
            const uint8_t *q = p->px + ((size_t)y * (size_t)p->width + (size_t)x) * (size_t)p->bpp;
            if (q[0] == 0xff && (p->bpp == 1 || (q[1] == 0xff && q[2] == 0xff)))
                continue;
            if (x < x0)
                x0 = x;
            if (x > x1)
                x1 = x;
            if (y < y0)
                y0 = y;
            if (y > y1)
                y1 = y;
        }
    }
    if (x1 < 0)
        return 0;
    out[0] = x0;
    out[1] = y0;
    out[2] = x1;
    out[3] = y1;
    return 1;
}

// --- PWG round trip -------------------------------------------------------

static int wr(void *ctx, const uint8_t *data, size_t len)
{
    buf_add((buf_t *)ctx, data, len);
    return 0;
}

typedef struct {
    const uint8_t *p;
    size_t n, pos;
} reader_ctx_t;

static int rd_fn(void *ctx, uint8_t *out, size_t n)
{
    reader_ctx_t *r = ctx;
    size_t take = r->n - r->pos;
    if (take > n)
        take = n;
    memcpy(out, r->p + r->pos, take);
    r->pos += take;
    return (int)take;
}

typedef struct {
    const page_t *want;
    int page;            // pages seen
    int bad;             // mismatching lines
    int lines;
    int stop_after;
} cmp_t;

static int cmp_begin(void *user, const raster_page_t *pg)
{
    cmp_t *c = user;
    c->page++;
    if (c->stop_after && c->page > c->stop_after)
        return 1;
    if (pg->width != c->want->width || pg->height != c->want->height ||
        pg->bytes_pp != c->want->bpp) {
        printf("  page %d is %dx%d/%d, direct render is %dx%d/%d\n", c->page, pg->width,
               pg->height, pg->bytes_pp, c->want->width, c->want->height, c->want->bpp);
        c->bad++;
        return 1;
    }
    return 0;
}

static int cmp_line(void *user, int y, const uint8_t *pixels)
{
    cmp_t *c = user;
    c->lines++;
    const size_t line_bytes = (size_t)c->want->width * (size_t)c->want->bpp;
    const uint8_t *want = c->want->px + (size_t)y * line_bytes;
    if (!pixels) {
        for (size_t i = 0; i < line_bytes; i++) {
            if (want[i] != 0xff) {
                c->bad++;
                return 1;
            }
        }
        return 0;
    }
    if (memcmp(pixels, want, line_bytes)) {
        for (size_t i = 0; i < line_bytes; i++) {
            if (pixels[i] != want[i]) {
                printf("  line %d differs at byte %zu: %d vs %d\n", y, i, pixels[i], want[i]);
                break;
            }
        }
        c->bad++;
        return 1;
    }
    return 0;
}

static int cmp_end(void *user, const raster_page_t *pg)
{
    (void)user;
    (void)pg;
    return 0;
}

static const raster_cb_t cmp_cb = {cmp_begin, cmp_line, cmp_end};

// Renders page 0 directly and through PWG, then compares every line.
static void roundtrip(const char *what, const buf_t *pdf, int dpi, bool color)
{
    page_t direct;
    int st = render(pdf, 0, dpi, color, &direct);
    CHECK(st == PDF_OK, "%s: direct render status %d (%s)", what, st, pdf_strerror(st));
    if (st != PDF_OK) {
        page_free(&direct);
        return;
    }

    buf_t pwg = {0};
    pdf_doc_t *doc = NULL;
    st = pdf_open(&doc, pdf->p, pdf->n, NULL);
    CHECK(st == PDF_OK, "%s: open status %d", what, st);
    if (st == PDF_OK) {
        st = pdf_render_pwg(doc, dpi, color, wr, &pwg);
        pdf_close(doc);
    }
    CHECK(st == PDF_OK, "%s: pwg status %d (%s)", what, st, pdf_strerror(st));
    CHECK(pwg.n > 1796 + 4, "%s: pwg stream is %zu bytes", what, pwg.n);
    CHECK(!pwg.oom, "%s: pwg writer ran out of memory", what);

    if (st == PDF_OK && !pwg.oom) {
        CHECK(!memcmp(pwg.p, "RaS2", 4), "%s: pwg magic", what);
        cmp_t c;
        memset(&c, 0, sizeof(c));
        c.want = &direct;
        reader_ctx_t rc = {pwg.p, pwg.n, 0};
        int rc2 = raster_decode(rd_fn, &rc, &cmp_cb, &c);
        CHECK(rc2 == 1, "%s: raster_decode returned %d (%s)", what, rc2, raster_strerror(rc2));
        CHECK(c.bad == 0, "%s: %d lines differ after the PWG round trip", what, c.bad);
        CHECK(c.lines == direct.height, "%s: decoded %d lines, page has %d", what, c.lines,
              direct.height);
    }
    free(pwg.p);
    page_free(&direct);
}

// --- fixtures -------------------------------------------------------------

static void t_rect(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.content = "0 0 1 rg 20 20 100 40 re f";
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "rect: status %d (%s)", st, pdf_strerror(st));
    CHECK(p.width == 200 && p.height == 100, "rect: page is %dx%d", p.width, p.height);
    CHECK(p.lines == 100, "rect: %d lines", p.lines);

    check_px("rect inside", &p, 70, 60, 0, 0, 255, 0);
    check_px("rect x0", &p, 20, 60, 0, 0, 255, 0);
    check_px("rect left of x0", &p, 19, 60, 255, 255, 255, 0);
    check_px("rect x1", &p, 119, 60, 0, 0, 255, 0);
    check_px("rect right of x1", &p, 120, 60, 255, 255, 255, 0);
    check_px("rect y0", &p, 70, 40, 0, 0, 255, 0);
    check_px("rect above y0", &p, 70, 39, 255, 255, 255, 0);
    check_px("rect y1", &p, 70, 79, 0, 0, 255, 0);
    check_px("rect below y1", &p, 70, 80, 255, 255, 255, 0);
    int blue = count_colour(&p, 0, 0, 255, 0);
    CHECK(blue == 4000, "rect: %d blue pixels, expected 4000", blue);

    page_free(&p);
    free(pdf.p);
}

static void t_fill_rules(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";

    // even-odd: the inner rectangle is a hole
    f.content = "0 g 20 20 160 60 re 60 40 80 20 re f*";
    buf_t pdf = {0};
    build_pdf(&f, &pdf);
    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "evenodd: status %d", st);
    check_px("evenodd outer", &p, 30, 30, 0, 0, 0, 0);
    check_px("evenodd hole", &p, 100, 50, 255, 255, 255, 0);
    check_px("evenodd above hole", &p, 100, 30, 0, 0, 0, 0);
    check_px("evenodd left of hole", &p, 50, 50, 0, 0, 0, 0);
    int black = count_colour(&p, 0, 0, 0, 0);
    CHECK(black == 8000, "evenodd: %d black pixels, expected 8000", black);
    page_free(&p);
    free(pdf.p);

    // nonzero: two overlapping rectangles of the same winding are a union
    f.content = "0 g 20 20 60 60 re 60 20 60 60 re f";
    buf_t pdf2 = {0};
    build_pdf(&f, &pdf2);
    st = render(&pdf2, 0, 72, true, &p);
    CHECK(st == PDF_OK, "nonzero: status %d", st);
    check_px("nonzero overlap", &p, 70, 50, 0, 0, 0, 0);
    check_px("nonzero right", &p, 110, 50, 0, 0, 0, 0);
    check_px("nonzero outside", &p, 130, 50, 255, 255, 255, 0);
    black = count_colour(&p, 0, 0, 0, 0);
    CHECK(black == 6000, "nonzero: %d black pixels, expected 6000", black);
    page_free(&p);
    free(pdf2.p);
}

static void t_clip(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.content = "20 20 60 40 re W n 0 g 0 0 200 100 re f";
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "clip: status %d", st);
    check_px("clip inside", &p, 50, 60, 0, 0, 0, 0);
    check_px("clip outside left", &p, 10, 60, 255, 255, 255, 0);
    check_px("clip outside right", &p, 90, 60, 255, 255, 255, 0);
    check_px("clip outside top", &p, 50, 30, 255, 255, 255, 0);
    int black = count_colour(&p, 0, 0, 0, 0);
    CHECK(black == 2400, "clip: %d black pixels, expected 2400", black);
    page_free(&p);
    free(pdf.p);
}

static void t_colours(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.content = "0.5 g 0 0 100 100 re f 0 0 1 0 k 100 0 100 100 re f";
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "colours: status %d", st);
    check_px("gray 0.5", &p, 50, 50, 128, 128, 128, 1);
    check_px("cmyk yellow", &p, 150, 50, 255, 255, 0, 1);

    // the same page in gray: 0.299*128 + 0.587*128 + 0.114*128 = 128
    page_free(&p);
    st = render(&pdf, 0, 72, false, &p);
    CHECK(st == PDF_OK, "colours gray: status %d", st);
    CHECK(p.bpp == 1, "colours gray: %d bytes per pixel", p.bpp);
    check_px("gray 0.5 in gray", &p, 50, 50, 128, 128, 128, 1);
    page_free(&p);
    free(pdf.p);
}

static void t_stroke(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.content = "4 w 50 50 m 150 50 l S";
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "stroke: status %d", st);
    check_px("stroke row 48", &p, 100, 48, 0, 0, 0, 0);
    check_px("stroke row 51", &p, 100, 51, 0, 0, 0, 0);
    check_px("stroke row 47", &p, 100, 47, 255, 255, 255, 0);
    check_px("stroke row 52", &p, 100, 52, 255, 255, 255, 0);
    check_px("stroke before start", &p, 45, 50, 255, 255, 255, 0);
    check_px("stroke after end", &p, 155, 50, 255, 255, 255, 0);
    int black = count_colour(&p, 0, 0, 0, 0);
    CHECK(black == 400, "stroke: %d black pixels, expected 400", black);
    page_free(&p);
    free(pdf.p);
}

static void t_rotate(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.page_extra = "/Rotate 90";
    f.content = "0 0 1 rg 20 20 100 40 re f";
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "rotate: status %d", st);
    CHECK(p.width == 100 && p.height == 200, "rotate: page is %dx%d, expected 100x200", p.width,
          p.height);
    // with /Rotate 90 device x is the user y and device y the user x
    check_px("rotate inside", &p, 40, 70, 0, 0, 255, 0);
    check_px("rotate outside x", &p, 70, 70, 255, 255, 255, 0);
    check_px("rotate outside y", &p, 40, 10, 255, 255, 255, 0);
    int blue = count_colour(&p, 0, 0, 255, 0);
    CHECK(blue == 4000, "rotate: %d blue pixels, expected 4000", blue);
    page_free(&p);
    free(pdf.p);
}

static void t_image(void)
{
    static const uint8_t rgb[12] = {
        255, 0, 0,  0, 255, 0,
        0, 0, 255,  0, 0, 0,
    };
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.resources = "/XObject << /Im0 5 0 R >>";
    f.content = "q 100 0 0 100 0 0 cm /Im0 Do Q";
    f.obj_dict[0] = "/Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceRGB"
                    " /BitsPerComponent 8";
    f.obj_data[0] = rgb;
    f.obj_len[0] = sizeof(rgb);
    f.nobj = 1;
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "image: status %d (%s)", st, pdf_strerror(st));
    check_px("image top left", &p, 25, 25, 255, 0, 0, 0);
    check_px("image top right", &p, 75, 25, 0, 255, 0, 0);
    check_px("image bottom left", &p, 25, 75, 0, 0, 255, 0);
    check_px("image bottom right", &p, 75, 75, 0, 0, 0, 0);
    check_px("image outside", &p, 150, 50, 255, 255, 255, 0);
    page_free(&p);
    free(pdf.p);
}

static int enc_write(void *user, const uint8_t *data, size_t len)
{
    buf_add((buf_t *)user, data, len);
    return 0;
}

// A 32x32 JPEG with four solid 16x16 quadrants, drawn 20x20 points large so
// the decoder runs at full resolution.
static void t_jpeg(void)
{
    const int w = 32, h = 32;
    uint8_t *rgb = malloc((size_t)w * h * 3);
    if (!rgb) {
        CHECK(0, "jpeg: out of memory");
        return;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t *q = rgb + ((size_t)y * w + x) * 3;
            int quad = (x >= 16 ? 1 : 0) + (y >= 16 ? 2 : 0);
            q[0] = quad == 0 ? 255 : 0;
            q[1] = quad == 1 ? 255 : 0;
            q[2] = quad == 2 ? 255 : 0;
            if (quad == 3)
                q[0] = q[1] = q[2] = 255;
        }
    }
    buf_t jpg = {0};
    jpeg_enc_t *e = jpeg_enc_create_ex(w, h, 92, 0, false, enc_write, &jpg);
    CHECK(e != NULL, "jpeg: encoder did not start");
    if (!e) {
        free(rgb);
        return;
    }
    for (int y = 0; y < h; y++)
        jpeg_enc_add_line(e, rgb + (size_t)y * w * 3);
    jpeg_enc_finish(e);
    jpeg_enc_free(e);
    free(rgb);

    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.resources = "/XObject << /Im0 5 0 R >>";
    f.content = "q 20 0 0 20 0 0 cm /Im0 Do Q";
    f.obj_dict[0] = "/Type /XObject /Subtype /Image /Width 32 /Height 32 /ColorSpace /DeviceRGB"
                    " /BitsPerComponent 8 /Filter /DCTDecode";
    f.obj_data[0] = jpg.p;
    f.obj_len[0] = jpg.n;
    f.nobj = 1;
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "jpeg: status %d (%s)", st, pdf_strerror(st));
    // the image occupies device x 0..19, y 80..99 (page height 100)
    check_px("jpeg red", &p, 5, 85, 255, 0, 0, 32);
    check_px("jpeg green", &p, 15, 85, 0, 255, 0, 32);
    check_px("jpeg blue", &p, 5, 95, 0, 0, 255, 40);
    check_px("jpeg white", &p, 15, 95, 255, 255, 255, 16);
    check_px("jpeg outside", &p, 50, 85, 255, 255, 255, 0);
    page_free(&p);
    free(pdf.p);
    free(jpg.p);
}

static void t_bands(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 2000]";
    // one rectangle in the first band and one in the last
    f.content = "0 0 1 rg 0 1960 200 40 re f 0 g 0 0 200 40 re f";
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "bands: status %d", st);
    CHECK(p.height == 2000 && p.lines == 2000, "bands: %d lines of %d", p.lines, p.height);
    check_px("bands first band", &p, 100, 20, 0, 0, 255, 0);
    check_px("bands middle", &p, 100, 1000, 255, 255, 255, 0);
    check_px("bands last band", &p, 100, 1980, 0, 0, 0, 0);
    check_px("bands above last", &p, 100, 1950, 255, 255, 255, 0);
    page_free(&p);
    free(pdf.p);
}

static void t_form(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.resources = "/XObject << /Fm0 5 0 R >>";
    f.content = "q 1 0 0 1 10 10 cm /Fm0 Do Q";
    // the form paints a 50x50 square in its own space
    static const char form[] = "0 0 1 rg 0 0 50 50 re f";
    f.obj_dict[0] = "/Type /XObject /Subtype /Form /BBox [0 0 50 50]";
    f.obj_data[0] = (const uint8_t *)form;
    f.obj_len[0] = sizeof(form) - 1;
    f.nobj = 1;
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "form: status %d (%s)", st, pdf_strerror(st));
    // user (10..60, 10..60) -> device x 10..59, y 40..89
    check_px("form inside", &p, 35, 65, 0, 0, 255, 0);
    check_px("form outside", &p, 5, 65, 255, 255, 255, 0);
    check_px("form outside right", &p, 70, 65, 255, 255, 255, 0);
    int blue = count_colour(&p, 0, 0, 255, 0);
    CHECK(blue == 2500, "form: %d blue pixels, expected 2500", blue);
    page_free(&p);
    free(pdf.p);
}

static void t_truncated(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.content = "0 0 1 rg 20 20 100 40 re f";
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    // every prefix must be handled without crashing; most are simply invalid
    for (size_t cut = 8; cut < pdf.n; cut += (pdf.n / 23) + 1) {
        buf_t part = {0};
        buf_add(&part, pdf.p, cut);
        pdf_doc_t *doc = NULL;
        int st = pdf_open(&doc, part.p, part.n, NULL);
        if (st == PDF_OK) {
            page_t p;
            memset(&p, 0, sizeof(p));
            int st2 = pdf_render_page(doc, 0, 72, true, &cap_sink, &p);
            CHECK(st2 == PDF_OK || st2 == PDF_ERR_FORMAT || st2 == PDF_ERR_UNSUPPORTED ||
                      st2 == PDF_ERR_MEMORY || st2 == PDF_ERR_RANGE,
                  "truncated at %zu: render status %d", cut, st2);
            page_free(&p);
        }
        pdf_close(doc);
        free(part.p);
    }
    free(pdf.p);
}

static void t_roundtrip(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.content = "0 0 1 rg 20 20 100 40 re f 0 g 4 w 10 90 m 190 90 l S"
                " 0.5 g 120 10 60 20 re f";
    buf_t pdf = {0};
    build_pdf(&f, &pdf);
    roundtrip("roundtrip colour", &pdf, 72, true);
    roundtrip("roundtrip gray", &pdf, 72, false);
    roundtrip("roundtrip 150 dpi", &pdf, 150, true);
    free(pdf.p);

    // an all white page exercises the "rest of the line is white" packets
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.content = "";
    buf_t blank = {0};
    build_pdf(&f, &blank);
    roundtrip("roundtrip blank", &blank, 72, true);
    free(blank.p);
}

// --- text ----------------------------------------------------------------

static uint8_t *read_file(const char *path, size_t *len);

#ifdef PDF_HAVE_FREETYPE
// Glyph index of a code point in the font program, so the Type0 fixture can
// address the same glyph as the simple font fixture.
static unsigned gid_of(const uint8_t *font, size_t len, unsigned uni)
{
    FT_Library lib;
    if (FT_Init_FreeType(&lib))
        return 0;
    unsigned g = 0;
    FT_Face face;
    if (!FT_New_Memory_Face(lib, (const FT_Byte *)font, (FT_Long)len, 0, &face)) {
        g = FT_Get_Char_Index(face, uni);
        FT_Done_Face(face);
    }
    FT_Done_FreeType(lib);
    return g;
}
#endif

// Draws "H" and "HH" with an embedded TrueType program, then the same glyph
// through a Type0 / Identity-H font: all three must land where the metrics say.
static void t_text(const char *font_path)
{
    size_t flen = 0;
    uint8_t *font = font_path ? read_file(font_path, &flen) : NULL;
    if (!font) {
        printf("skip text (no font file given)\n");
        return;
    }

    char fdict[64];
    snprintf(fdict, sizeof(fdict), "/Length1 %zu", flen);

    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.resources = "/Font << /F1 7 0 R >>";
    f.content = "BT /F1 24 Tf 10 40 Td (H) Tj ET";
    f.obj_dict[0] = fdict;
    f.obj_data[0] = font;
    f.obj_len[0] = flen;
    f.obj_body[1] = "<< /Type /FontDescriptor /FontName /F1 /Flags 4 /FontBBox [0 -200 1000 900]"
                    " /ItalicAngle 0 /Ascent 900 /Descent -200 /CapHeight 700 /StemV 80"
                    " /FontFile2 5 0 R >>";
    f.obj_body[2] = "<< /Type /Font /Subtype /TrueType /BaseFont /F1 /FirstChar 32 /LastChar 126"
                    " /FontDescriptor 6 0 R /Encoding /WinAnsiEncoding >>";
    f.nobj = 3;

    buf_t pdf = {0};
    build_pdf(&f, &pdf);
    page_t one;
    int st = render(&pdf, 0, 72, true, &one);
    CHECK(st == PDF_OK, "text: status %d (%s)", st, pdf_strerror(st));
    int box1[4] = {0, 0, 0, 0};
    int has1 = ink_bbox(&one, box1);

    f.content = "BT /F1 24 Tf 10 40 Td (HH) Tj ET";
    buf_t pdf2 = {0};
    build_pdf(&f, &pdf2);
    page_t two;
    st = render(&pdf2, 0, 72, true, &two);
    CHECK(st == PDF_OK, "text HH: status %d", st);
    int box2[4] = {0, 0, 0, 0};
    int has2 = ink_bbox(&two, box2);

#ifdef PDF_HAVE_FREETYPE
    CHECK(has1, "text: nothing was drawn");
    if (has1) {
        // baseline at device y = 60, the glyph box starts at x = 10
        CHECK(box1[0] >= 9 && box1[0] <= 14, "text: ink starts at x=%d", box1[0]);
        CHECK(box1[3] <= 61 && box1[3] >= 40, "text: ink ends at y=%d", box1[3]);
        CHECK(box1[2] < 120, "text: ink reaches x=%d", box1[2]);
        int outside = ink_in(&one, 0, 0, 200, 100) - ink_in(&one, 5, 25, 130, 70);
        CHECK(outside == 0, "text: %d inked pixels outside the text box", outside);
    }
    CHECK(has2 && box2[2] > box1[2] + 3, "text: two glyphs reach x=%d, one reaches x=%d", box2[2],
          box1[2]);
#else
    CHECK(!has1 && !has2, "text: glyphs drawn without FreeType");
#endif

    // the same glyph through Type0 / Identity-H, where the code is the glyph
    // index itself
#ifdef PDF_HAVE_FREETYPE
    unsigned gid = gid_of(font, flen, 'H');
    CHECK(gid != 0, "text: the font has no glyph for 'H'");
    if (gid) {
        char hex[32];
        snprintf(hex, sizeof(hex), "%04X", gid);
        char content[128];
        snprintf(content, sizeof(content), "BT /F1 24 Tf 10 40 Td <%s> Tj ET", hex);

        fixture_t g;
        memset(&g, 0, sizeof(g));
        g.mediabox = "[0 0 200 100]";
        g.resources = "/Font << /F1 8 0 R >>";
        g.content = content;
        g.obj_dict[0] = fdict;
        g.obj_data[0] = font;
        g.obj_len[0] = flen;
        g.obj_body[1] = f.obj_body[1];
        g.obj_body[2] = "<< /Type /Font /Subtype /CIDFontType2 /BaseFont /F1"
                        " /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >>"
                        " /FontDescriptor 6 0 R /DW 1000 /CIDToGIDMap /Identity >>";
        g.obj_body[3] = "<< /Type /Font /Subtype /Type0 /BaseFont /F1 /Encoding /Identity-H"
                        " /DescendantFonts [7 0 R] >>";
        g.nobj = 4;

        buf_t pdf3 = {0};
        build_pdf(&g, &pdf3);
        page_t three;
        st = render(&pdf3, 0, 72, true, &three);
        CHECK(st == PDF_OK, "text Type0: status %d (%s)", st, pdf_strerror(st));
        int box3[4] = {0, 0, 0, 0};
        int has3 = ink_bbox(&three, box3);
        CHECK(has3, "text Type0: nothing was drawn");
        if (has3 && has1) {
            CHECK(box3[0] == box1[0] && box3[1] == box1[1] && box3[2] == box1[2] &&
                      box3[3] == box1[3],
                  "text Type0: ink box %d,%d,%d,%d, simple font %d,%d,%d,%d", box3[0], box3[1],
                  box3[2], box3[3], box1[0], box1[1], box1[2], box1[3]);
        }
        page_free(&three);
        free(pdf3.p);
    }
#endif

    page_free(&one);
    page_free(&two);
    free(pdf.p);
    free(pdf2.p);
    free(font);
}

// --- real documents -------------------------------------------------------

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (n <= 0) {
        fclose(fp);
        return NULL;
    }
    uint8_t *p = malloc((size_t)n);
    if (!p) {
        fclose(fp);
        return NULL;
    }
    if (fread(p, 1, (size_t)n, fp) != (size_t)n) {
        free(p);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *len = (size_t)n;
    return p;
}

static void smoke(const char *path)
{
    size_t len = 0;
    uint8_t *data = read_file(path, &len);
    if (!data) {
        printf("skip %s (cannot read)\n", path);
        return;
    }
    pdf_doc_t *doc = NULL;
    int st = pdf_open(&doc, data, len, NULL);
    printf("%s: %zu bytes, open %s", path, len, pdf_strerror(st));
    if (st != PDF_OK) {
        printf("\n");
        free(data);
        return;
    }
    int pages = pdf_page_count(doc);
    printf(", %d pages\n", pages);

    for (int i = 0; i < pages && i < 8; i++) {
        double w_pt = 0, h_pt = 0;
        pdf_page_size(doc, i, &w_pt, &h_pt);
        page_t p;
        memset(&p, 0, sizeof(p));
        int st2 = pdf_render_page(doc, i, 72, false, &cap_sink, &p);
        printf("  page %d: %.0fx%.0f pt, render %s", i + 1, w_pt, h_pt, pdf_strerror(st2));
        if (st2 == PDF_OK)
            printf(", %dx%d px, %d inked pixels", p.width, p.height, ink_in(&p, 0, 0, p.width, p.height));
        printf("\n");
        CHECK(st2 == PDF_OK, "%s page %d: render status %d", path, i + 1, st2);
        page_free(&p);
    }

    // what the display list of each page costs, at 72 and at 300 dpi
    for (int i = 0; i < pages && i < 16; i++) {
        for (int dpi = 72; dpi <= 300; dpi += 228) {
            pdf_render_t r;
            int st2 = pdf_render_build(doc, i, dpi, &r);
            if (st2 == PDF_OK) {
                printf("  page %d at %d dpi: display list %zu bytes, %d ops\n", i + 1, dpi, r.mem,
                       r.nops);
                pdf_render_free(&r);
            } else {
                printf("  page %d at %d dpi: display list failed: %s\n", i + 1, dpi,
                       pdf_strerror(st2));
            }
        }
    }

    // the whole document as PWG, decoded again by the airprint decoder
    buf_t pwg = {0};
    st = pdf_render_pwg(doc, 72, false, wr, &pwg);
    CHECK(st == PDF_OK, "%s: pwg status %d (%s)", path, st, pdf_strerror(st));
    if (st == PDF_OK && !pwg.oom) {
        page_t first;
        memset(&first, 0, sizeof(first));
        int st3 = pdf_render_page(doc, 0, 72, false, &cap_sink, &first);
        if (st3 == PDF_OK) {
            cmp_t c;
            memset(&c, 0, sizeof(c));
            c.want = &first;
            c.stop_after = 1;
            reader_ctx_t rc = {pwg.p, pwg.n, 0};
            int rc2 = raster_decode(rd_fn, &rc, &cmp_cb, &c);
            CHECK(c.bad == 0, "%s: first page differs after the PWG round trip", path);
            CHECK(rc2 == 1, "%s: raster_decode returned %d (%s)", path, rc2, raster_strerror(rc2));
            page_free(&first);
        }
    }
    printf("  pwg: %zu bytes\n", pwg.n);
    free(pwg.p);
    pdf_close(doc);
    free(data);
}

// --- tick hook (pdf_sink_t.tick) -------------------------------------------

typedef struct {
    page_t page;
    int ticks;
    int stop_after;         // -1: never stop
} tick_t;

static int tp_begin(void *user, const pdf_page_raster_t *pg) { return cap_begin(&((tick_t *)user)->page, pg); }
static int tp_line(void *user, int y, const uint8_t *px) { return cap_line(&((tick_t *)user)->page, y, px); }
static int tp_end(void *user, const pdf_page_raster_t *pg) { return cap_end(&((tick_t *)user)->page, pg); }

static int tp_tick(void *user)
{
    tick_t *t = user;
    t->ticks++;
    return t->stop_after >= 0 && t->ticks > t->stop_after;
}

static const pdf_sink_t tick_sink = {tp_begin, tp_line, tp_end, tp_tick};

// A red/blue PNG-Up image bigger than the parser budget. Stored DEFLATE
// blocks keep this test independent of libz. Neither scanlines nor block
// headers line up with the inflater window. Include a partial final tile.
static void t_streamed_photo(void)
{
    enum { W = 2051, H = 1551, STRIDE = 1 + W * 3 };
    buf_t z = {0};
    const uint8_t header[] = {0x78, 1};
    buf_add(&z, header, sizeof(header));
    unsigned a = 1, b = 0;
    for (int y = 0; y < H; y++) {
        uint8_t row[STRIDE] = {2};
        if (!y || y == H / 2)
            for (int x = 0; x < W; x++) {
                row[1+3*x] = y ? 1 : 255;
                row[3+3*x] = y ? 255 : 0;
            }
        const uint8_t block[] = {y == H-1, STRIDE & 255, STRIDE >> 8,
                                 255 - (STRIDE & 255), 255 - (STRIDE >> 8)};
        buf_add(&z, block, sizeof(block));
        buf_add(&z, row, sizeof(row));
        for (int x = 0; x < STRIDE; x++) {
            a = (a + row[x]) % 65521;
            b = (b + a) % 65521;
        }
    }
    uint8_t check[] = {b >> 8, b & 255, a >> 8, a & 255};
    buf_add(&z, check, sizeof(check));
    fixture_t f = {.mediabox = "[0 0 72 72]", .resources = "/XObject << /Im 5 0 R >>",
                   .content = "q 72 0 0 72 0 0 cm /Im Do Q", .nobj = 1};
    f.obj_dict[0] = "/Type /XObject /Subtype /Image /Width 2051 /Height 1551 "
                    "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter [/Fl] "
                    "/DecodeParms [<< /Predictor 15 /Columns 2051 /Colors 3 >>]";
    f.obj_data[0] = z.p;
    f.obj_len[0] = z.n;
    buf_t pdf = {0};
    build_pdf(&f, &pdf);
    pdf_doc_t *doc = NULL;
    int st = pdf_open(&doc, pdf.p, pdf.n, NULL);
    CHECK(st == PDF_OK, "stream image open: %d", st);
    if (doc) {
        tick_t t = {.stop_after = 2};
        st = pdf_render_page(doc, 0, 600, false, &tick_sink, &t);
        CHECK(st == PDF_ERR_STOPPED && !t.page.pages, "stream cancel before page: %d", st);
        page_free(&t.page);
        for (int color = 0; color < 2; color++) {
            page_t p = {0};
            st = pdf_render_page(doc, 0, 600, color, &cap_sink, &p);
            CHECK(st == PDF_OK && p.lines == 600, "stream render: %d, lines %d", st, p.lines);
            check_px("stream red", &p, 20, 10, color ? 255 : 77, color ? 0 : 77, color ? 0 : 77, 1);
            check_px("stream blue", &p, 550, 580, color ? 0 : 29, color ? 0 : 29, color ? 255 : 29, 1);
            page_free(&p);
        }
        pdf_close(doc);
    }
    free(pdf.p);
    // An Android-style soft mask must not send the RGB image back through
    // full-stream inflation. This mask uses a different resolution.
    static const uint8_t alpha[] = {0, 255};
    const char *plain = f.obj_dict[0];
    f.obj_dict[0] = "/Type /XObject /Subtype /Image /Width 2051 /Height 1551 "
                    "/ColorSpace /MobileRGB /BitsPerComponent 8 /Filter /FlateDecode "
                    "/ImageMask false /SMask 6 0 R "
                    "/DecodeParms << /Predictor 15 /Columns 2051 /Colors 3 >>";
    f.resources = "/XObject << /Im 5 0 R >> /ColorSpace << /MobileRGB /DeviceRGB >>";
    f.obj_dict[1] = "/Type /XObject /Subtype /Image /Width 2 /Height 1 "
                    "/ColorSpace /DeviceGray /BitsPerComponent 8";
    f.obj_data[1] = alpha;
    f.obj_len[1] = sizeof(alpha);
    f.nobj = 2;
    pdf = (buf_t){0};
    build_pdf(&f, &pdf);
    page_t masked = {0};
    st = render(&pdf, 0, 600, false, &masked);
    CHECK(st == PDF_OK && masked.lines == 600, "stream mask status %d", st);
    check_px("masked left", &masked, 120, 120, 255, 255, 255, 0);
    check_px("masked top right", &masked, 480, 120, 77, 77, 77, 1);
    check_px("masked bottom right", &masked, 480, 480, 29, 29, 29, 1);
    page_free(&masked);
    free(pdf.p);

    // A truncated mask must stop before page_begin instead of silently
    // printing pixels that were supposed to be transparent.
    f.obj_len[1] = 1;
    pdf = (buf_t){0};
    build_pdf(&f, &pdf);
    st = render(&pdf, 0, 600, false, &masked);
    CHECK(st == PDF_ERR_FORMAT && !masked.pages, "truncated alpha: %d", st);
    page_free(&masked);
    free(pdf.p);

    f.nobj = 1;
    f.obj_dict[0] = plain;
    z.p[7] = 5; // invalid PNG row filter
    pdf = (buf_t){0};
    build_pdf(&f, &pdf);
    doc = NULL;
    st = pdf_open(&doc, pdf.p, pdf.n, NULL);
    CHECK(st == PDF_OK, "broken stream open: %d", st);
    if (doc) {
        page_t p = {0};
        st = pdf_render_page(doc, 0, 600, false, &cap_sink, &p);
        CHECK(st == PDF_ERR_FORMAT && !p.pages && !strcmp(pdf_error_stage(doc), "pdf-flate-image"),
              "broken stream: status %d, stage %s", st, pdf_error_stage(doc));
        pdf_close(doc);
        page_free(&p);
    }
    free(pdf.p);
    free(z.p);
}

// Check gray image sampling on top of a nonuniform background. A repeated
// source row can be copied only if none of its pixels depend on that background.
static void t_gray_transforms(void)
{
    static const float transforms[][6] = {
        {0.125f, 0, 0, 0.125f, -0.2f, -0.1f},
        {-0.125f, 0, 0, -0.125f, 4.2f, 3.1f},
        {0, 0.1f, -0.166f, 0, 4.2f, -0.1f},
        {0, -0.1f, 0.166f, 0, -0.2f, 3.1f},
    };
    uint8_t source[] = {0, 17, 127, 255, 212, 64, 112, 9, 98, 199, 123, 233};
    uint8_t alpha[] = {0, 16, 128, 255, 255, 255, 255, 255, 42, 0, 255, 1};
    pdf_op_t ops[2] = {
        {.type = PDF_OP_FILL, .bbox = {0, 5, 38, 18}, .clip = {0, 0, 38, 28}},
        {.type = PDF_OP_IMAGE, .bbox = {0, 0, 38, 28}, .clip = {2, 1, 36, 26},
         .img = {.width = 4, .height = 3, .comps = 1, .data = source}},
    };
    pdf_pt_t pts[] = {{0,5}, {38,5}, {38,18}, {0,18}};
    int count = 4;
    ops[0].path = (pdf_path_t){.pts = pts, .npts = 4, .sub = &count, .nsub = 1};
    pdf_render_t r = {.width = 38, .height = 28, .page = 1, .dpi = 600, .ops = ops, .nops = 2};
    for (size_t i = 0; i < sizeof(transforms)/sizeof(transforms[0]); i++) {
        memcpy(ops[1].m, transforms[i], sizeof(ops[1].m));
        for (int mask = 0; mask < 2; mask++) {
            ops[1].alpha = mask ? alpha : NULL;
            page_t p = {0};
            int st = pdf_render_run(&r, 1, &cap_sink, &p);
            CHECK(st == PDF_OK && p.lines == 28, "gray transform %d", st);
            int bad = 0;
            for (int y = 0; p.px && y < 28; y++) {
                for (int x = 0; x < 38; x++) {
                    int expected = y >= 5 && y < 18 ? 0 : 255;
                    float u, v;
                    pdf_mat_apply(ops[1].m, x + 0.5f, y + 0.5f, &u, &v);
                    if (x >= 2 && x < 36 && y >= 1 && y < 26 && u >= 0 && u < 4 && v >= 0 && v < 3) {
                        int pos = (int)v * 4 + (int)u;
                        expected += (source[pos] - expected) * (mask ? alpha[pos] : 255) / 255;
                    }
                    bad += p.px[y * 38 + x] != expected;
                }
            }
            CHECK(!bad, "gray transform %d mask %d: %d differing pixels", (int)i, mask, bad);
            page_free(&p);
        }
    }
}

static void t_indexed_photo(void)
{
    // 1-bit indexed pixels, MSB first. Each row is padded to a full byte.
    static const uint8_t indices[] = {0x40, 0xa0};
    fixture_t f = {.mediabox = "[0 0 90 60]", .resources = "/XObject << /Im 5 0 R >>",
                   .content = "q 90 0 0 60 0 0 cm /Im Do Q", .nobj = 1};
    f.obj_dict[0] = "/Type /XObject /Subtype /Image /Width 3 /Height 2 "
                    "/ColorSpace [/Indexed /DeviceRGB 1 <FF000000FF00>] /BitsPerComponent 1";
    f.obj_data[0] = indices;
    f.obj_len[0] = sizeof(indices);
    buf_t pdf = {0};
    build_pdf(&f, &pdf);
    page_t p = {0};
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK && p.lines == 60, "packed palette status %d", st);
    check_px("indexed red", &p, 15, 15, 255, 0, 0, 0);
    check_px("indexed green", &p, 45, 15, 0, 255, 0, 0);
    check_px("indexed second row", &p, 75, 45, 0, 255, 0, 0);
    page_free(&p);
    free(pdf.p);
}

static void t_tick(void)
{
    // Enough operators to pass the interpreter's tick interval several times.
    const size_t cap = 2000 * 32 + 1;
    char *content = malloc(cap);
    if (!content) {
        CHECK(0, "tick: out of memory");
        return;
    }
    size_t at = 0;
    for (int i = 0; i < 2000 && at + 32 < cap; i++)
        at += (size_t)snprintf(content + at, cap - at, "1 0 0 1 0 0 cm 0 0 10 10 re f\n");

    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.content = content;
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    pdf_doc_t *doc = NULL;
    int st = pdf_open(&doc, pdf.p, pdf.n, NULL);
    CHECK(st == PDF_OK, "tick: open status %d (%s)", st, pdf_strerror(st));

    tick_t run = {.stop_after = -1};
    st = pdf_render_page(doc, 0, 72, true, &tick_sink, &run);
    CHECK(st == PDF_OK, "tick: status %d (%s)", st, pdf_strerror(st));
    CHECK(run.ticks > 0, "tick: the hook was never called");
    CHECK(run.page.lines == 100, "tick: %d lines of 100", run.page.lines);

    // A stop while the content stream is interpreted must not start a page.
    tick_t stop = {.stop_after = 0};
    st = pdf_render_page(doc, 0, 72, true, &tick_sink, &stop);
    CHECK(st == PDF_ERR_STOPPED, "tick: a stop during interpretation gave %d (%s)", st, pdf_strerror(st));
    CHECK(stop.page.pages == 0, "tick: %d pages started after the stop", stop.page.pages);

    page_free(&run.page);
    page_free(&stop.page);
    pdf_close(doc);
    free(pdf.p);
    free(content);

    // The same hook between two raster bands: one band is delivered, then it stops.
    fixture_t tall;
    memset(&tall, 0, sizeof(tall));
    tall.mediabox = "[0 0 200 400]";
    tall.content = "0 0 1 rg 20 20 100 40 re f";
    buf_t pdf2 = {0};
    build_pdf(&tall, &pdf2);
    doc = NULL;
    st = pdf_open(&doc, pdf2.p, pdf2.n, NULL);
    CHECK(st == PDF_OK, "tick band: open status %d (%s)", st, pdf_strerror(st));
    tick_t band = {.stop_after = 1};
    st = pdf_render_page(doc, 0, 72, true, &tick_sink, &band);
    CHECK(st == PDF_ERR_STOPPED, "tick band: status %d (%s)", st, pdf_strerror(st));
    CHECK(band.page.pages == 1, "tick band: %d pages started", band.page.pages);
    CHECK(band.page.lines == 128, "tick band: %d lines before the stop, expected 128", band.page.lines);
    page_free(&band.page);
    pdf_close(doc);
    free(pdf2.p);
}
static void t_nonfinite_coords(void)
{
    fixture_t f;
    memset(&f, 0, sizeof(f));
    f.mediabox = "[0 0 200 100]";
    f.content = "q 0 10 m 1e39 20 l 10 30 l f 1e39 0 0 1e39 0 0 cm 0 0 10 10 re f Q "
                "0 0 0 rg 10 10 20 20 re f";
    buf_t pdf = {0};
    build_pdf(&f, &pdf);

    page_t p;
    int st = render(&pdf, 0, 72, true, &p);
    CHECK(st == PDF_OK, "nonfinite coords: status %d", st);
    check_px("nonfinite valid rect", &p, 15, 75, 0, 0, 0, 0);
    page_free(&p);
    free(pdf.p);
}

int main(int argc, char **argv)
{
    const char *font_path = getenv("PDF_RENDER_FONT");
    for (int i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--font"))
            font_path = argv[i + 1];
    }

    t_rect();
    t_fill_rules();
    t_clip();
    t_colours();
    t_stroke();
    t_rotate();
    t_image();
    t_streamed_photo();
    t_indexed_photo();
    t_gray_transforms();
    t_jpeg();
    t_bands();
    t_form();
    t_truncated();
    t_tick();
    t_nonfinite_coords();
    t_roundtrip();
    t_text(font_path);

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--font")) {
            i++;
            continue;
        }
        smoke(argv[i]);
    }

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
