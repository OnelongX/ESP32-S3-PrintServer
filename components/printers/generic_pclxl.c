// Generic PCL-XL (PCL 6) streaming raster driver (monochrome + color).
// Emits @PJL + HP-PCL XL 2.0 Little-Endian stream with BeginImage / ReadImage
// scanlines padded to 4 bytes and PackBits-style eRLECompression (fallback to
// eNoCompression when a row does not shrink); no full-page allocation.
#include "printer_driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARGIN_PT 12
#define MARGIN_HMM 423
#define UEL "\033%-12345X"

// PCL-XL 2.0 binary tags, operators, and attribute IDs.
enum {
    TAG_UBYTE = 0xc0,
    TAG_UINT16 = 0xc1,
    TAG_UINT16_XY = 0xd1,
    TAG_ATTR_UBYTE = 0xf8,
    TAG_EMBED_LEN = 0xfa,

    OP_BEGIN_SESSION = 0x41,
    OP_END_SESSION = 0x42,
    OP_BEGIN_PAGE = 0x43,
    OP_END_PAGE = 0x44,
    OP_OPEN_DATA_SRC = 0x48,
    OP_CLOSE_DATA_SRC = 0x49,
    OP_SET_COLOR_SPACE = 0x6a,
    OP_SET_CURSOR = 0x6b,
    OP_BEGIN_IMAGE = 0xb0,
    OP_READ_IMAGE = 0xb1,
    OP_END_IMAGE = 0xb2,

    ATTR_COLOR_SPACE = 0x03,
    ATTR_MEDIA_SIZE = 0x25,
    ATTR_ORIENTATION = 0x28,
    // 0x34 = SimplexPageMode, 0x35 = DuplexPageMode, 0x36 = DuplexSide (PCL XL 2.0).
    ATTR_SIMPLEX_PAGE = 0x34,
    ATTR_DUPLEX_PAGE = 0x35,
    ATTR_DUPLEX_SIDE = 0x36,
    ATTR_POINT = 0x4c,
    ATTR_COLOR_DEPTH = 0x62,
    ATTR_BLOCK_HEIGHT = 0x63,
    ATTR_COLOR_MAPPING = 0x64,
    ATTR_COMPRESS_MODE = 0x65,
    ATTR_DEST_SIZE = 0x67,
    ATTR_SOURCE_HEIGHT = 0x6b,
    ATTR_SOURCE_WIDTH = 0x6c,
    ATTR_START_LINE = 0x6d,
    ATTR_DATA_ORG = 0x82,
    ATTR_MEASURE = 0x86,
    ATTR_SOURCE_TYPE = 0x88,
    ATTR_UNITS_PER_MEAS = 0x89,
    ATTR_ERROR_REPORT = 0x8f,
};

static const printer_paper_t papers_a3[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
    {"A3", "iso_a3_297x420mm", 29700, 42000},
};
static const printer_paper_t papers_a4_letter[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const uint8_t pxl_media_sizes[] = {2, 0, 5}; // eA4Paper = 2, eLetterPaper = 0, eA3Paper = 5

typedef struct {
    printer_io_t io;
    int dpi, paper, margin, width, height;
    int src_w, src_h, bpp, out_bpp, next_y, lines, pages;
    bool color, open, failed;
    size_t raw_bytes, padded_bytes;
    uint8_t *row;
    uint8_t *comp;
    uint8_t buf[4096];
    size_t used;
} pclxl_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static int flush(pclxl_job_t *j)
{
    if (!j->failed && j->used && j->io.write(j->io.ctx, j->buf, j->used) < 0)
        j->failed = true;
    j->used = 0;
    return j->failed ? -1 : 0;
}

static int append(pclxl_job_t *j, const void *data, size_t size)
{
    if (j->failed)
        return -1;
    const uint8_t *p = data;
    while (size) {
        if (j->used == sizeof(j->buf) && flush(j))
            return -1;
        size_t take = sizeof(j->buf) - j->used;
        if (take > size)
            take = size;
        memcpy(j->buf + j->used, p, take);
        j->used += take;
        p += take;
        size -= take;
    }
    return 0;
}

static int put_byte(pclxl_job_t *j, uint8_t b)
{
    return append(j, &b, 1);
}

static int text(pclxl_job_t *j, const char *s)
{
    return append(j, s, strlen(s));
}

static int attr_ubyte(pclxl_job_t *j, uint8_t attr, uint8_t val)
{
    const uint8_t seq[4] = {TAG_UBYTE, val, TAG_ATTR_UBYTE, attr};
    return append(j, seq, sizeof(seq));
}

static int attr_uint16(pclxl_job_t *j, uint8_t attr, uint16_t val)
{
    const uint8_t seq[5] = {
        TAG_UINT16, (uint8_t)(val & 0xffu), (uint8_t)(val >> 8), TAG_ATTR_UBYTE, attr,
    };
    return append(j, seq, sizeof(seq));
}

static int attr_xy(pclxl_job_t *j, uint8_t attr, uint16_t x, uint16_t y)
{
    const uint8_t seq[7] = {
        TAG_UINT16_XY,
        (uint8_t)(x & 0xffu),
        (uint8_t)(x >> 8),
        (uint8_t)(y & 0xffu),
        (uint8_t)(y >> 8),
        TAG_ATTR_UBYTE,
        attr,
    };
    return append(j, seq, sizeof(seq));
}

static size_t repeat(const uint8_t *p, size_t n)
{
    size_t end = n < 128 ? n : 128;
    size_t k = 1;
    while (k < end && p[k] == p[0])
        k++;
    return k;
}

// PCL-XL eRLECompression: 0..127 => N+1 literals; 129..255 => (257-c) repeats; never 0x80.
static size_t rle_row(const uint8_t *src, size_t n, uint8_t *dst)
{
    size_t len = 0;
    for (size_t x = 0; x < n;) {
        size_t r = repeat(src + x, n - x);
        if (r > 1) {
            dst[len++] = (uint8_t)(257 - r);
            dst[len++] = src[x];
            x += r;
        } else {
            size_t start = x++;
            while (x < n && x - start < 128 && repeat(src + x, n - x) == 1)
                x++;
            dst[len++] = (uint8_t)(x - start - 1);
            memcpy(dst + len, src + start, x - start);
            len += x - start;
        }
    }
    return len;
}

static int emit_row(pclxl_job_t *j)
{
    size_t clen = rle_row(j->row, j->padded_bytes, j->comp);
    uint8_t mode = clen < j->padded_bytes ? 1 : 0; // eRLECompression = 1, eNoCompression = 0
    const uint8_t *payload = mode ? j->comp : j->row;
    uint32_t plen = (uint32_t)(mode ? clen : j->padded_bytes);
    if (attr_uint16(j, ATTR_START_LINE, (uint16_t)j->lines) || attr_uint16(j, ATTR_BLOCK_HEIGHT, 1) ||
        attr_ubyte(j, ATTR_COMPRESS_MODE, mode) || put_byte(j, OP_READ_IMAGE))
        return -1;
    const uint8_t hdr[5] = {
        TAG_EMBED_LEN,
        (uint8_t)(plen & 0xffu),
        (uint8_t)((plen >> 8) & 0xffu),
        (uint8_t)((plen >> 16) & 0xffu),
        (uint8_t)((plen >> 24) & 0xffu),
    };
    if (append(j, hdr, sizeof(hdr)) || append(j, payload, plen))
        return -1;
    j->lines++;
    return 0;
}

static void fill_white_row(pclxl_job_t *j)
{
    memset(j->row, 0xff, j->raw_bytes);
    if (j->padded_bytes > j->raw_bytes)
        memset(j->row + j->raw_bytes, 0x00, j->padded_bytes - j->raw_bytes);
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    pclxl_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->color = d->color;
    j->margin = MARGIN_PT * dpi / 72;
    j->width = dots(d->papers[paper].width, dpi) - 2 * j->margin;
    j->height = dots(d->papers[paper].height, dpi) - 2 * j->margin;
    if (j->width < 1 || j->width > 65535 || j->height < 1 || j->height > 65535) {
        free(j);
        return NULL;
    }
    size_t max_bpp = d->color ? 3u : 1u;
    size_t max_padded = ((size_t)j->width * max_bpp + 3u) & ~3u;
    j->row = malloc(max_padded);
    j->comp = malloc(max_padded + max_padded / 128u + 16u);
    if (!j->row || !j->comp) {
        free(j->row);
        free(j->comp);
        free(j);
        return NULL;
    }
    if (text(j, UEL "@PJL JOB NAME=\"ESP32 Print Bridge\"\r\n"
                "@PJL ENTER LANGUAGE = PCLXL\r\n"
                ") HP-PCL XL;2;0;Comment ESP32 Print Bridge\n") ||
        attr_xy(j, ATTR_UNITS_PER_MEAS, (uint16_t)dpi, (uint16_t)dpi) || attr_ubyte(j, ATTR_MEASURE, 0) ||
        attr_ubyte(j, ATTR_ERROR_REPORT, 0) || put_byte(j, OP_BEGIN_SESSION) ||
        attr_ubyte(j, ATTR_SOURCE_TYPE, 0) || attr_ubyte(j, ATTR_DATA_ORG, 1) || put_byte(j, OP_OPEN_DATA_SRC)) {
        free(j->row);
        free(j->comp);
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    pclxl_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    j->out_bpp = (j->color && bpp == 3) ? 3 : 1;
    j->raw_bytes = (size_t)j->width * (size_t)j->out_bpp;
    j->padded_bytes = (j->raw_bytes + 3u) & ~3u;
    uint8_t cs = j->out_bpp == 3 ? 2 : 1; // eRGB = 2, eGray = 1
    if (attr_ubyte(j, ATTR_ORIENTATION, 0) || attr_ubyte(j, ATTR_MEDIA_SIZE, pxl_media_sizes[j->paper]) ||
        // eDuplexVerticalBinding = 1 is the long edge, eDuplexHorizontalBinding = 0 the short one.
        (j->io.sides ? attr_ubyte(j, ATTR_DUPLEX_PAGE, j->io.sides == 1) || attr_ubyte(j, ATTR_DUPLEX_SIDE, j->pages & 1)
                     : attr_ubyte(j, ATTR_SIMPLEX_PAGE, 0)) || put_byte(j, OP_BEGIN_PAGE) ||
        attr_ubyte(j, ATTR_COLOR_SPACE, cs) || put_byte(j, OP_SET_COLOR_SPACE) ||
        attr_xy(j, ATTR_POINT, 0, 0) || put_byte(j, OP_SET_CURSOR) ||
        attr_ubyte(j, ATTR_COLOR_MAPPING, 0) || attr_ubyte(j, ATTR_COLOR_DEPTH, 2) ||
        attr_uint16(j, ATTR_SOURCE_WIDTH, (uint16_t)j->width) ||
        attr_uint16(j, ATTR_SOURCE_HEIGHT, (uint16_t)j->height) ||
        attr_xy(j, ATTR_DEST_SIZE, (uint16_t)j->width, (uint16_t)j->height) || put_byte(j, OP_BEGIN_IMAGE))
        return -1;
    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = j->lines = 0;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    pclxl_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y < j->margin || y - j->margin >= j->height)
        return 0;
    fill_white_row(j);
    if (px && j->src_w > j->margin) {
        int copy_w = j->src_w - j->margin;
        if (copy_w > j->width)
            copy_w = j->width;
        const uint8_t *src = px + (size_t)j->margin * (size_t)j->bpp;
        if (j->bpp == j->out_bpp) {
            memcpy(j->row, src, (size_t)copy_w * (size_t)j->out_bpp);
        } else {
            for (int x = 0; x < copy_w; ++x) {
                const uint8_t *p = src + (size_t)x * 3u;
                j->row[x] = (uint8_t)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
            }
        }
    }
    return emit_row(j);
}

static int page_end(void *job)
{
    pclxl_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    fill_white_row(j);
    while (j->lines < j->height) {
        if (emit_row(j))
            return -1;
    }
    j->open = false;
    j->pages++;
    return put_byte(j, OP_END_IMAGE) || put_byte(j, OP_END_PAGE) ? -1 : 0;
}

static int job_end(void *job)
{
    pclxl_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed) {
        if (put_byte(j, OP_CLOSE_DATA_SRC) || put_byte(j, OP_END_SESSION) ||
            text(j, UEL "@PJL EOJ NAME=\"ESP32 Print Bridge\"\r\n" UEL) || flush(j) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            j->failed = true;
    }
    int rc = j->failed ? -1 : 0;
    free(j->row);
    free(j->comp);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = dots(d->papers[0].width, dpi), h = dots(d->papers[0].height, dpi);
    int bpp = d->color ? 3 : 1;
    uint8_t *row = malloc((size_t)w * (size_t)bpp);
    if (!row)
        return -1;
    void *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = page_begin(j, w, h, bpp);
    for (int y = 0; y < h && !rc; ++y) {
        const uint8_t *px = NULL;
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 255, (size_t)w * (size_t)bpp);
            for (int x = w / 8; x < w - w / 8; ++x) {
                bool border = y < h / 4 + dpi / 16 || y >= 3 * h / 4 - dpi / 16 || x < w / 8 + dpi / 16 ||
                              x >= w - w / 8 - dpi / 16;
                bool band = y > h / 2 && y < h / 2 + dpi / 3;
                if (bpp == 1) {
                    if (border)
                        row[x] = 0;
                    else if (band)
                        row[x] = (uint8_t)((x - w / 8) * 255 / (w - 2 * (w / 8)));
                } else {
                    uint8_t r = 255, g = 255, b = 255;
                    if (border) {
                        r = g = b = 0;
                    } else if (band) {
                        r = (uint8_t)((x - w / 8) * 255 / (w - 2 * (w / 8)));
                        g = 48;
                        b = (uint8_t)(255 - r);
                    }
                    row[x * 3 + 0] = r;
                    row[x * 3 + 1] = g;
                    row[x * 3 + 2] = b;
                }
            }
            px = row;
        }
        rc = page_line(j, y, px);
        if (io->progress && y % 64 == 0)
            io->progress(io->ctx, y, h);
    }
    if (!rc)
        rc = page_end(j);
    free(row);
    int end = job_end(j);
    return rc || end ? -1 : 0;
}

const printer_driver_t generic_pclxl_driver = {
    .id = "generic-pclxl",
    .make_model = "Generic PCL 6 Laser",
    .usb_mfg = "Generic",
    .usb_mdl = "PCL6 Laser",
    .duplex = DUPLEX_NORMAL,
    .color = false,
    .scanner = false,
    .resolutions = {150, 300, 600},
    .nresolutions = 3,
    .papers = papers_a3,
    .npapers = 3,
    .margin_left = MARGIN_HMM,
    .margin_right = MARGIN_HMM,
    .margin_top = MARGIN_HMM,
    .margin_bottom = MARGIN_HMM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};

const printer_driver_t generic_pclxl_color_driver = {
    .id = "generic-pclxl-color",
    .make_model = "Generic PCL 6 Color Laser",
    .usb_mfg = "Generic",
    .usb_mdl = "PCL6 Color Laser",
    .duplex = DUPLEX_NORMAL,
    .color = true,
    .scanner = false,
    .resolutions = {150, 300, 600},
    .nresolutions = 3,
    .papers = papers_a3,
    .npapers = 3,
    .margin_left = MARGIN_HMM,
    .margin_right = MARGIN_HMM,
    .margin_top = MARGIN_HMM,
    .margin_bottom = MARGIN_HMM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};

// Shared HP USB identity (HPLIP). Reuse the streaming RGB/gray encoder;
// limit the dedicated profile to the printer's documented 600 dpi.
const printer_driver_t hp_m153_m154_driver = {
    .id = "hp-color-laserjet-m153-m154",
    .make_model = "HP Color LaserJet M153-M154",
    .usb_vid = 0x03f0,
    .usb_pid = 0xae2a,
    .usb_mfg = "HP",
    .usb_mdl = "ColorLaserJet M153-M154",
    .duplex = DUPLEX_NORMAL,
    .color = true,
    .scanner = false,
    .resolutions = {600},
    .nresolutions = 1,
    .papers = papers_a4_letter,
    .npapers = 2,
    .margin_left = MARGIN_HMM,
    .margin_right = MARGIN_HMM,
    .margin_top = MARGIN_HMM,
    .margin_bottom = MARGIN_HMM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};

// The DCP-L2548DW is a monochrome PCL 6 / PCL-XL model. It uses the same
// proven raster encoder as the generic driver, but a precise identity keeps
// IPP/mDNS and the workbench from presenting a verified USB printer as an
// unverified generic fallback. Hardware validation (8.30): a one-page A4
// Chinese/text/line/gray-scale test printed correctly over USB; hardware JPEG
// scanning is implemented separately in scanner/brother_usb_jpeg.c.
const printer_driver_t brother_dcp_l2548dw_driver = {
    .id = "brother-dcp-l2548dw",
    .make_model = "Brother DCP-L2548DW",
    .usb_mfg = "Brother",
    .usb_mdl = "DCP-L2548DW",
    // The encoder sends DuplexPageMode and DuplexSide when a job asks for two
    // sides, so the declaration matches what it sends; printer_driver_duplex()
    // still requires this model's own device id before it lets a job ask.
    .duplex = DUPLEX_NORMAL,
    .usb_vid = 0x04f9,
    .usb_pid = 0x0566,
    .color = false,
    .scanner = true,
    .resolutions = {150, 300, 600},
    .nresolutions = 3,
    .papers = papers_a4_letter,
    .npapers = 2,
    .margin_left = MARGIN_HMM,
    .margin_right = MARGIN_HMM,
    .margin_top = MARGIN_HMM,
    .margin_bottom = MARGIN_HMM,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .test_page = test_page,
};
