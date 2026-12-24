// PWG raster (RaS2) writer. The page header follows the field order of
// cups_page_header2_t as PWG 5102.4 defines it, which is what CUPS writes and
// what components/airprint/raster.c reads back.
#include "render.h"

#define PWG_HEADER_SIZE 1796

typedef struct {
    pdf_write_fn write;
    void *ctx;
    uint8_t *out;
    size_t out_cap;
    uint8_t *line;
    int width, bpp;
    int failed;
} pwg_sink_t;

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void pwg_header(uint8_t *h, int width, int height, int dpi, int bpp)
{
    memset(h, 0, PWG_HEADER_SIZE);
    memcpy(h, "PwgRaster", 9);               // MediaClass
    be32(h + 276, (uint32_t)dpi);             // HWResolution[0]
    be32(h + 280, (uint32_t)dpi);             // HWResolution[1]
    be32(h + 372, (uint32_t)width);           // cupsWidth
    be32(h + 376, (uint32_t)height);          // cupsHeight
    be32(h + 384, 8);                         // cupsBitsPerColor
    be32(h + 388, (uint32_t)(bpp * 8));       // cupsBitsPerPixel
    be32(h + 392, (uint32_t)(width * bpp));   // cupsBytesPerLine
    be32(h + 396, 0);                         // cupsColorOrder: chunky
    be32(h + 400, bpp == 1 ? 18u : 19u);      // cupsColorSpace: sgray_8 / srgb_8
    be32(h + 420, (uint32_t)bpp);             // cupsNumColors
}

// One line of PWG data: a repeat count, then run and literal packets.
static size_t pwg_encode(uint8_t *out, const uint8_t *px, int width, int bpp)
{
    size_t o = 0;
    int i = 0;
    while (i < width) {
        int run = 1;
        while (i + run < width && run < 128 &&
               !memcmp(px + (size_t)(i + run) * bpp, px + (size_t)i * bpp, (size_t)bpp))
            run++;
        if (run >= 3) {
            out[o++] = (uint8_t)(run - 1);
            memcpy(out + o, px + (size_t)i * bpp, (size_t)bpp);
            o += (size_t)bpp;
            i += run;
            continue;
        }
        int start = i, n = 0;
        while (i < width && n < 128) {
            int r2 = 1;
            while (i + r2 < width && r2 < 3 &&
                   !memcmp(px + (size_t)(i + r2) * bpp, px + (size_t)i * bpp, (size_t)bpp))
                r2++;
            if (r2 >= 3 && n > 0)
                break;
            i++;
            n++;
        }
        out[o++] = (uint8_t)(257 - n);
        memcpy(out + o, px + (size_t)start * bpp, (size_t)n * bpp);
        o += (size_t)n * bpp;
    }
    return o;
}

static int pwg_begin(void *user, const pdf_page_raster_t *pg)
{
    pwg_sink_t *s = user;
    s->width = pg->width;
    s->bpp = pg->bytes_pp;
    s->out_cap = (size_t)pg->width * (size_t)(pg->bytes_pp + 1) + 64;
    s->out = malloc(s->out_cap);
    s->line = malloc((size_t)pg->width * (size_t)pg->bytes_pp);
    if (!s->out || !s->line)
        return 1;

    uint8_t header[PWG_HEADER_SIZE];
    pwg_header(header, pg->width, pg->height, pg->dpi, pg->bytes_pp);
    if (s->write(s->ctx, header, sizeof(header))) {
        s->failed = 1;
        return 1;
    }
    return 0;
}

static int pwg_line(void *user, int y, const uint8_t *pixels)
{
    (void)y;
    pwg_sink_t *s = user;
    if (s->failed)
        return 1;

    size_t n;
    if (!pixels) {
        s->out[0] = 128;                      // the rest of the line is white
        n = 1;
    } else {
        n = pwg_encode(s->out, pixels, s->width, s->bpp);
    }
    uint8_t repeat = 0;
    if (s->write(s->ctx, &repeat, 1) || s->write(s->ctx, s->out, n)) {
        s->failed = 1;
        return 1;
    }
    return 0;
}

static int pwg_end(void *user, const pdf_page_raster_t *pg)
{
    (void)pg;
    pwg_sink_t *s = user;
    free(s->out);
    free(s->line);
    s->out = s->line = NULL;
    return s->failed ? 1 : 0;
}

int pdf_render_pwg(pdf_doc_t *doc, int dpi, bool color, pdf_write_fn write, void *ctx)
{
    if (!doc || !write)
        return PDF_ERR_FORMAT;
    if (write(ctx, (const uint8_t *)"RaS2", 4))
        return PDF_ERR_STOPPED;

    const pdf_sink_t sink = {pwg_begin, pwg_line, pwg_end, NULL};
    for (int page = 0; page < doc->npages; page++) {
        pwg_sink_t s;
        memset(&s, 0, sizeof(s));
        s.write = write;
        s.ctx = ctx;
        int st = pdf_render_page(doc, page, dpi, color, &sink, &s);
        if (st != PDF_OK) {
            free(s.out);
            free(s.line);
            return st;
        }
    }
    return PDF_OK;
}