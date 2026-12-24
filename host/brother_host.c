// Brother HBP jobs: fixtures for tools/check_brother_print.py, and the byte
// stream checked against what Brother's own Linux filter (rawtobr3) sends:
// exact head and tail, band framing, and the raster decoded back to the page.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "printer_driver.h"

static int write_file(void *ctx, const uint8_t *data, size_t len)
{
    return fwrite(data, 1, len, ctx) == len ? 0 : -1;
}

static int flush_file(void *ctx, const char *what)
{
    assert(!what);  // Never wait for a Canon IVEC response.
    return fflush(ctx);
}

static int fail_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx; (void)data; (void)len;
    return -1;
}

typedef struct {
    uint8_t *b;
    size_t n, cap;
} buf_t;

static int put(void *ctx, const uint8_t *d, size_t n)
{
    buf_t *s = ctx;
    if (s->n + n > s->cap)
        assert((s->b = realloc(s->b, s->cap = (s->n + n) * 2)));
    memcpy(s->b + s->n, d, n);
    s->n += n;
    return 0;
}

static bool contains(const buf_t *s, const char *needle)
{
    size_t n = strlen(needle);
    for (size_t i = 0; i + n <= s->n; i++)
        if (!memcmp(s->b + i, needle, n))
            return true;
    return false;
}

// ---- fixtures for the Python decoder ------------------------------------

static void print_fixture(const printer_driver_t *drv, const char *dir, const char *name,
                          int dpi, int paper, bool blank)
{
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    assert(n > 0 && n < (int)sizeof(path));
    FILE *f = fopen(path, "wb");
    assert(f);
    const printer_io_t io = {.write = write_file, .sync = flush_file, .ctx = f};
    void *job = drv->job_begin(drv, &io, dpi, paper);
    assert(job);
    int w = paper ? 2550 : (dpi == 600 ? 4961 : 2480);
    int h = paper ? 3300 : (dpi == 600 ? 7016 : 3508);
    bool dense = strstr(name, "dense") != NULL;
    int pages = dpi == 600 && !blank && !dense ? 2 : 1;
    for (int page = 0; page < pages; ++page) {
        int channels = page == 1 ? 3 : 1;
        uint8_t *line = malloc((size_t)w * channels);
        assert(line);
        assert(drv->page_begin(job, w, h, channels) == 0);
        for (int y = 0; y < h; ++y) {
            const uint8_t *px = NULL;
            if (!blank && y >= (dpi == 600 ? 130 : 64) && y < (dpi == 600 ? 210 : 82)) {
                memset(line, 255, (size_t)w * channels);
                for (int x = 0; x < w; ++x) {
                    // Stripes with first/last differences separated by >255
                    // bytes, long identical rows, then a few mixed-density dots.
                    bool mark = ((x / 13 + (y < 165 ? y : 0) + page) % 5 == 1) || x < 13;
                    if (dense)
                        mark = ((x * 73 + y * 37 + x * y * 11) % 257) < 128;
                    if (mark)
                        memset(line + x * channels, 0, (size_t)channels);
                    else if (!dense && y == 185 && (x >= 220 && x < 255))
                        memset(line + x * channels, 128, (size_t)channels);
                }
                px = line;
            }
            assert(drv->page_line(job, y, px) == 0);
        }
        assert(drv->page_end(job) == 0);
        free(line);
    }
    assert(drv->job_end(job) == 0);
    assert(fclose(f) == 0);
}

// ---- independent decoder: mode 1030 line-delta raster, 1 = black ---------

static unsigned more(const uint8_t **p, unsigned v, unsigned max)
{
    if (v < max)
        return v;
    unsigned c;
    do
        v += c = *(*p)++;
    while (c == 255);
    return v;
}

static const uint8_t *line(const uint8_t *p, uint8_t *row, int stride)
{
    unsigned edits = *p++;
    if (edits == 255) {
        memset(row, 0, (size_t)stride);
        return p;
    }
    int x = 0;
    while (edits--) {
        uint8_t c = *p++;
        unsigned skip, n;
        if (c & 0x80) {
            skip = more(&p, c >> 5 & 3, 3);
            n = more(&p, c & 31, 31) + 2;
            assert((x += (int)skip) + (int)n <= stride);
            memset(row + x, *p++, n);
        } else {
            skip = more(&p, c >> 3 & 15, 15);
            n = more(&p, c & 7, 7) + 1;
            assert((x += (int)skip) + (int)n <= stride);
            memcpy(row + x, p, n);
            p += n;
        }
        x += (int)n;
    }
    return p;
}

static int black(int page, int x, int y)
{
    return ((x / 32) * 5 + (y / 16) * 3 + page) % 7 == 0 && (y / 400) % 3 != 1;
}

static void check(const char *id, int paper, int dpi, const char *head, int nul, int left, int w, int h)
{
    const printer_driver_t *d = printer_driver_find(id);
    assert(d);
    buf_t s = {0};
    printer_io_t io = {.write = put, .ctx = &s};
    int k = 600 / dpi, sw = (d->papers[paper].width * dpi + 1270) / 2540,
        sh = (d->papers[paper].height * dpi + 1270) / 2540;
    void *j = d->job_begin(d, &io, dpi, paper);
    assert(j);
    uint8_t *px = malloc((size_t)sw);
    assert(px);
    for (int p = 0; p < 2; p++) {
        assert(!d->page_begin(j, sw, sh, 1));
        for (int y = 0; y < sh; y++) {
            for (int x = 0; x < sw; x++)
                px[x] = black(p, x * k, y * k) ? 0 : 255;
            assert(!d->page_line(j, y, px));
        }
        assert(!d->page_end(j));
    }
    assert(!d->job_end(j));
    const uint8_t *b = s.b, *end = s.b + s.n;
    for (int i = 0; i < nul; i++)
        assert(!*b++);
    assert(!memcmp(b, head, strlen(head)));
    b += strlen(head);
    int stride = (w + 7) / 8;
    for (int p = 0; p < 2; p++) {
        uint8_t row[640] = {0};
        int y = 0;
        assert(!memcmp(b, "\033*b1030m", 8));
        b += 8;
        for (;;) {
            char *e;
            unsigned long n = strtoul((const char *)b, &e, 10);
            b = (const uint8_t *)e;
            if (*b == 'M') {
                assert(n == 1030);
                b++;
                break;
            }
            assert(*b++ == 'w' && n <= 16350 + 2);
            const uint8_t *stop = b + n;
            int rows = b[0] << 8 | b[1];
            assert(rows >= 1 && rows <= 128);
            b += 2;
            for (; rows; rows--, y++) {
                b = line(b, row, stride);
                for (int x = 0; x < w; x++) {
                    int sx = (x + left) / k, sy = (y + 100) / k;
                    int want = sx < sw && sy < sh && black(p, sx * k, sy * k);
                    assert((row[x / 8] >> (7 - x % 8) & 1) == want);
                }
            }
            assert(b == stop);
        }
        assert(y == h && *b++ == '\f');
    }
    // Nothing after the last UEL. A newline there left printers in "Receiving data".
    static const char tail[] = "\033%-12345X@PJL EOJ NAME=\"ESP32 Print Bridge\"\n\033%-12345X";
    assert((size_t)(end - b) == sizeof(tail) - 1 && !memcmp(b, tail, sizeof(tail) - 1));
    free(px);
    free(s.b);
    printf("PASS %s %s %d dpi\n", id, d->papers[paper].name, dpi);
}

// Two-sided jobs add &l2S to the shared header and change nothing else.
static void check_sides(const printer_driver_t *d)
{
    for (int sides = 0; sides <= 2; sides++) {
        buf_t s = {0};
        printer_io_t io = {.write = put, .ctx = &s, .sides = sides};
        void *j = d->job_begin(d, &io, 600, 0);
        assert(j);
        assert(!d->page_begin(j, 100, 100, 1));
        assert(!d->page_line(j, 0, NULL));
        assert(!d->page_end(j));
        assert(!d->job_end(j));
        assert(contains(&s, "\033&l2S") == (sides != 0));
        free(s.b);
    }
}

#define HEAD(extra, page) \
    "\033%-12345X@PJL\n@PJL JOB NAME=\"ESP32 Print Bridge\"\n@PJL SET RAS1200MODE = OFF\n" \
    "@PJL SET RESOLUTION = 600\n@PJL SET ECONOMODE = OFF\n@PJL SET SOURCETRAY = AUTO\n" \
    "@PJL SET MEDIATYPE = REGULAR\n@PJL SET ORIENTATION = PORTRAIT\n" extra \
    "@PJL SET PAGEPROTECT = AUTO\n@PJL ENTER LANGUAGE = PCL\n" \
    "\033E" page "\033&u600D\033*t600R"

int main(int argc, char **argv)
{
    assert(argc == 2);
    static const char *const y2014[] = {"brother-mfc7380", "brother-hbp2260"};
    static const char *const y2010[] = {"brother-mfc7360", "brother-hl2240", "generic-brlaser"};
    for (int dpi = 300; dpi <= 600; dpi += 300) {
        for (size_t i = 0; i < 2; i++) {
            check(y2014[i], 0, dpi, HEAD("", "\033&l4096a26a6d1E"), 0, 96, 4776, 6816);
            check(y2014[i], 1, dpi, HEAD("", "\033&l4096a2a6d1E"), 0, 96, 4912, 6400);
        }
        for (size_t i = 0; i < 3; i++) {
            check(y2010[i], 0, dpi, HEAD("@PJL SET PAPER = A4\n", ""), 128, 72, 4760, 6815);
            check(y2010[i], 1, dpi, HEAD("@PJL SET PAPER = LETTER\n", ""), 128, 72, 4888, 6400);
        }
    }

    const printer_driver_t *m7360 = printer_driver_find("brother-mfc7360");
    const printer_driver_t *m7380 = printer_driver_find("brother-mfc7380");
    const printer_driver_t *hl2240 = printer_driver_find("brother-hl2240");
    const printer_driver_t *hbp2260 = printer_driver_find("brother-hbp2260");
    const printer_driver_t *brlaser = printer_driver_find("generic-brlaser");
    assert(m7360 && !m7360->color && m7360->scanner);
    assert(m7380 && !m7380->color && !m7380->scanner);
    assert(hl2240 && !hl2240->color && !hl2240->scanner);
    assert(hbp2260 && !hbp2260->color && !hbp2260->scanner);
    assert(brlaser && !brlaser->color && !brlaser->scanner);
    // The encoder turns back sides in the client: every profile says so.
    for (size_t i = 0; i < 2; i++)
        assert(printer_driver_find(y2014[i])->duplex == DUPLEX_ROTATED);
    for (size_t i = 0; i < 3; i++)
        assert(printer_driver_find(y2010[i])->duplex == DUPLEX_ROTATED);
    check_sides(m7360);
    check_sides(hbp2260);

    // A duplexer is claimed only for the models that have one.
    assert(printer_driver_duplex(hbp2260, "MFG:Brother;MDL:DCP-7080D;") == DUPLEX_ROTATED);
    assert(printer_driver_duplex(hbp2260, "MFG:Brother;MDL:HL-2260D;") == DUPLEX_ROTATED);
    assert(printer_driver_duplex(hbp2260, "MFG:Brother;MDL:DCP-7080;") == DUPLEX_NONE);
    assert(printer_driver_duplex(hl2240, "MFG:Brother;MDL:HL-2240D series;") == DUPLEX_ROTATED);
    assert(printer_driver_duplex(hl2240, "MFG:Brother;MDL:HL-2240;") == DUPLEX_NONE);

    // A failed sink must not be reported as a printed job.
    const printer_io_t bad = {.write = fail_write};
    assert(!m7360->job_begin(m7360, &bad, 1200, 0));
    void *job = m7360->job_begin(m7360, &bad, 600, 0);
    assert(job && m7360->page_begin(job, 4961, 7016, 1) != 0 && m7360->job_end(job) != 0);

    // Matching: the model picks the page set-up, the command set gates it.
    static const struct { const char *id, *driver; } models[] = {
        {"MFG:Brother;CMD:PJL,HBP;MDL:MFC-7380;", "brother-mfc7380"},
        {"MFG:Brother;CMD:PJL,HBP;MDL:DCP-7080;", "brother-hbp2260"},
        {"MFG:Brother;CMD:PJL,HBP;MDL:DCP-7080D;", "brother-hbp2260"},
        {"MFG:Brother;CMD:PJL,PCL,PCLXL,HBP;MDL:DCP-7180DN;", "brother-hbp2260"},
        {"MFG:Brother;CMD:PJL,HBP;MDL:MFC-7480D;", "brother-hbp2260"},
        {"MFG:Brother;CMD:PJL,HBP;MDL:HL-2260D;", "brother-hbp2260"},
        {"MFG:Brother;CMD:PJL,HBP;MDL:MFC-7360;", "brother-mfc7360"},
        {"MFG:Brother;MDL:MFC-7360;", "brother-mfc7360"},
        {"MFG:Brother;CMD:PJL,HBP;MDL:DCP-7060D;", "brother-hl2240"},
        {"MFG:Brother;CMD:PJL,HBP;MDL:HL-2240D series;", "brother-hl2240"},
        {"MFG:Brother;CMD:PJL,HBP;MDL:HL-1110 series;", "generic-brlaser"},
        {"MFG:Brother;CMD:PJL,XL2HB;MDL:DCP-1510 series;", "generic-brlaser"},
        {"MFG:Brother;CMD:PJL;MDL:HL-1430 series;", "generic-brlaser"},
        {"MFG:FX;CMD:PJL,PCL,PCLXL,URF;MDL:DocuPrint P265 dw;", "generic-brlaser"},
        {"MFG:Lenovo;CMD:PJL,PCL,PCLXL;MDL:LJ2650DN;", "generic-brlaser"},
    };
    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        const printer_driver_t *d = printer_driver_match_usb(0x04f9, 0, models[i].id, "");
        assert(d && !strcmp(d->id, models[i].driver));
    }
    // DCP-7380 is the 2014 set-up, MFC-7380 its own profile.
    assert(printer_driver_match(0x04f9, 0, "MFG:Brother;MDL:DCP-7380;CMD:PJL,HBP;") == hbp2260);
    // The 2014 set-up is never claimed for an identity that does not declare HBP.
    assert(!printer_driver_match(0x04f9, 0, "MFG:Brother;MDL:DCP-7080;CMD:GDI;"));
    assert(!printer_driver_match(0x04f9, 0, "MFG:Brother;MDL:DCP-7080;CMD:HBP2;"));
    assert(!printer_driver_match(0x04f9, 0, "MFG:Brother;MDL:DCP-7080;"));
    assert(!printer_driver_match(0x04f9, 0, "MFG:Other;MDL:DCP-7080;CMD:HBP;"));
    assert(!printer_driver_match(0x04f9, 0, "MFG:Brother;MDL:MFC-7380;CMD:GDI;"));
    // A shared PID never picks the set-up on its own.
    assert(printer_driver_match(0x04f9, 0x0330, "MFG:Brother;MDL:DCP-7080D;CMD:PJL,HBP;") == hbp2260);
    assert(!printer_driver_match(0x04f9, 0x0330, "MFG:Brother;MDL:DCP-7080;CMD:GDI;"));
    assert(!printer_driver_match(0x04f9, 0x0330, "MFG:Brother;MDL:HL-2240;CMD:PJL,HBP;"));
    assert(printer_driver_match(0x04f9, 0x0045, "MFG:Brother;MDL:HL-2240D;CMD:PJL,HBP;") == hl2240);
    assert(!printer_driver_match(0x04f9, 0x0045, "MFG:Brother;MDL:DCP-7080;CMD:PJL,HBP;"));
    assert(!printer_driver_match(0x04f9, 0x036b, "MFG:Brother;MDL:DCP-7380;CMD:PJL,HBP;"));
    assert(!printer_driver_match(0x04f9, 0x036b, "MDL:MFC-7380;CMD:GDI;"));
    // The USB product string may stand in for a missing MDL.
    assert(printer_driver_match_usb(0x04f9, 0, "CMD:PJL,HBP;", "Brother DCP-7080 series") == hbp2260);

    print_fixture(m7360, argv[1], "brother-blank-300.prn", 300, 0, true);
    print_fixture(m7360, argv[1], "brother-a4-600.prn", 600, 0, false);
    print_fixture(m7360, argv[1], "brother-letter-300.prn", 300, 1, false);
    print_fixture(m7360, argv[1], "brother-dense-600.prn", 600, 0, false);
    print_fixture(hl2240, argv[1], "brother-2240-600.prn", 600, 0, false);
    print_fixture(brlaser, argv[1], "brother-brlaser-600.prn", 600, 0, false);
    print_fixture(m7380, argv[1], "brother-7380-dense.prn", 600, 0, false);
    print_fixture(m7380, argv[1], "brother-7380-600.prn", 600, 0, false);
    print_fixture(m7380, argv[1], "brother-7380-300.prn", 300, 0, false);
    print_fixture(hbp2260, argv[1], "brother-2260-600.prn", 600, 0, false);
    puts("Brother HBP: stream, matching and fixtures verified");
    return 0;
}
