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
    int pages = dpi == 600 && !blank ? 2 : 1;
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
                    if (mark)
                        memset(line + x * channels, 0, (size_t)channels);
                    else if (y == 185 && (x >= 220 && x < 255))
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

int main(int argc, char **argv)
{
    assert(argc == 2);
    const printer_driver_t *drv = printer_driver_find("brother-mfc7360");
    assert(drv && !drv->color && drv->scanner);
    const printer_io_t bad = {.write = fail_write};
    assert(!drv->job_begin(drv, &bad, 1200, 0));
    void *job = drv->job_begin(drv, &bad, 600, 0);
    assert(job && drv->page_begin(job, 4961, 7016, 1) != 0 && drv->job_end(job) != 0);
    print_fixture(drv, argv[1], "brother-blank-300.prn", 300, 0, true);
    print_fixture(drv, argv[1], "brother-a4-600.prn", 600, 0, false);
    print_fixture(drv, argv[1], "brother-letter-300.prn", 300, 1, false);
    puts("Brother encoder: fixtures generated and failed sink handled");
    return 0;
}
