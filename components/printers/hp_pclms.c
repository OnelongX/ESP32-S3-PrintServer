// HP LaserJet Tank MFP 260x (USB 03f0:0774, CID HPLJPCLMSMV2) PCLmS driver.
//
// PCLmS is HP's PDF-shaped raster format: a plain-text PCLmS job ticket in PDF
// comments, then one PDF page whose content stream stacks full-sheet,
// RunLengthDecode-compressed grayscale strips bottom-up. The printer requires
// the ticket, 64-row strips that span the full sheet, margins pre-applied as
// white, and no strip running into the bottom unprintable margin. Verified on
// the real 2606sdw (see docs/R6830-HP-LaserJet-Tank-260x.md).
#include "printer_driver.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARGIN_PT 12
#define MARGIN_HMM 423
#define STRIP_H 64

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
};

typedef struct {
    printer_io_t io;
    int dpi, paper, margin, width, height, painted;
    int x_shift;    // signed pixels at this dpi; + moves the rendered raster right
    int src_w, src_h, bpp, next_y, lines;
    int nstrips, strip_index;
    uint32_t next_obj, next_img, page_content_obj;
    bool open, failed;

    uint64_t byte_pos;
    uint64_t *xref;
    size_t xref_cap;
    uint32_t *page_objs;
    size_t npages, page_cap;

    uint8_t *row;   // full-sheet grayscale row, 255 = white
    uint8_t *strip; // current strip, width * STRIP_H
    uint8_t *rle;   // worst case is 2x input + EOD
    uint8_t buf[4096];
    size_t used;
} hp_pclms_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static int flush(hp_pclms_job_t *j)
{
    if (!j->failed && j->used && j->io.write(j->io.ctx, j->buf, j->used) < 0)
        j->failed = true;
    j->used = 0;
    return j->failed ? -1 : 0;
}

static int append(hp_pclms_job_t *j, const void *data, size_t size)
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
        j->byte_pos += take;
        p += take;
        size -= take;
    }
    return 0;
}

static int text(hp_pclms_job_t *j, const char *s)
{
    return append(j, s, strlen(s));
}

static int emitf(hp_pclms_job_t *j, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        j->failed = true;
        return -1;
    }
    return append(j, tmp, (size_t)n);
}

static int record_xref(hp_pclms_job_t *j, uint32_t obj_id)
{
    if (obj_id >= j->xref_cap) {
        size_t ncap = j->xref_cap ? j->xref_cap * 2 : 256;
        while (ncap <= obj_id)
            ncap *= 2;
        uint64_t *nx = realloc(j->xref, ncap * sizeof(*nx));
        if (!nx) {
            j->failed = true;
            return -1;
        }
        j->xref = nx;
        j->xref_cap = ncap;
    }
    j->xref[obj_id] = j->byte_pos;
    return 0;
}

static int add_page_obj(hp_pclms_job_t *j, uint32_t obj_id)
{
    if (j->npages >= j->page_cap) {
        size_t ncap = j->page_cap ? j->page_cap * 2 : 8;
        uint32_t *np = realloc(j->page_objs, ncap * sizeof(*np));
        if (!np) {
            j->failed = true;
            return -1;
        }
        j->page_objs = np;
        j->page_cap = ncap;
    }
    j->page_objs[j->npages++] = obj_id;
    return 0;
}

static size_t rle_encode(const uint8_t *in, size_t len, uint8_t *out)
{
    size_t i = 0, o = 0;
    while (i < len) {
        size_t run = 1;
        while (i + run < len && run < 128 && in[i + run] == in[i])
            run++;
        if (run >= 2) {
            out[o++] = (uint8_t)(257 - run);
            out[o++] = in[i];
            i += run;
        } else {
            size_t start = i;
            i++;
            while (i < len && i - start < 128 && !(i + 1 < len && in[i] == in[i + 1]))
                i++;
            size_t lit = i - start;
            out[o++] = (uint8_t)(lit - 1);
            memcpy(out + o, in + start, lit);
            o += lit;
        }
    }
    out[o++] = 128;
    return o;
}

// HP genPCLm writes the job ticket as PDF comments before the PDF header's
// first object. One ticket covers the whole job, including multiple pages.
static int write_ticket(hp_pclms_job_t *j)
{
    return text(j,
                "%PDF-1.7\n"
                "%PCLm 1.0\n"
                "%  genPCLm (Ver: 0.930000)\n"
                "%============= Job Ticket =============\n"
                "%  PCLmS-Job-Ticket\n"
                "%      job-ticket-version: 0.1\n"
                "%      epcl-version: 1.01\n"
                "%    JobSection\n"
                "%      job-id: 1\n"
                "%      job-start-time: Fri Dec 18 14:00:00 000 2026\n"
                "%    MediaHandlingSection\n"
                "%      media-size-name: iso_a4_210x297mm\n"
                "%      media-type: Stationery\n"
                "%      media-source: tray_1\n"
                "%      sides: one-sided\n"
                "%      output-bin: top_output\n"
                "%    RenderingSection\n"
                "%      pclm-compression-method: RLE\n"
                "%      strip-height: 64\n"
                "%      print-color-mode: monochrome\n"
                "%      print-rendering-intent: auto\n"
                "%      print-quality: 1\n") ||
           emitf(j, "%%      printer-resolution: %d\n", j->dpi) ||
           text(j,
                "%      orientation-requested: 0\n"
                "%      copies: 1\n"
                "%      pclm-raster-back-side: xxx\n"
                "%      margins-pre-applied: TRUE\n"
                "%  PCLmS-Job-Ticket-End\n");
}

// Page object and content stream must precede the strips they reference. The
// geometry is fully known at page start, so both can be emitted immediately
// and the strips then stream out as raster rows arrive.
static int start_page(hp_pclms_job_t *j)
{
    j->nstrips = (j->painted + STRIP_H - 1) / STRIP_H;
    j->strip_index = 0;
    uint32_t page_obj = ++j->next_obj;
    uint32_t content_obj = ++j->next_obj;
    j->page_content_obj = content_obj;
    j->next_obj = content_obj + (uint32_t)(2 * j->nstrips);
    j->next_img = content_obj + 1;

    if (record_xref(j, page_obj) || emitf(j, "%%============= PCLm: FileBody: Object %u - page object\n", page_obj) ||
        emitf(j, "%u 0 obj\n<<\n/Type /Page\n/Parent 2 0 R\n/Resources <<\n/XObject <<\n", page_obj))
        return -1;
    for (int s = 0; s < j->nstrips; s++)
        if (emitf(j, "/Image%d %u 0 R\n", s, content_obj + 1u + 2u * (unsigned)s))
            return -1;
    int box_w = 595;
    int box_h = 842;
    if (emitf(j, ">>\n>>\n/MediaBox [ 0 0 %d %d ]\n/Contents [ %u 0 R ]\n>>\nendobj\n", box_w, box_h, content_obj))
        return -1;
    if (add_page_obj(j, page_obj))
        return -1;

    size_t ccap = (size_t)j->nstrips * 240u + 128u;
    char *content = malloc(ccap);
    if (!content) {
        j->failed = true;
        return -1;
    }
    size_t clen = 0;
    int k = snprintf(content, ccap, "%.6f 0 0 %.6f 0 0 cm\n", 72.0 / (double)j->dpi, 72.0 / (double)j->dpi);
    if (k < 0 || (size_t)k >= ccap) {
        free(content);
        j->failed = true;
        return -1;
    }
    clen = (size_t)k;
    for (int s = 0; s < j->nstrips; s++) {
        int y0 = s * STRIP_H;
        int sh = j->painted - y0;
        if (sh > STRIP_H)
            sh = STRIP_H;
        int anchor = j->height - (y0 + sh);
        k = snprintf(content + clen, ccap - clen,
                     "/P <</MCID 0>> BDC q\n"
                     "%%Image Transformation Matrix: width, skewX, skewY, height, xAnchor, yAnchor\n"
                     "%d 0 0 %d 0 %d cm\n"
                     "/Image%d Do Q\n",
                     j->width, sh, anchor, s);
        if (k < 0 || (size_t)k >= ccap - clen) {
            free(content);
            j->failed = true;
            return -1;
        }
        clen += (size_t)k;
    }
    int rc = record_xref(j, content_obj) ||
             text(j, "%Image Transformation Matrix: width, skewX, skewY, height, xAnchor, yAnchor\n") ||
             text(j, "%============= PCLm: FileBody: Page Content Stream object\n") ||
             emitf(j, "%u 0 obj\n<<\n/Length %zu\n>>\nstream\n", content_obj, clen) ||
             append(j, content, clen) || text(j, "\nendstream\nendobj\n");
    free(content);
    return rc ? -1 : 0;
}

static int finish_strip(hp_pclms_job_t *j, int sh)
{
    size_t raw_len = (size_t)j->width * (size_t)sh;
    size_t enc_len = rle_encode(j->strip, raw_len, j->rle);
    bool all_white = true;
    for (size_t i = 0; i < raw_len; i++)
        if (j->strip[i] != 0xff) {
            all_white = false;
            break;
        }
    uint32_t img_obj = j->next_img;
    uint32_t xfm_obj = img_obj + 1;
    j->next_img = xfm_obj + 1;
    if (record_xref(j, img_obj) ||
        text(j, "%============= PCLm: FileBody: Strip Stream: RLE Image \n") ||
        emitf(j,
              "%u 0 obj\n<<\n/Width %d\n/ColorSpace /DeviceGray\n/Height %d\n"
              "/Filter /RunLengthDecode\n/Subtype /Image\n/Length %zu\n"
              "/Type /XObject\n/BitsPerComponent 8\n/Name /%s\n>>\nstream\n",
              img_obj, j->width, sh, enc_len, all_white ? "WhiteStrip" : "ColorStrip") ||
        append(j, j->rle, enc_len) || text(j, "\nendstream\nendobj\n") || record_xref(j, xfm_obj) ||
        text(j, "%============= PCLm: Object - Image Transformation \n") ||
        emitf(j, "%u 0 obj\n<<\n/Length 14\n>>\nstream\nq /image Do Q\n\nendstream\nendobj\n", xfm_obj))
        return -1;
    j->strip_index++;
    return 0;
}

static int add_row(hp_pclms_job_t *j)
{
    int slot = j->lines % STRIP_H;
    int y0 = j->lines - slot;
    int sh = j->painted - y0;
    if (sh > STRIP_H)
        sh = STRIP_H;
    memcpy(j->strip + (size_t)slot * (size_t)j->width, j->row, (size_t)j->width);
    j->lines++;
    if (slot + 1 == sh)
        return finish_strip(j, sh);
    return 0;
}

static uint8_t gray_pixel(const uint8_t *p, int bpp)
{
    if (bpp == 1)
        return p[0];
    return (uint8_t)((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
}

static void paint_source_row(hp_pclms_job_t *j, const uint8_t *px)
{
    int full_w = j->width;
    int inner_w = full_w - 2 * j->margin;
    int copy_w, dst_x;
    if (j->src_w <= inner_w + 2) {
        // Some URF/PWG clients send only the imageable raster. Centre it in
        // the same 12 pt border the other built-in drivers apply.
        copy_w = j->src_w;
        if (copy_w > inner_w)
            copy_w = inner_w;
        dst_x = j->margin;
        for (int x = 0; x < copy_w; x++)
            j->row[dst_x + x] = gray_pixel(px + (size_t)x * (size_t)j->bpp, j->bpp);
    } else {
        // Normal full-sheet raster: keep the outer border white and copy the
        // inner area across at its original x position.
        copy_w = full_w - 2 * j->margin;
        if (copy_w > j->src_w - j->margin)
            copy_w = j->src_w - j->margin;
        dst_x = j->margin;
        const uint8_t *src = px + (size_t)j->margin * (size_t)j->bpp;
        for (int x = 0; x < copy_w; x++)
            j->row[dst_x + x] = gray_pixel(src + (size_t)x * (size_t)j->bpp, j->bpp);
    }
}

static int signed_dots(int hundredth_mm, int dpi)
{
    long long v = (long long)hundredth_mm * dpi;
    return v >= 0 ? (int)((v + 1270) / 2540) : -(int)((-v + 1270) / 2540);
}

// Some paper paths/image engines have a fixed horizontal registration offset.
// Move the finished full-sheet row, preserving white outside the image. This
// is deliberately opt-in (x_shift_hmm defaults to zero) and applies only to
// raster generated by this built-in PCLmS driver, never to RAW pass-through.
static void apply_x_shift(hp_pclms_job_t *j)
{
    int shift = j->x_shift;
    if (!shift)
        return;
    if (shift > 0) {
        memmove(j->row + shift, j->row, (size_t)(j->width - shift));
        memset(j->row, 0xff, (size_t)shift);
    } else {
        int left = -shift;
        memmove(j->row, j->row + left, (size_t)(j->width - left));
        memset(j->row + j->width - left, 0xff, (size_t)left);
    }
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || (dpi != 300 && dpi != 600) || paper < 0 || paper >= d->npapers)
        return NULL;
    hp_pclms_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->margin = MARGIN_PT * dpi / 72;
    j->width = dots(d->papers[paper].width, dpi);
    j->height = dots(d->papers[paper].height, dpi);
    j->x_shift = signed_dots(io->x_shift_hmm, dpi);
    int limit = j->width / 4;
    if (j->x_shift > limit) j->x_shift = limit;
    if (j->x_shift < -limit) j->x_shift = -limit;
    j->painted = ((j->height - j->margin) / STRIP_H) * STRIP_H;
    if (j->width < 1 || j->height < 1 || j->painted < STRIP_H) {
        free(j);
        return NULL;
    }
    j->row = malloc((size_t)j->width);
    j->strip = malloc((size_t)j->width * STRIP_H);
    j->rle = malloc((size_t)j->width * STRIP_H * 2u + 2u);
    if (!j->row || !j->strip || !j->rle || write_ticket(j)) {
        free(j->row);
        free(j->strip);
        free(j->rle);
        free(j);
        return NULL;
    }
    j->next_obj = 2; // 1 = catalog, 2 = page tree, written at job_end
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    hp_pclms_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 ||
        (bpp != 1 && bpp != 3))
        return -1;
    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->next_y = j->lines = 0;
    if (start_page(j))
        return -1;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    hp_pclms_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y >= j->painted)
        return 0;
    memset(j->row, 0xff, (size_t)j->width);
    if (px && y >= j->margin)
        paint_source_row(j, px);
    apply_x_shift(j);
    return add_row(j);
}

static int page_end(void *job)
{
    hp_pclms_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    while (j->lines < j->painted) {
        memset(j->row, 0xff, (size_t)j->width);
        if (add_row(j))
            return -1;
    }
    j->open = false;
    return 0;
}

static int job_end(void *job)
{
    hp_pclms_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed) {
        if (record_xref(j, 1) || text(j, "%============= PCLm: FileBody: Object 1 - Catalog\n") ||
            text(j, "1 0 obj\n<<\n/Type /Catalog\n/Pages 2 0 R\n>>\nendobj\n") || record_xref(j, 2) ||
            text(j, "%============= PCLm: FileBody: Object 2 - page tree \n") ||
            text(j, "2 0 obj\n<<\n/Count ") || emitf(j, "%zu", j->npages) || text(j, "\n/Kids [ ") )
            goto fail;
        for (size_t i = 0; i < j->npages; i++)
            if (emitf(j, "%u 0 R ", (unsigned)j->page_objs[i]))
                goto fail;
        if (text(j, "]\n/Type /Pages\n>>\nendobj\n"))
            goto fail;

        if (j->npages == 0) {
            if (text(j, "xref\n0 3\n0000000000 65535 f \n") || emitf(j, "%010llu 00000 n \n", (unsigned long long)j->xref[1]) ||
                emitf(j, "%010llu 00000 n \n", (unsigned long long)j->xref[2]) ||
                emitf(j, "trailer\n<<\n/Size 3\n/Root 1 0 R\n>>\nstartxref\n%llu\n%%%%EOF\n",
                      (unsigned long long)j->byte_pos))
                goto fail;
        } else {
            uint32_t last = j->next_obj;
            uint64_t xref_pos = j->byte_pos;
            if (text(j, "xref\n0 1\n0000000000 65535 f \n") || emitf(j, "3 %u\n", last - 2u))
                goto fail;
            for (uint32_t obj = 3; obj <= last; obj++)
                if (emitf(j, "%010llu 00000 n \n", (unsigned long long)j->xref[obj]))
                    goto fail;
            if (text(j, "1 2\n") || emitf(j, "%010llu 00000 n \n", (unsigned long long)j->xref[1]) ||
                emitf(j, "%010llu 00000 n \n", (unsigned long long)j->xref[2]) ||
                emitf(j, "trailer\n<<\n/Size %u\n/Root 1 0 R\n>>\nstartxref\n%llu\n%%%%EOF\n",
                      last + 1u, (unsigned long long)xref_pos))
                goto fail;
        }
        flush(j);
    }
    goto cleanup;
fail:
    j->failed = true;
cleanup:
    free(j->row);
    free(j->strip);
    free(j->rle);
    free(j->xref);
    free(j->page_objs);
    int rc = j->failed ? -1 : 0;
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if ((dpi != 300 && dpi != 600) || d->npapers < 1)
        return -1;
    int w = dots(d->papers[0].width, dpi);
    int h = dots(d->papers[0].height, dpi);
    uint8_t *row = malloc((size_t)w);
    if (!row)
        return -1;
    void *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = page_begin(j, w, h, 1);
    for (int y = 0; y < h && !rc; y++) {
        memset(row, 0xff, (size_t)w);
        if (y >= h / 4 && y < 3 * h / 4) {
            for (int x = w / 8; x < w - w / 8; x++) {
                uint8_t tone = 255;
                if (y < h / 4 + dpi / 16 || y >= 3 * h / 4 - dpi / 16 || x < w / 8 + dpi / 16 ||
                    x >= w - w / 8 - dpi / 16)
                    tone = 0;
                else if (y > h / 2 && y < h / 2 + dpi / 3) {
                    if (x >= w / 4 && x < w / 4 + dpi / 2)
                        tone = 0;
                    else if (x >= w / 2 - dpi / 4 && x < w / 2 + dpi / 4)
                        tone = 64;
                    else if (x >= 3 * w / 4 - dpi / 2 && x < 3 * w / 4)
                        tone = 160;
                    else if (x >= 3 * w / 4 && x < 3 * w / 4 + dpi / 2)
                        tone = 224;
                }
                row[x] = tone;
            }
        }
        rc = page_line(j, y, row);
        if (io->progress && y % 64 == 0)
            io->progress(io->ctx, y, h);
    }
    if (!rc)
        rc = page_end(j);
    free(row);
    int end = job_end(j);
    return rc || end ? -1 : 0;
}

const printer_driver_t hp_laserjet_tank_260x_driver = {
    .id = "hp-laserjet-tank-260x",
    .make_model = "HP LaserJet Tank MFP 260x",
    .usb_mfg = "HP",
    .usb_mdl = "HP LaserJet Tank MFP 260x",
    .usb_vid = 0x03f0,
    .usb_pid = 0x0774,
    .color = false,
    .scanner = true,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = papers,
    .npapers = 1,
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
