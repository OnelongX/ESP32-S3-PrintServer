// Offline smoke fixture for the HP DeskJet 1110 PCL3GUI2 encoder.
// No USB access: the test page runs through the same driver entry points as
// the firmware and is written for bounded structural inspection.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "printer_driver.h"

extern const printer_driver_t hp_deskjet1110_driver;

typedef struct {
    FILE *f;
    size_t bytes;
} sink_t;

static int write_sink(void *ctx, const uint8_t *data, size_t size)
{
    sink_t *s = ctx;
    s->bytes += size;
    return fwrite(data, 1, size, s->f) == size ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    FILE *f = fopen(argv[1], "wb");
    if (!f)
        return 2;
    sink_t s = {.f = f};
    printer_io_t io = {.ctx = &s, .write = write_sink};
    const printer_driver_t *d = &hp_deskjet1110_driver;
    int rc = d->test_page(d, &io, 600, "HP DeskJet 1110 smoke");
    if (fclose(f))
        rc = -1;
    if (rc)
        return 1;
    printf("hp1110 test page: %zu bytes\n", s.bytes);
    return 0;
}
