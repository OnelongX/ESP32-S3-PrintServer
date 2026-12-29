// Host-only adapter for the independently checked-out captdriver decoder.
// Use only with synthetic OnePrint fixtures, not arbitrary vendor captures.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hiscoa-decompress.h"

int main(int argc, char **argv)
{
    // This adapter deliberately accepts only the A4 fixture dimensions.
    enum { STRIDE = 592, ROWS = 6776, BAND = 128, MAX_INPUT = 128 * 1024 };
    static unsigned char input[MAX_INPUT], raster[STRIDE * BAND];
    if (argc != 3)
        return 2;
    FILE *in = fopen(argv[1], "rb");
    if (!in)
        return 2;
    size_t remaining = fread(input, 1, sizeof(input), in);
    int valid = !ferror(in) && remaining && remaining < sizeof(input);
    fclose(in);
    if (!valid)
        return 2;
    FILE *out = fopen(argv[2], "wb");
    if (!out)
        return 2;
    const void *pos = input;
    int result = 0;
    for (unsigned row = 0; row < ROWS; row += BAND) {
        unsigned lines = ROWS - row < BAND ? ROWS - row : BAND;
        size_t n = STRIDE * lines, before = remaining;
        memset(raster, 0x5a, n);
        unsigned eob = hiscoa_decompress_band(&pos, &remaining, raster, &n,
                                             STRIDE, &hiscoa_default_params);
        if (eob != HISCOA_EOB_NORMAL || n != STRIDE * lines || remaining >= before ||
            fwrite(raster, 1, n, out) != n) {
            result = 1;
            break;
        }
    }
    // The port terminates the page with a separate empty LAST band.
    if (!result && remaining == 4) {
        size_t n = sizeof(raster);
        unsigned eob = hiscoa_decompress_band(&pos, &remaining, raster, &n,
                                             STRIDE, &hiscoa_default_params);
        if (eob != HISCOA_EOB_LAST || n || remaining)
            result = 1;
    } else {
        result = 1;
    }
    return fclose(out) ? 2 : result;
}
