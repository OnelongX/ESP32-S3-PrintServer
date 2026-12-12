#include "printer_driver.h"
#include <stdio.h>
#include <string.h>

static int w(void *ctx, const uint8_t *d, size_t n) { return (int)fwrite(d, 1, n, (FILE *)ctx); }
static int s(void *ctx, const char *what) { (void)ctx; (void)what; return 0; }
static void p(void *ctx, int line, int lines) { (void)ctx; (void)line; (void)lines; }

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s <driver-id> <out>\n", argv[0]); return 2; }
    const printer_driver_t *d = printer_driver_find(argv[1]);
    if (!d || !d->test_page) { fprintf(stderr, "no driver or test page: %s\n", argv[1]); return 1; }
    FILE *f = fopen(argv[2], "wb");
    if (!f) { perror("fopen"); return 1; }
    printer_io_t io = {.write = w, .sync = s, .progress = p, .ctx = f};
    int rc = d->test_page(d, &io, 600, "OnePrint");
    fclose(f);
    printf("%s: test page rc=%d\n", d->id, rc);
    return rc != 0;
}
