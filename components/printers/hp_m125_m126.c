// HP LaserJet Pro MFP M125/M126: monochrome PCLmS (HPLIP's hbpl1 route).
// Independent streaming implementation based on the wire layout documented in
// docs/hp-m126-offline-print.md. No HP source, binaries or plugins are bundled.
#include "printer_driver.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DPI 600
#define BAND 64
#define MAX_PAGES 256
#define MAX_WIDTH 5100
// PDF RunLengthDecode can add at most one literal control per 128 bytes
// using the encoder below. Each row ends on a packet boundary, not with EOD.
#define RLE_LIMIT ((MAX_WIDTH + (MAX_WIDTH + 127) / 128) * BAND + 1)
#define MARGIN_HMM 494 // 14 points, rounded up

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
// Integer page and imageable bounds from the hp-cups model PPD, in points.
static const struct { int width, height, right, top; } box[] = {
    {595, 842, 581, 827}, {612, 792, 598, 778},
};

typedef struct {
    printer_io_t io;
    int paper, width, left, top, image_w, image_h;
    int src_w, src_h, bpp, next_y, lines, band_lines;
    bool open, failed, white_band;
    unsigned nobj, npages;
    uint32_t *xref;
    size_t xref_cap;
    unsigned kids[MAX_PAGES];
    uint32_t pos;
    size_t used, rle_len, rle_cap;
    uint8_t *rle;
    uint8_t row[MAX_WIDTH], out[4096];
} pclms_t;

static int flush(pclms_t *j)
{
    if (!j->failed && j->used && j->io.write(j->io.ctx, j->out, j->used) < 0)
        j->failed = true;
    j->used = 0;
    return j->failed ? -1 : 0;
}

static int write_bytes(pclms_t *j, const void *data, size_t len)
{
    const uint8_t *p = data;
    if (len > UINT32_MAX - j->pos)
        j->failed = true;
    while (len && !j->failed) {
        if (j->used == sizeof(j->out) && flush(j))
            break;
        size_t n = sizeof(j->out) - j->used;
        if (n > len)
            n = len;
        memcpy(j->out + j->used, p, n);
        j->used += n;
        j->pos += (uint32_t)n;
        p += n;
        len -= n;
    }
    return j->failed ? -1 : 0;
}

static int text(pclms_t *j, const char *s)
{
    return write_bytes(j, s, strlen(s));
}

static int emit(pclms_t *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int emit(pclms_t *j, const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(b)) {
        j->failed = true;
        return -1;
    }
    return write_bytes(j, b, (size_t)n);
}

static int object(pclms_t *j, unsigned id)
{
    if (id >= j->xref_cap) {
        size_t cap = j->xref_cap ? j->xref_cap * 2 : 256;
        uint32_t *p = realloc(j->xref, cap * sizeof(*p));
        if (!p) {
            j->failed = true;
            return -1;
        }
        j->xref = p;
        j->xref_cap = cap;
    }
    j->xref[id] = j->pos;
    return emit(j, "%u 0 obj\n", id);
}

static int ticket(pclms_t *j)
{
    return text(j, "%  PCLmS-Job-Ticket\n"
                   "%      job-ticket-version: 0.1\n"
                   "%      epcl-version: 1.01\n"
                   "%    JobSection\n"
                   "%      job-id: 1\n"
                   "%    MediaHandlingSection\n") ||
           emit(j, "%%      media-size-name: %s\n", papers[j->paper].pwg) ||
           text(j, "%      media-type: Stationery\n"
                   "%      media-source: tray_1\n"
                   "%      sides: one-sided\n"
                   "%      output-bin: top_output\n"
                   "%    RenderingSection\n"
                   "%      pclm-compression-method: RLE\n"
                   "%      strip-height: 64\n"
                   "%      print-color-mode: monochrome\n"
                   "%      print-rendering-intent: none\n"
                   "%      print-quality: 1\n"
                   "%      printer-resolution: 600\n"
                   "%      orientation-requested: 0\n"
                   "%      copies: 1\n"
                   "%      pclm-raster-back-side: xxx\n"
                   "%      margins-pre-applied: TRUE\n"
                   "%  PCLmS-Job-Ticket-End\n");
}

static int rle_reserve(pclms_t *j, size_t extra)
{
    size_t need = j->rle_len + extra;
    if (need <= j->rle_cap)
        return 0;
    if (need <= RLE_LIMIT) {
        size_t cap = j->rle_cap ? 2 * j->rle_cap : 4096;
        if (cap < need)
            cap = need;
        if (cap > RLE_LIMIT)
            cap = RLE_LIMIT;
        uint8_t *b = realloc(j->rle, cap);
        if (b) {
            j->rle = b;
            j->rle_cap = cap;
            return 0;
        }
    }
    j->failed = true;
    return -1;
}

static int rle_repeat(pclms_t *j, unsigned n, uint8_t value)
{
    if (rle_reserve(j, 2))
        return -1;
    j->rle[j->rle_len++] = n == 1 ? 0 : (uint8_t)(257 - n);
    j->rle[j->rle_len++] = value;
    return 0;
}

static int rle_white(pclms_t *j)
{
    for (int x = j->width; x > 0; x -= 128)
        if (rle_repeat(j, x > 128 ? 128 : (unsigned)x, 255))
            return -1;
    return 0;
}

static int rle_row(pclms_t *j)
{
    const uint8_t *p = j->row, *end = p + j->width;
    while (p < end) {
        const uint8_t *q = p + 1;
        if (end - p >= 3 && p[0] == p[1] && p[1] == p[2]) {
            while (q < end && q - p < 128 && *q == *p)
                q++;
            if (rle_repeat(j, (unsigned)(q - p), *p))
                return -1;
        } else {
            while (q < end && q - p < 128 && !(end - q >= 3 && q[0] == q[1] && q[1] == q[2]))
                q++;
            size_t n = (size_t)(q - p);
            if (rle_reserve(j, n + 1))
                return -1;
            j->rle[j->rle_len++] = (uint8_t)(n - 1);
            memcpy(j->rle + j->rle_len, p, n);
            j->rle_len += n;
        }
        p = q;
    }
    return 0;
}

static int strip(pclms_t *j)
{
    if (rle_reserve(j, 1))
        return -1;
    j->rle[j->rle_len++] = 128; // EOD for this image stream only.
    if (object(j, ++j->nobj) ||
        emit(j, "<<\n/Width %d\n/ColorSpace /DeviceGray\n/Height %d\n/Filter /RunLengthDecode\n"
                "/Subtype /Image\n/Length %lu\n/Type /XObject\n/BitsPerComponent 8\n/Name /%sStrip\n>>\nstream\n",
             j->width, j->band_lines, (unsigned long)j->rle_len, j->white_band ? "White" : "Color") ||
        write_bytes(j, j->rle, j->rle_len) || text(j, "\nendstream\nendobj\n") ||
        object(j, ++j->nobj) || text(j, "<<\n/Length 14\n>>\nstream\nq /image Do Q\nendstream\nendobj\n"))
        return -1;
    j->band_lines = 0;
    j->rle_len = 0;
    j->white_band = true;
    return 0;
}

static int placement(pclms_t *j, int top, int body, bool send)
{
    static const char scale[] = "0.120000 0 0 0.120000 0 0 cm\n";
    int len = (int)sizeof(scale) - 1;
    int anchor = (box[j->paper].height * DPI + 71) / 72;
    int rows = j->top;
    if (send && text(j, scale))
        return -1;
    for (int i = 0; i < top + body; i++) {
        if (i == top)
            rows = j->image_h;
        const int h = rows < BAND ? rows : BAND;
        rows -= h;
        anchor -= h;
        char cmd[96];
        int n = snprintf(cmd, sizeof(cmd), "/P <</MCID 0>> BDC q\n%d 0 0 %d 0 %d cm\n/Image%d Do Q\nEMC\n",
                         j->width, h, anchor, i);
        if (n < 0 || (size_t)n >= sizeof(cmd) || (send && write_bytes(j, cmd, (size_t)n)))
            return -1;
        len += n;
    }
    return len;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
    pclms_t *j = calloc(1, sizeof(*j));
    if (j) {
        j->io = *io;
        j->paper = paper;
        j->width = (box[paper].width * DPI + 36) / 72;
        j->left = 14 * DPI / 72;
        j->top = (box[paper].height - box[paper].top) * DPI / 72;
        j->image_w = (box[paper].right - 14) * DPI / 72;
        j->image_h = (box[paper].top - 14) * DPI / 72;
        j->nobj = 2; // catalog and page tree at the end
    }
    return j;
}

static int page_begin(void *job, int w, int h, int bpp)
{
    pclms_t *j = job;
    if (j->open || j->failed || j->npages >= MAX_PAGES || w < 1 || w > 20000 || h < 1 || h > 30000 ||
        (bpp != 1 && bpp != 3)) {
        j->failed = true;
        return -1;
    }
    j->src_w = w;
    j->src_h = h;
    j->bpp = bpp;
    j->next_y = j->lines = 0;
    j->white_band = true;
    if ((!j->npages && text(j, "%PDF-1.7\n%PCLm 1.0\n")) || ticket(j))
        goto fail;
    const int top = (j->top + BAND - 1) / BAND;
    const int body = (j->image_h + BAND - 1) / BAND;
    const unsigned page = ++j->nobj;
    if (object(j, page) || text(j, "<<\n/Type /Page\n/Parent 2 0 R\n/Resources <<\n/XObject <<\n"))
        goto fail;
    for (int i = 0; i < top + body; ++i)
        if (emit(j, "/Image%d %u 0 R\n", i, page + 2 + 2u * (unsigned)i))
            goto fail;
    if (emit(j, ">>\n>>\n/MediaBox [ 0 0 %d %d ]\n/Contents [ %u 0 R ]\n>>\nendobj\n",
             box[j->paper].width, box[j->paper].height, page + 1))
        goto fail;
    int len = placement(j, top, body, false);
    if (len < 0 || object(j, ++j->nobj) || emit(j, "<<\n/Length %d\n>>\nstream\n", len) ||
        placement(j, top, body, true) != len || text(j, "endstream\nendobj\n"))
        goto fail;
    for (int i = 0, rows = j->top; i < top; i++) {
        int count = rows < BAND ? rows : BAND;
        rows -= count;
        for (int l = 0; l < count; l++)
            if (rle_white(j))
                goto fail;
        j->band_lines = count;
        if (strip(j))
            goto fail;
    }
    j->kids[j->npages++] = page;
    j->open = true;
    return 0;
fail:
    j->failed = true;
    return -1;
}

static int add_row(pclms_t *j, const uint8_t *px)
{
    int count = j->src_w - j->left;
    if (!px || count <= 0) {
        if (rle_white(j))
            return -1;
    } else {
        if (count > j->image_w)
            count = j->image_w;
        memset(j->row, 255, (size_t)j->width);
        uint8_t *dst = j->row + j->left;
        px += (size_t)j->left * (size_t)j->bpp;
        if (j->bpp == 1) {
            memcpy(dst, px, (size_t)count);
        } else {
            for (int x = 0; x < count; ++x, px += 3)
                dst[x] = (uint8_t)((77u * px[0] + 150u * px[1] + 29u * px[2] + 128u) >> 8);
        }
        if (j->white_band)
            for (int x = 0; x < count; ++x)
                if (dst[x] != 255) {
                    j->white_band = false;
                    break;
                }
        if (rle_row(j))
            return -1;
    }
    j->lines++;
    return ++j->band_lines == BAND ? strip(j) : 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    pclms_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h) {
        j->failed = true;
        return -1;
    }
    j->next_y++;
    if (y < j->top || y - j->top >= j->image_h)
        return 0;
    return add_row(j, px);
}

static int page_end(void *job)
{
    pclms_t *j = job;
    if (!j->open || j->failed)
        return -1;
    // On a canceled/truncated page, finish the announced objects with white
    // raster. IPP still reports the original error, never a successful job.
    while (j->lines < j->image_h || j->band_lines)
        if (add_row(j, NULL))
            return -1;
    j->open = false;
    return 0;
}

static int job_end(void *job)
{
    pclms_t *j = job;
    int rc = -1;
    if (j->failed || (j->open && page_end(j)) || !j->npages)
        goto fail;
    if (object(j, 1) || text(j, "<<\n/Type /Catalog\n/Pages 2 0 R\n>>\nendobj\n") ||
        object(j, 2) || emit(j, "<<\n/Count %u\n/Kids [", j->npages))
        goto fail;
    for (unsigned i = 0; i < j->npages; ++i)
        if (emit(j, " %u 0 R", j->kids[i]))
            goto fail;
    if (text(j, " ]\n/Type /Pages\n>>\nendobj\n"))
        goto fail;
    uint32_t start = j->pos;
    if (emit(j, "xref\n0 1\n0000000000 65535 f \n3 %u\n", j->nobj - 2))
        goto fail;
    for (unsigned i = 3; i <= j->nobj; ++i)
        if (emit(j, "%010lu 00000 n \n", (unsigned long)j->xref[i]))
            goto fail;
    if (emit(j, "1 2\n%010lu 00000 n \n%010lu 00000 n \ntrailer\n<<\n/Size %u\n/Root 1 0 R\n>>\nstartxref\n%lu\n%%%%EOF\n",
             (unsigned long)j->xref[1], (unsigned long)j->xref[2], j->nobj + 1, (unsigned long)start) ||
        flush(j) || (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
        goto fail;
    rc = 0;
    goto cleanup;
fail:
    j->failed = true;
cleanup:
    free(j->rle);
    free(j->xref);
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    uint8_t *row = malloc(MAX_WIDTH);
    pclms_t *j = row ? job_begin(d, io, dpi, 0) : NULL;
    if (!j) {
        free(row);
        return -1;
    }
    const int w = j->width, h = (box[0].height * DPI + 71) / 72;
    int rc = page_begin(j, w, h, 1);
    memset(row, 255, (size_t)w);
    for (int y = 0; y < h && !rc; ++y) {
        if (y == h / 3)
            memset(row + w / 4, 0, (size_t)w / 2);
        if (y == h / 3 + DPI / 8) {
            for (int x = w / 4; x < 3 * w / 4; ++x)
                row[x] = (uint8_t)(((x - w / 4) / 140) * 14);
        }
        if (y == 2 * h / 3)
            memset(row, 255, (size_t)w);
        rc = page_line(j, y, y >= h / 3 && y < 2 * h / 3 ? row : NULL);
        if (io->progress && y % 64 == 0)
            io->progress(io->ctx, y, h);
    }
    if (!rc)
        rc = page_end(j);
    free(row);
    int end = job_end(j);
    return rc || end ? -1 : 0;
}

static int probe(const printer_driver_t *d, const printer_io_t *io)
{
    return test_page(d, io, DPI, NULL);
}

const printer_driver_t hp_m125_m126_driver = {
    .id = "hp-laserjet-m125-m126",
    .make_model = "HP LaserJet Pro MFP M125/M126",
    .usb_mfg = "HP",
    .usb_mdl = "LaserJet Pro MFP M125/M126",
    .usb_vid = 0x03f0,
    .usb_pid = 0x222a,
    .resolutions = {DPI},
    .nresolutions = 1,
    .papers = papers,
    .npapers = sizeof(papers) / sizeof(papers[0]),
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
    .probe = probe,
};
