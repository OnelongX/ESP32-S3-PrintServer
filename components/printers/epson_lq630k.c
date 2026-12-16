// Epson LQ-630K ESC/P2-K. ESC * mode 39: 180 x 180 dpi, 24 pins.
#include "printer_driver.h"
#include <stdlib.h>
#include <string.h>

enum { WIDTH = 1440, HEIGHT = 1980, LEFT = 24, TOP = 71, ROWS = 24 };
static const printer_paper_t a4[] = {{"A4", "iso_a4_210x297mm", 21000, 29700}};
typedef struct {
    printer_io_t io;
    int dpi, w, h, bpp, y, used, advance;
    bool open, failed;
    uint8_t band[WIDTH * 3];
} lq_t;

static int emit(lq_t *j, const uint8_t *p, size_t n)
{
    if (j->failed || (j->io.stopped && j->io.stopped(j->io.ctx)) ||
        j->io.write(j->io.ctx, p, n) < 0) {
        j->failed = true;
        return -1;
    }
    return 0;
}

static void *begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    (void)d;
    if (!io || !io->write || (dpi != 180 && dpi != 300 && dpi != 600) || paper != 0) return NULL;
    lq_t *j = calloc(1, sizeof(*j));
    if (j) { j->io = *io; j->dpi = dpi; }
    return j;
}

static int page(void *ctx, int w, int h, int bpp)
{
    lq_t *j = ctx;
    if (j->open || j->failed || w < 1 || h < 1 || w > 20000 || h > 30000 ||
        (bpp != 1 && bpp != 3)) return -1;
    j->w = w;
    j->h = h;
    j->bpp = bpp;
    j->y = j->used = j->advance = 0;
    j->open = true;
    // Set line spacing to 24/180 inch. Feed only before a nonempty band.
    static const uint8_t init[] = {27,'@',27,'3',24};
    return emit(j, init, sizeof(init));
}

static int flush(lq_t *j)
{
    if (j->used) {
        uint8_t feed[HEIGHT / ROWS + 1];
        memset(feed, 10, j->advance);
        if (j->advance && emit(j, feed, j->advance)) return -1;
        uint8_t header[] = {27,'*',39,(uint8_t)j->used,(uint8_t)(j->used >> 8)};
        if (emit(j, header, sizeof(header)) || emit(j, j->band, 3 * j->used) ||
            emit(j, (const uint8_t *)"\r", 1)) return -1;
        memset(j->band, 0, 3 * j->used);
        j->used = j->advance = 0;
    }
    j->advance++;
    return 0;
}

static int line(void *ctx, int y, const uint8_t *px)
{
    lq_t *j = ctx;
    if (!j->open || j->failed || y != j->y || y >= j->h) return -1;
    j->y++;
    int row = y * 180 / j->dpi - TOP;
    if (row < 0 || row >= HEIGHT) return 0;
    int pin = row % ROWS;
    if (px) {
        // Pool dark pixels so single-pixel lines survive 300/600 dpi input.
        for (int src = (LEFT * j->dpi + 179) / 180; src < j->w; src++) {
            int x = src * 180 / j->dpi - LEFT;
            if (x >= WIDTH) break;
            const uint8_t *p = px + src * j->bpp;
            int gray = j->bpp == 1 ? *p : (77*p[0] + 150*p[1] + 29*p[2]) >> 8;
            if (gray < 128) {
                j->band[3*x + pin/8] |= 0x80 >> (pin % 8);
                if (x >= j->used) j->used = x + 1;
            }
        }
    }
    return pin == 23 && (y + 1) * 180 / j->dpi > row + TOP ? flush(j) : 0;
}

static int end_page(void *ctx)
{
    lq_t *j = ctx;
    if (!j->open || j->failed || j->y != j->h) return -1;
    if (j->used && flush(j)) return -1;
    j->open = false;
    return emit(j, (const uint8_t *)"\f", 1);
}

static int finish(void *ctx)
{
    lq_t *j = ctx;
    if (j->open && !j->failed) emit(j, (const uint8_t *)"\f", 1);
    int rc = j->failed ? -1 : 0;
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (dpi != 180 && dpi != 300 && dpi != 600) return -1;
    // The calibration pattern is generated directly in physical dot coordinates.
    lq_t *j = begin(d, io, 180, 0);
    if (!j) return -1;
    uint8_t *px = malloc(1488);
    int rc = px ? page(j, 1488, 2105, 1) : -1;
    for (int y = 0; !rc && y < 2105; y++) {
        if (io->progress && !(y % 64)) io->progress(io->ctx, y, 2105);
        memset(px, 255, 1488);
        int r = y - TOP;
        if (r >= 0 && r < 240)
            for (int x = 0; x < WIDTH; x++)
                if (!r || r == 239 || !x || x == WIDTH-1 || x % 240 == r)
                    px[LEFT+x] = 0;
        rc = line(j, y, px);
    }
    free(px);
    if (!rc) rc = end_page(j);
    return finish(j) || rc ? -1 : 0;
}

const printer_driver_t epson_lq630k_driver = {
    .id = "epson-lq630k", .make_model = "EPSON LQ-630K",
    .usb_vid = 0x04b8, .usb_pid = 0x003e, .usb_mfg = "EPSON", .usb_mdl = "LQ-630K",
    .resolutions = {180, 300, 600}, .nresolutions = 3, .papers = a4, .npapers = 1,
    .margin_left = 340, .margin_right = 340, .margin_top = 1000, .margin_bottom = 800,
    .job_begin = begin, .page_begin = page, .page_line = line, .page_end = end_page,
    .job_end = finish, .test_page = test_page,
};
