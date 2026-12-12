// Offline synthetic input for inspecting both QPDL profiles at 600 dpi.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "printer_driver.h"

extern const printer_driver_t generic_spl2_driver, samsung_ml1915_driver, samsung_ml191x_252x_driver, dell_b1163_driver;

static int write_bytes(void *ctx, const uint8_t *data, size_t size)
{
    return fwrite(data, 1, size, ctx) == size ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 4) return 2;
    const int generic = argc >= 3 && !strcmp(argv[2], "generic");
    const int family = argc >= 3 && !strcmp(argv[2], "family");
    const int b1163 = argc >= 3 && !strcmp(argv[2], "b1163");
    const int letter = argc >= 3 && !strcmp(argv[2], "letter");
    const int blank = argc == 4 && !strcmp(argv[3], "blank");
    if ((argc >= 3 && !generic && !letter && !family && !b1163) || (argc == 4 && !blank)) return 2;
    FILE *out = fopen(argv[1], "wb");
    if (!out) return 2;
    const printer_io_t io = {.ctx = out, .write = write_bytes};
    const printer_driver_t *d = generic ? &generic_spl2_driver : family ? &samsung_ml191x_252x_driver : b1163 ? &dell_b1163_driver : &samsung_ml1915_driver;
    if (!generic && d->job_begin(d, &io, 300, 0)) return 1;
    void *job = d->job_begin(d, &io, 600, letter);
    int rc = job ? 0 : 1;
    for (int page = 0; !rc && page < 2; ++page) {
        uint8_t row[5100];
        int w = letter ? 5100 : 4961, h = letter ? 6600 : 7016;
        memset(row, 255, sizeof(row));
        memset(row + (page ? 1000 : 200), 0, 320);
        rc = d->page_begin(job, w, h, 1);
        for (int y = 0; !rc && y < h; ++y)
            rc = d->page_line(job, y, !blank && y >= 246 && y < 386 ? row : NULL);
        if (!rc) rc = d->page_end(job);
    }
    if (job && d->job_end(job)) rc = 1;
    if (fclose(out)) rc = 1;
    return rc ? 1 : 0;
}
