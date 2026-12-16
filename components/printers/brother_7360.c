// Brother MFC-7360-series monochrome HBP raster (PCL mode 1030).
// Bounded-memory encoder: one row plus its predecessor, and one output band.
// Wire interoperability reference: see docs/brother-mfc7360.md.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DOT_DPI 600
#define BAND_BYTES 4096
#define BAND_ROWS 64
#define MAX_ROW_BYTES 640
#define POINT_DOTS(points) (((points) * DOT_DPI + 36) / 72)
#define LEFT_DOTS POINT_DOTS(8)
#define RIGHT_DOTS POINT_DOTS(8)
#define TOP_DOTS POINT_DOTS(16)
#define BOTTOM_DOTS POINT_DOTS(8)

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

extern const printer_driver_t generic_brlaser_driver, brother_7380_driver, brother_7080_driver,
    brother_brlaser_driver;
#define HBP_LIMIT 16350
#define HBP_SCRATCH (3 * MAX_ROW_BYTES + 16)
static const char uel[] = "\033%-12345X";
static const char banner[] = "ESP32 Print Bridge";

typedef struct {
    printer_io_t io;
    int paper, scale;
    int width, height, stride;  // printable area, at DOT_DPI
    int src_w, src_h, bpp, next_y, rows_written;
    size_t used;
    unsigned rows;
    bool started, page, failed, minimal;
    uint8_t previous[MAX_ROW_BYTES];
    uint8_t *scratch;
    uint8_t band[];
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
    char pjl[512];
    int n;
    if (j->minimal)
        n = snprintf(pjl, sizeof(pjl), "%s@PJL JOB NAME=\"%s\"\n%s@PJL\n@PJL SET PAPER = %s\n"
            "@PJL ENTER LANGUAGE = PCL\n\033E\033&l1X\033&u600D\033*t600R\033&l0S",
            uel, banner, uel, j->paper == 0 ? "A4" : "LETTER");
    else
        n = snprintf(pjl, sizeof(pjl),
        "%s@PJL\n@PJL JOB NAME=\"%s\"\n%s@PJL\n"
        "@PJL SET RAS1200MODE = FALSE\n@PJL SET RESOLUTION = 600\n"
        "@PJL SET ECONOMODE = OFF\n@PJL SET SOURCETRAY = AUTO\n@PJL SET MEDIATYPE = PLAIN\n"
        "@PJL SET DENSITY=0\n@PJL SET DEVBIASADJUST=0\n@PJL SET PAPER = %s\n"
        "@PJL SET PAGEPROTECT = AUTO\n@PJL SET ORIENTATION = PORTRAIT\n@PJL ENTER LANGUAGE = PCL\n"
        "\033E\033&l1X\033&u600D\033*t600R\033&l0S", uel, banner, uel, j->paper == 0 ? "A4" : "LETTER");
    if (n < 0 || (size_t)n >= sizeof(pjl) || send(j, wake, sizeof(wake)) || send(j, pjl, (size_t)n))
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

// MFC-7380 and DCP-7080: HBP mode 1030, multiple edits relative to the previous row.
// A block always begins with an independent literal or white row.
static unsigned hbp_extra(uint8_t *out, unsigned value, unsigned limit)
{
    unsigned n=0;
    if (value>=limit) {
        value-=limit;
        while (value>=255) { out[n++]=255; value-=255; }
        out[n++]=(uint8_t)value;
    }
    return n;
}

static unsigned hbp_encode(brother_t *j, const uint8_t *row)
{
    uint8_t *out=j->scratch;
    unsigned width=j->stride, pos=0, size=1;
    while (pos<width && row && !row[pos]) ++pos;
    if (!row || pos==width) { out[0]=255; return 1; }
    out[0]=0;
    pos=0;
    const uint8_t *prev=j->previous;
    if (j->rows)
        while (width && prev[width-1]==row[width-1]) --width;
    while (pos<width) {
        unsigned base=pos;
        if (j->rows)
            while (pos<width && row[pos]==prev[pos]) ++pos;
        unsigned skip=pos-base, start=pos;
        ++out[0];
        bool literal_all=!j->rows || out[0]==254;
        bool run=!literal_all && pos+1<width && row[pos]==row[pos+1];
        if (literal_all) pos=width;
        else if (run) {
            while (pos<width && row[pos]==row[start]) ++pos;
        } else {
            ++pos;
            while (pos<width) {
                if (pos+1<width && row[pos]==prev[pos] && row[pos+1]==prev[pos+1]) break;
                // Keep one literal when the following two bytes already match:
                // the next edit can then skip them instead of repeating them.
                if (pos+2<width && row[pos]==row[pos+1] && row[pos]==row[pos+2] &&
                    (row[pos+1]!=prev[pos+1] || row[pos+2]!=prev[pos+2])) break;
                ++pos;
            }
        }
        unsigned count=pos-start-(run?2:1), sm=run?3:15, cm=run?31:7;
        out[size++]=(run?128:0) | ((skip<sm?skip:sm)<<(run?5:3)) | (count<cm?count:cm);
        size+=hbp_extra(out+size,skip,sm);
        size+=hbp_extra(out+size,count,cm);
        unsigned bytes=run?1:pos-start;
        memcpy(out+size,row+start,bytes);
        size+=bytes;
    }
    return size;
}

static int hbp_row(brother_t *j,const uint8_t *row)
{
    if (j->rows_written%BAND_ROWS==0 && send_band(j)) return -1;
    unsigned size=hbp_encode(j,row);
    if (j->used+size>=HBP_LIMIT) {
        if (send_band(j)) return -1;
        size=hbp_encode(j,row);
    }
    memcpy(j->band+j->used,j->scratch,size);
    j->used+=size;
    if (row) memcpy(j->previous,row,j->stride);
    else memset(j->previous,0,j->stride);
    ++j->rows;
    ++j->rows_written;
    return 0;
}

static int raster_row(brother_t *j, const uint8_t *row)
{
    if (j->scratch) return hbp_row(j,row);
    unsigned n = (unsigned)j->stride;
    if ((j->rows == BAND_ROWS || j->used + n + 16 > BAND_BYTES) && send_band(j))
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
            put_edit(j, row, left, right);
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
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    bool extended_hbp = d == &brother_7380_driver || d == &brother_7080_driver || d == &brother_brlaser_driver;
    brother_t *j = calloc(1, sizeof(*j) + (extended_hbp ? HBP_LIMIT + HBP_SCRATCH : BAND_BYTES));
    if (!j)
        return NULL;
    if (extended_hbp) j->scratch=j->band+HBP_LIMIT;
    j->io = *io;
    j->paper = paper;
    // Brother DCP-7xxx class printers accept only the plain PCL job header;
    // the MFC-7360 specific @PJL SET lines make them reject the job.
    j->minimal = (d == &generic_brlaser_driver);
    j->scale = DOT_DPI / dpi;
    j->width = to_dots(d->papers[paper].width) - LEFT_DOTS - RIGHT_DOTS;
    j->height = to_dots(d->papers[paper].height) - TOP_DOTS - BOTTOM_DOTS;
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
    uint8_t row[MAX_ROW_BYTES];
    for (int r = 0; r < j->scale; r++) {
        int sy = y * j->scale + r;
        int dy = sy - TOP_DOTS;
        if (dy < 0 || dy >= j->height)
            continue;
        if (px) {
            memset(row, 0, (size_t)j->stride);
            for (int x = 0; x < j->width; x++) {
                int sx = (x + LEFT_DOTS) / j->scale;
                if (sx >= j->src_w)
                    break;
                const uint8_t *p = px + sx * j->bpp;
                unsigned gray = j->bpp == 1 ? p[0] : (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8;
                unsigned threshold = 8u + 16u * screen[sy & 3][(x + LEFT_DOTS) & 3];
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
        char end[96];
        int n = snprintf(end, sizeof(end), "%s@PJL\n@PJL EOJ NAME=\"%s\"\n%s\n", uel, banner, uel);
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

const printer_driver_t brother_7360_driver = {
    .id = "brother-mfc7360",
    .make_model = "Brother MFC-7360 series",
    .usb_mfg = "Brother",
    .usb_mdl = "MFC-7360",
    .usb_vid = 0x04f9, .usb_pid = 0x024d,  // MFC-7360, verified in Brother Brsane4.ini
    .color = false, .scanner = true,
    .resolutions = {300, DOT_DPI}, .nresolutions = 2,  // 300 dpi input doubles to native 600 dpi
    .papers = papers, .npapers = 2,
    .margin_left = 282, .margin_right = 282, .margin_top = 564, .margin_bottom = 282,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line, .page_end = page_end, .job_end = job_end,
    .test_page = test_page,
};

const printer_driver_t generic_brlaser_driver = {
    .id = "generic-brlaser",
    .make_model = "Brother Laser (Generic HBP)",
    .usb_mfg = "Brother",
    .usb_mdl = "Generic Laser",
    .color = false, .scanner = false,
    .resolutions = {300, DOT_DPI}, .nresolutions = 2,
    .papers = papers, .npapers = 2,
    .margin_left = 282, .margin_right = 282, .margin_top = 564, .margin_bottom = 282,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line, .page_end = page_end, .job_end = job_end,
    .test_page = test_page,
};

// MFC-7380 HBP: wire fixtures compared with Owl-Maintain/brlaser edf2770.
const printer_driver_t brother_7380_driver = {
    .id = "brother-mfc7380",
    .make_model = "Brother MFC-7380 series",
    .usb_mfg = "Brother",
    .usb_mdl = "MFC-7380",
    .usb_vid = 0x04f9, .usb_pid = 0x036b,  // MFC-7380, usb.ids
    .color = false, .scanner = false,
    .resolutions = {300, DOT_DPI}, .nresolutions = 2,  // 300 dpi input doubles to native 600 dpi
    .papers = papers, .npapers = 2,
    .margin_left = 282, .margin_right = 282, .margin_top = 564, .margin_bottom = 282,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line, .page_end = page_end, .job_end = job_end,
    .test_page = test_page,
};

// DCP-7080, Owl-Maintain/brlaser br7080.ppd. Match via model and HBP.
const printer_driver_t brother_7080_driver = {
    .id = "brother-dcp7080",
    .make_model = "Brother DCP-7080 series",
    .usb_mfg = "Brother",
    .usb_mdl = "DCP-7080",
    .color = false, .scanner = false,
    .resolutions = {300, DOT_DPI}, .nresolutions = 2,  // 300 dpi input doubles to native 600 dpi
    .papers = papers, .npapers = 2,
    .margin_left = 282, .margin_right = 282, .margin_top = 564, .margin_bottom = 282,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line, .page_end = page_end, .job_end = job_end,
    .test_page = test_page,
};

// Generic profile for the remaining Owl-Maintain/brlaser model table:
// full PJL page header and the multi-edit 64-line HBP encoder.
const printer_driver_t brother_brlaser_driver = {
    .id = "brother-brlaser",
    .make_model = "Brother Laser (brlaser HBP)",
    .usb_mfg = "Brother",
    .usb_mdl = "brlaser HBP",
    .color = false, .scanner = false,
    .resolutions = {300, DOT_DPI}, .nresolutions = 2,
    .papers = papers, .npapers = 2,
    .margin_left = 282, .margin_right = 282, .margin_top = 564, .margin_bottom = 282,
    .job_begin = job_begin, .page_begin = page_begin, .page_line = page_line, .page_end = page_end, .job_end = job_end,
    .test_page = test_page,
};
