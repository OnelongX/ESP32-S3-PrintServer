// Offline synthetic input for inspecting both QPDL profiles at 600 dpi.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "printer_driver.h"

extern const printer_driver_t generic_spl2_driver, samsung_ml1915_driver, samsung_ml191x_252x_driver, dell_b1163_driver,
    xerox_phaser_3140_driver, hp_laser_mfp_1136_driver;

static int write_bytes(void *ctx, const uint8_t *data, size_t size)
{
    return fwrite(data, 1, size, ctx) == size ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 4) return 2;
    const int generic = argc >= 3 && !strcmp(argv[2], "generic");
    const int family = argc >= 3 && !strcmp(argv[2], "family");
    const int xerox = argc >= 3 && !strcmp(argv[2], "xerox");
    const int b1163 = argc >= 3 && !strcmp(argv[2], "b1163");
    const int hp1136 = argc >= 3 && !strcmp(argv[2], "hp1136");
    const int letter = (argc >= 3 && !strcmp(argv[2], "letter")) || (argc == 4 && !strcmp(argv[3], "letter"));
    const int blank = argc == 4 && !strcmp(argv[3], "blank");
    if ((argc >= 3 && !generic && strcmp(argv[2], "letter") && !family && !xerox && !b1163 && !hp1136) ||
        (argc == 4 && !blank && !(b1163 && letter))) return 2;
    FILE *out = fopen(argv[1], "wb");
    if (!out) return 2;
    const printer_io_t io = {.ctx = out, .write = write_bytes};
    const printer_driver_t *d = generic ? &generic_spl2_driver : family ? &samsung_ml191x_252x_driver :
        b1163 ? &dell_b1163_driver : xerox ? &xerox_phaser_3140_driver :
        hp1136 ? &hp_laser_mfp_1136_driver : &samsung_ml1915_driver;
    const int dpi = hp1136 ? 1200 : 600;
    if (!generic && !hp1136 && d->job_begin(d, &io, 300, 0)) return 1;
    void *job = d->job_begin(d, &io, dpi, letter);
    int rc = job ? 0 : 1;
    for (int page = 0; !rc && page < 2; ++page) {
        uint8_t row[10200];
        int w = hp1136 ? (letter ? 10200 : 9921) : (letter ? 5100 : 4961);
        int h = hp1136 ? (letter ? 13200 : 14031) : (letter ? 6600 : 7016);
        memset(row, 255, sizeof(row));
        memset(row + (hp1136 ? (page ? 1200 : 300) : (page ? 1000 : 200)), 0, 320);
        rc = d->page_begin(job, w, h, 1);
        for (int y = 0; !rc && y < h; ++y)
            rc = d->page_line(job, y, !blank && y >= 246 && y < 386 ? row : NULL);
        if (!rc) rc = d->page_end(job);
    }
    if (job && d->job_end(job)) rc = 1;
    if (fclose(out)) rc = 1;
    return rc ? 1 : 0;
}
