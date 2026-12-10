// CUPS raster -> Brother MFC-7470D BR-Script3 filter.
//
// The firmware's brother_7470d driver is the known-good encoder for this
// printer. Reuse it instead of asking Ghostscript/CUPS to guess a generic PS
// dialect. This filter is deliberately small: it only adapts CUPS raster
// pixels to the driver's page API.
#include <cups/raster.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "printer_driver.h"

extern const printer_driver_t brother_7470d_driver;

static int sink_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    return fwrite(data, 1, len, stdout) == len ? 0 : -1;
}

static int sink_sync(void *ctx, const char *what)
{
    (void)ctx; (void)what;
    return fflush(stdout);
}


int main(void)
{
    cups_raster_t *ras = cupsRasterOpen(0, CUPS_RASTER_READ);
    if (!ras) return 1;
    printer_io_t io = {.write = sink_write, .sync = sink_sync};
    void *job = brother_7470d_driver.job_begin(&brother_7470d_driver, &io, 600, 0);
    if (!job) { cupsRasterClose(ras); return 1; }

    cups_page_header2_t h;
    while (cupsRasterReadHeader2(ras, &h)) {
        const unsigned w = h.cupsWidth, height = h.cupsHeight;
        if (!w || !height || w > 20000 || height > 30000) { job = NULL; break; }
        const unsigned line_bytes = h.cupsBytesPerLine;
        uint8_t *line = malloc(line_bytes);
        uint8_t *rgb = malloc((size_t)w * 3);
        if (!line || !rgb) { free(line); free(rgb); job = NULL; break; }
        if (brother_7470d_driver.page_begin(job, (int)w, (int)height, 3)) {
            free(line); free(rgb); job = NULL; break;
        }
        for (unsigned y = 0; y < height; y++) {
            if (!cupsRasterReadPixels(ras, line, line_bytes)) { job = NULL; break; }
            for (unsigned x = 0; x < w; x++) {
                unsigned v = 255;
                if (h.cupsColorSpace == CUPS_CSPACE_K || h.cupsColorSpace == CUPS_CSPACE_W) {
                    if (h.cupsBitsPerColor == 1) {
                        const unsigned bit = (line[x / 8] >> (7 - (x & 7))) & 1;
                        // CUPS K: 1 = black. CUPS W: 1 = white.
                        v = h.cupsColorSpace == CUPS_CSPACE_K ? (bit ? 0 : 255) : (bit ? 255 : 0);
                    } else v = line[x];
                } else if (h.cupsBitsPerColor == 8) {
                    const unsigned at = x * 3;
                    v = (77u * line[at] + 150u * line[at + 1] + 29u * line[at + 2] + 128u) >> 8;
                } else if (h.cupsBitsPerColor == 1) {
                    v = ((line[x / 8] >> (7 - (x & 7))) & 1) ? 0 : 255;
                }
                rgb[x * 3] = rgb[x * 3 + 1] = rgb[x * 3 + 2] = (uint8_t)v;
            }
            if (brother_7470d_driver.page_line(job, (int)y, rgb)) { job = NULL; break; }
        }
        free(line); free(rgb);
        if (!job || brother_7470d_driver.page_end(job)) { job = NULL; break; }
    }
    if (job) brother_7470d_driver.job_end(job);
    cupsRasterClose(ras);
    return job ? 0 : 1;
}
