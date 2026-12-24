// Brother monochrome lasers: HBP raster, PCL mode 1030.
//
// Job framing, geometry and polarity follow what Brother's own Linux filter
// (rawtobr3) sends. One and the same binary serves DCP-7080/7080D, HL-2260/
// 2260D, MFC-7380 and MFC-7480D (lpr 3.2.0); another one serves MFC-7360,
// HL-2240/2240D and DCP-7060D (lpr 2.1.x). Both produce the line-delta raster
// that brlaser uses, with 1 = black. They differ only in the page set-up.
// Bounded memory: one row plus its predecessor, and one output band.
// Wire interoperability reference: see docs/brother-brlaser.md.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DOT_DPI 600
#define BAND_BYTES 16350        // of a band, as brlaser; the official filter goes up to 16384
#define BAND_ROWS 128
#define MAX_ROW_BYTES 640
#define TOP_DOTS 100

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

static const char uel[] = "\033%-12345X";
static const char banner[] = "ESP32 Print Bridge";

typedef struct {
    unsigned wake;              // NUL bytes ahead of the job
    bool pjl_paper;             // paper by PJL SET PAPER, else by PCL page size
    int left;                   // dots left of the raster
    int width[2], height[2];    // raster size: A4, Letter
} brother_family_t;

static const brother_family_t family_2010 = {128, true, 72, {4760, 4888}, {6815, 6400}};
static const brother_family_t family_2014 = {0, false, 96, {4776, 4912}, {6816, 6400}};

typedef struct {
    printer_io_t io;
    const brother_family_t *family;
    int paper, scale;
    int width, height, stride;  // the raster, at DOT_DPI
    int src_w, src_h, bpp, next_y, rows_written;
    size_t used;
    unsigned rows;
    bool started, page, failed;
    uint8_t previous[MAX_ROW_BYTES];
    uint8_t band[BAND_BYTES];
} brother_t;

static int to_dots(int hundredth_mm)
{
    return (hundredth_mm * DOT_DPI + 1270) / 2540;
}

static int send(brother_t *j, const void *p, size_t n)
{
    if (!j->failed && j->io.write(j->io.ctx, p, n) < 0)
        j->failed = true;
    return j->failed ? -1 : 0;
}

static int send_text(brother_t *j, const char *s)
{
    return send(j, s, strlen(s));
}

static int start_job(brother_t *j)
{
    static const uint8_t wake[128];
    static const char *const names[] = {"A4", "LETTER"};
    static const int pcl_sizes[] = {26, 2};
    char pjl[512], paper[32] = "", size[32] = "";
    if (j->family->pjl_paper)
        snprintf(paper, sizeof(paper), "@PJL SET PAPER = %s\n", names[j->paper]);
    else
        snprintf(size, sizeof(size), "\033&l4096a%da6d1E", pcl_sizes[j->paper]);
    int n = snprintf(pjl, sizeof(pjl),
        "%s@PJL\n@PJL JOB NAME=\"%s\"\n"
        "@PJL SET RAS1200MODE = OFF\n@PJL SET RESOLUTION = 600\n@PJL SET ECONOMODE = OFF\n"
        "@PJL SET SOURCETRAY = AUTO\n@PJL SET MEDIATYPE = REGULAR\n@PJL SET ORIENTATION = PORTRAIT\n"
        "%s@PJL SET PAGEPROTECT = AUTO\n@PJL ENTER LANGUAGE = PCL\n"
        "\033E%s\033&u600D\033*t600R%s",
        // brlaser v6.2.7+: HBP 1030m has no page buffer to flip back sides in
        // hardware; DUPLEX_ROTATED rotates back pages in the client and uses &l2S.
        uel, banner, paper, size, j->io.sides ? "\033&l2S" : "");
    if (n < 0 || (size_t)n >= sizeof(pjl) || (j->family->wake && send(j, wake, j->family->wake)) ||
        send(j, pjl, (size_t)n))
        return -1;
    j->started = true;
    return 0;
}

static int send_band(brother_t *j)
{
    if (!j->rows)
        return 0;
    // Inside 1030m raster mode, decimal 'w' length includes a 16-bit row count.
    char cmd[24];
    int n = snprintf(cmd, sizeof(cmd), "%uw", (unsigned)(j->used + 2));
    uint8_t rows[2] = {0, (uint8_t)j->rows};
    if (n < 0 || (size_t)n >= sizeof(cmd) || send(j, cmd, (size_t)n) || send(j, rows, sizeof(rows)) ||
        send(j, j->band, j->used))
        return -1;
    j->rows = 0;
    j->used = 0;
    return 0;
}

// A saturated offset/count field is followed by zero or more 255s and a
// final remainder. Even an exact saturation requires a zero remainder.
static void extend(brother_t *j, unsigned value)
{
    for (; value >= 255; value -= 255)
        j->band[j->used++] = 255;
    j->band[j->used++] = (uint8_t)value;
}

static void put_edit(brother_t *j, const uint8_t *row, unsigned from, unsigned until)
{
    unsigned span = until - from;
    bool same = j->rows != 0 && span >= 2;
    for (unsigned i = from + 1; same && i < until; i++)
        same = row[i] == row[from];
    // At the start of a band overwrite the full row, independent of the
    // reference row still in the printer from the last band.
    unsigned count = span - (same ? 2 : 1);
    unsigned om = same ? 3 : 15, cm = same ? 31 : 7;
    unsigned o = from < om ? from : om, c = count < cm ? count : cm;
    j->band[j->used++] = 1;
    j->band[j->used++] = (uint8_t)((same ? 0x80u : 0u) | (o << (same ? 5 : 3)) | c);
    if (from >= om)
        extend(j, from - om);
    if (count >= cm)
        extend(j, count - cm);
    if (same) {
        j->band[j->used++] = row[from];
    } else {
        memcpy(j->band + j->used, row + from, span);
        j->used += span;
    }
}

// Offsets in mode 1030 are relative to the end of the preceding edit.
// Try sparse edits in the reserved row space. Revert if the gain disappears.
static void encode_changes(brother_t *j, const uint8_t *row, unsigned left, unsigned right)
{
    size_t start = j->used;
    put_edit(j, row, left, right);
    size_t original = j->used - start;
    if (!j->rows || original < 8)
        return;
    j->used = start + 1;
    unsigned count = 0, base = 0, pos = left;
    while (pos < right) {
        unsigned begin = pos, end = pos + 1;
        while (++pos < right) {
            if (row[pos] != j->previous[pos])
                end = pos + 1;
            else if (pos - end >= 4)
                break;
        }
        if (count >= 254 || j->used + end - begin + 10 > sizeof j->band)
            goto fallback;
        // put_edit emits a one-edit prefix. Reuse its payload only.
        uint8_t saved = j->band[--j->used];
        size_t at = j->used;
        put_edit(j, row + base, begin - base, end - base);
        j->band[at] = saved;
        if (j->used - start >= original)
            goto fallback;
        count++;
        base = end;
        while (pos < right && row[pos] == j->previous[pos])
            pos++;
    }
    j->band[start] = (uint8_t)count;
    return;
fallback:
    j->used = start;
    put_edit(j, row, left, right);
}

static int raster_row(brother_t *j, const uint8_t *row)
{
    unsigned n = (unsigned)j->stride;
    if ((j->rows == BAND_ROWS || j->used + n + 16 > sizeof(j->band)) && send_band(j))
        return -1;
    unsigned ink = 0;
    if (row)
        for (; ink < n && !row[ink]; ++ink) {}
    if (!row || ink == n) {
        j->band[j->used++] = 255;
        memset(j->previous, 0, n);
    } else {
        unsigned left = 0, right = n;
        if (j->rows) {
            while (left < n && row[left] == j->previous[left])
                left++;
            while (right > left && row[right - 1] == j->previous[right - 1])
                right--;
        }
        if (left < right) {
            encode_changes(j, row, left, right);
            memcpy(j->previous, row, n);
        } else {
            j->band[j->used++] = 0;
        }
    }
    j->rows++;
    j->rows_written++;
    return 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !d->model || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    brother_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->family = d->model;
    j->paper = paper;
    j->scale = DOT_DPI / dpi;
    j->width = j->family->width[paper];
    j->height = j->family->height[paper];
    j->stride = (j->width + 7) / 8;
    if (j->height < 1 || j->stride < 1 || j->stride > MAX_ROW_BYTES) {
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    brother_t *j = job;
    if (j->page || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    if ((!j->started && start_job(j)) || send_text(j, "\033*b1030m"))
        return -1;
    j->page = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = j->rows_written = 0;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    // Ordered screen with absolute 600 dpi coordinates, no cross-line state.
    static const uint8_t screen[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    brother_t *j = job;
    if (!j->page || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    const int left = j->family->left;
    uint8_t row[MAX_ROW_BYTES];
    for (int r = 0; r < j->scale; r++) {
        int sy = y * j->scale + r;
        int dy = sy - TOP_DOTS;
        if (dy < 0 || dy >= j->height)
            continue;
        if (px) {
            memset(row, 0, (size_t)j->stride);
            for (int x = 0; x < j->width; x++) {
                int sx = (x + left) / j->scale;
                if (sx >= j->src_w)
                    break;
                const uint8_t *p = px + sx * j->bpp;
                unsigned gray = j->bpp == 1 ? p[0] : (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8;
                unsigned threshold = 8u + 16u * screen[sy & 3][(x + left) & 3];
                if (gray < threshold)
                    row[x / 8] |= (uint8_t)(0x80u >> (x & 7));
            }
        }
        if (raster_row(j, px ? row : NULL))
            return -1;
    }
    return 0;
}

static int close_page(brother_t *j)
{
    j->page = false;
    return send_band(j) || send_text(j, "1030M\f") ? -1 : 0;
}

static int page_end(void *job)
{
    brother_t *j = job;
    if (!j->page || j->failed)
        return -1;
    while (j->rows_written < j->height)
        if (raster_row(j, NULL))
            return -1;
    return close_page(j);
}

static int job_end(void *job)
{
    brother_t *j = job;
    if (j->page && close_page(j))
        j->failed = true;
    if (j->started && !j->failed) {
        // Nothing may follow the final UEL: a stray byte opens a new job, and
        // the printer keeps showing "receiving data" for the rest of it.
        char end[96];
        int n = snprintf(end, sizeof(end), "%s@PJL EOJ NAME=\"%s\"\n%s", uel, banner, uel);
        if (n < 0 || (size_t)n >= sizeof(end) || send(j, end, (size_t)n) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = to_dots(d->papers[0].width) * dpi / DOT_DPI;
    int h = to_dots(d->papers[0].height) * dpi / DOT_DPI;
    uint8_t *line = malloc((size_t)w);
    if (!line)
        return -1;
    brother_t *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(line);
        return -1;
    }
    int rc = page_begin(j, w, h, 1);
    int x0 = w / 8, x1 = w - x0, y0 = h / 8, y1 = h - y0;
    int rule = dpi / 96;
    for (int y = 0; y < h && !rc; y++) {
        const uint8_t *px = NULL;
        if (y >= y0 && y < y1) {
            memset(line, 255, (size_t)w);
            if (y - y0 < rule || y1 - y <= rule || (y >= h / 3 && y < h / 3 + dpi / 4)) {
                memset(line + x0, 0, (size_t)(x1 - x0));
            } else {
                memset(line + x0, 0, (size_t)rule);
                memset(line + x1 - rule, 0, (size_t)rule);
                if (y >= h / 2 && y < h / 2 + dpi / 3)
                    for (int x = x0 + rule; x < x1 - rule; x++)
                        line[x] = (uint8_t)((x - x0) * 256 / (x1 - x0));
            }
            px = line;
        }
        rc = page_line(j, y, px);
        if (io->progress && y % 64 == 0)
            io->progress(io->ctx, y, h);
    }
    if (!rc)
        rc = page_end(j);
    int end = job_end(j);
    free(line);
    return rc || end ? -1 : 0;
}

#define BROTHER(symbol, name, title, model_name, pid, has_scanner, fam, l_hmm, r_hmm, b_hmm)            \
    const printer_driver_t symbol = {                                                                   \
        .id = name, .make_model = title, .usb_mfg = "Brother", .usb_mdl = model_name,                    \
        .usb_vid = (pid) ? 0x04f9 : 0, .usb_pid = pid, .color = false, .scanner = has_scanner,           \
        .resolutions = {300, DOT_DPI}, .nresolutions = 2, .papers = papers, .npapers = 2,                \
        .margin_left = l_hmm, .margin_right = r_hmm, .margin_top = 424, .margin_bottom = b_hmm,          \
        .duplex = DUPLEX_ROTATED, .model = &fam, .job_begin = job_begin, .page_begin = page_begin,       \
        .page_line = page_line, .page_end = page_end, .job_end = job_end, .test_page = test_page,        \
    }

BROTHER(brother_7360_driver, "brother-mfc7360", "Brother MFC-7360 series", "MFC-7360", 0x024d, true,
        family_2010, 305, 546, 428);
BROTHER(brother_hl2240_driver, "brother-hl2240", "Brother HL-2240 series", "HL-2240 series", 0x0045, false,
        family_2010, 305, 546, 428);
// Any other HBP printer: brlaser drives them all with this set-up.
BROTHER(generic_brlaser_driver, "generic-brlaser", "Brother Laser (HBP)", "Generic Laser", 0, false,
        family_2010, 305, 546, 428);
BROTHER(brother_7380_driver, "brother-mfc7380", "Brother MFC-7380", "MFC-7380", 0x036b, false,
        family_2014, 407, 377, 424);
// PID 0330 is claimed by several models of this family.
BROTHER(brother_hbp2260_driver, "brother-hbp2260", "Brother DCP-7080 / DCP-7180 / HL-2260 (HBP)", "DCP-7080", 0x0330,
        false, family_2014, 407, 377, 424);
