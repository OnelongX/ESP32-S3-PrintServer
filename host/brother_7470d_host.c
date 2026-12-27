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

static int sync_file(void *ctx, const char *what)
{
    assert(!what); // BR-Script does not use the Canon back channel.
    return fflush(ctx);
}

static int fail_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx; (void)data; (void)len;
    return -1;
}

static int fail_sync(void *ctx, const char *what)
{
    (void)ctx;
    assert(!what);
    return -1;
}

static int discard(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx; (void)data; (void)len;
    return 0;
}

static void fixture(const printer_driver_t *drv, const char *dir, const char *name,
                    int dpi, int paper, int pages, bool blank)
{
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    assert(n > 0 && n < (int)sizeof(path));
    FILE *f = fopen(path, "wb");
    assert(f);
    const printer_io_t io = {.write = write_file, .sync = sync_file, .ctx = f};
    void *job = drv->job_begin(drv, &io, dpi, paper);
    assert(job);
    const int w = (paper ? 2550 : 2480) * (dpi / 300);
    const int h = (paper ? 3300 : 3508) * (dpi / 300);
    const int margin = dpi / 6;
    uint8_t *line = malloc((size_t)w * 3);
    assert(line);
    for (int page = 0; page < pages; ++page) {
        int channels = page == 0 ? 1 : 3;
        assert(drv->page_begin(job, w, h, channels) == 0);
        assert(drv->page_line(job, 1, NULL) == -1); // Out of order, not consumed.
        for (int y = 0; y < h; ++y) {
            const uint8_t *px = NULL;
            if (!blank && (y == margin - 1 || (y >= margin && y < margin + 100))) {
                memset(line, 255, (size_t)w * channels);
                if (y < margin) {
                    memset(line, 0, (size_t)w * channels); // Cropped away.
                } else if (page == 0) {
                    // Alternating packed bytes exercise RLE literal packets as well as repeats.
                    for (int x = margin; x < w - margin; ++x) {
                        int offset = x - margin;
                        if (offset < 400 || (offset >= 480 && ((offset / 8) % 2 == 0)))
                            line[x] = 0;
                    }
                    memset(line + margin + 400, 77, 40); // AirPrint W8 photo midtones.
                } else {
                    memset(line + margin * 3, 0, 400 * 3);
                    for (int x = margin + 800; x < margin + 1200; ++x) {
                        line[x * 3] = 255;
                        line[x * 3 + 1] = line[x * 3 + 2] = 0;
                    }
                }
                px = line;
            }
            assert(drv->page_line(job, y, px) == 0);
        }
        assert(drv->page_end(job) == 0);
    }
    assert(drv->job_end(job) == 0);
    free(line);
    assert(fclose(f) == 0);
}

// A landscape AirPrint job followed by portrait on the same sheet size.
// Four different edge marks make right-side clipping and mirroring visible.
static void corners(const printer_driver_t *d, const char *dir, int dpi, int letter)
{
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/corners-%d-%d.prn", dir, dpi, letter);
    assert(n > 0 && n < (int)sizeof(path));
    FILE *f = fopen(path, "wb");
    assert(f);
    const printer_io_t io = {.write = write_file, .sync = sync_file, .ctx = f};
    const int wide = letter ? 11 * dpi : dpi == 600 ? 7015 : 3508;
    const int short_edge = letter ? 17 * dpi / 2 : 2480 * (dpi / 300);
    const int m = dpi / 6;
    int paper = printer_driver_paper_for(d, wide, short_edge, dpi);
    assert(paper == letter);
    void *job = d->job_begin(d, &io, dpi, paper);
    assert(job);
    uint8_t *row = malloc((size_t)wide * 3);
    assert(row);
    for (int page = 0; page < 2; ++page) {
        const int w = page ? short_edge : wide, h = page ? wide : short_edge;
        const int channels = (dpi == 600) == (page == 0) ? 1 : 3;
        assert(!d->page_begin(job, w, h, channels));
        for (int y = 0; y < h; ++y) {
            const uint8_t *px = NULL;
            if (y == m + 5 || y == h - m - 6) {
                memset(row, 255, (size_t)w * channels);
                int left = y == m + 5 ? 11 : 31;
                memset(row + (m + 7) * channels, 0, left * channels);
                memset(row + (w - m - 7 - left - 10) * channels, 0, (left + 10) * channels);
                px = row;
            }
            assert(!d->page_line(job, y, px));
        }
        assert(!d->page_end(job));
    }
    assert(!d->job_end(job));
    free(row);
    assert(!fclose(f));
}

int main(int argc, char **argv)
{
    assert(argc == 2);
#ifdef STANDALONE_7470D
    extern const printer_driver_t brother_7470d_driver;
    const printer_driver_t *drv = &brother_7470d_driver;
#else
    const printer_driver_t *drv = printer_driver_find("brother-mfc7470d");
#endif
    assert(drv && !drv->color && drv->scanner);
    assert(printer_preferred_dpi() == 600 && printer_driver_default_dpi(drv) == 600);
    printer_driver_t single = {.nresolutions = 1, .resolutions = {300}};
    assert(printer_driver_default_dpi(&single) == 300);
    printer_set_preferred_dpi(300);
    assert(printer_driver_default_dpi(drv) == 300);
    single.resolutions[0] = 600;
    assert(printer_driver_default_dpi(&single) == 600);
    single.resolutions[0] = 1200;
    assert(printer_driver_default_dpi(&single) == 1200);
    printer_set_preferred_dpi(42);
    assert(printer_preferred_dpi() == 300);
    printer_set_preferred_dpi(600);
    printer_io_t io = {.write = fail_write};
    assert(!drv->job_begin(drv, &io, 1200, 0));
    assert(!drv->job_begin(drv, &io, 300, -1));
    void *job = drv->job_begin(drv, &io, 300, 0);
    assert(job && drv->page_begin(job, 2480, 3508, 1) == 0);
    assert(drv->page_end(job) == -1 && drv->job_end(job) == -1);
    io.write = discard;
    io.sync = fail_sync;
    job = drv->job_begin(drv, &io, 300, 0);
    assert(job && drv->page_begin(job, 1, 1, 1) == 0);
    // job_end completes the incomplete image with white rows, then reports
    // the failed final USB sync rather than treating it as printed.
    assert(drv->job_end(job) == -1);
    fixture(drv, argv[1], "brother-7470d-blank-300.prn", 300, 0, 1, true);
    fixture(drv, argv[1], "brother-7470d-a4-300.prn", 300, 0, 2, false);
    fixture(drv, argv[1], "brother-7470d-letter-600.prn", 600, 1, 1, false);
    for (int dpi = 300; dpi <= 600; dpi += 300)
        for (int letter = 0; letter <= 1; ++letter)
            corners(drv, argv[1], dpi, letter);
    puts("Brother MFC-7470D: fixtures generated; write and sync failures handled");
    return 0;
}
