// Generic PCLm (PDF 1.7 + %PCLm 1.0 JPEG strips) color & grayscale driver.
// Reuses components/scanner/jpeg_enc.c so each 16-row strip is encoded with
// bounded RAM and emitted directly into PDF Image XObjects.
#include "printer_driver.h"
#include "jpeg_enc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#define MARGIN_PT 12
#define MARGIN_HMM 423
#define STRIP_H 16
#define JPEG_QUALITY 85

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const int paper_points[][2] = {{595, 842}, {612, 792}};

typedef struct {
    uint32_t obj_id;
    int y0;
    int sh;
} strip_ref_t;

typedef struct {
    printer_io_t io;
    int dpi, paper, margin, width, height;
    int src_w, src_h, bpp, next_y, lines;
    bool open, failed, gray;

    uint64_t byte_pos;
    uint32_t next_obj;

    uint64_t *xref;
    size_t xref_cap;

    uint32_t *page_objs;
    size_t npages, page_cap;

    strip_ref_t *strips;
    size_t nstrips, strip_cap;

    jpeg_enc_t *enc;
    int strip_y0, strip_h, strip_row;
    uint8_t *rgb_row;

    uint8_t *strip_data;
    size_t strip_len, strip_data_cap;

    uint8_t buf[4096];
    size_t used;
} pclm_job_t;

static int dots(int hundredth_mm, int dpi)
{
    return (hundredth_mm * dpi + 1270) / 2540;
}

static int flush(pclm_job_t *j)
{
    if (!j->failed && j->used && j->io.write(j->io.ctx, j->buf, j->used) < 0)
        j->failed = true;
    j->used = 0;
    return j->failed ? -1 : 0;
}

static int append(pclm_job_t *j, const void *data, size_t size)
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

static int text(pclm_job_t *j, const char *s)
{
    return append(j, s, strlen(s));
}

static int record_xref(pclm_job_t *j, uint32_t obj_id)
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

static int add_page_obj(pclm_job_t *j, uint32_t obj_id)
{
    if (j->npages >= j->page_cap) {
        size_t ncap = j->page_cap ? j->page_cap * 2 : 16;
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

static int add_strip_ref(pclm_job_t *j, uint32_t obj_id, int y0, int sh)
{
    if (j->nstrips >= j->strip_cap) {
        size_t ncap = j->strip_cap ? j->strip_cap * 2 : 128;
        strip_ref_t *ns = realloc(j->strips, ncap * sizeof(*ns));
        if (!ns) {
            j->failed = true;
            return -1;
        }
        j->strips = ns;
        j->strip_cap = ncap;
    }
    j->strips[j->nstrips++] = (strip_ref_t){.obj_id = obj_id, .y0 = y0, .sh = sh};
    return 0;
}

static int strip_write_cb(void *user, const uint8_t *data, size_t len)
{
    pclm_job_t *j = user;
    if (j->strip_len + len > j->strip_data_cap) {
        size_t ncap = j->strip_data_cap ? j->strip_data_cap * 2 : 8192;
        while (ncap < j->strip_len + len)
            ncap *= 2;
        uint8_t *nb = realloc(j->strip_data, ncap);
        if (!nb)
            return -1;
        j->strip_data = nb;
        j->strip_data_cap = ncap;
    }
    memcpy(j->strip_data + j->strip_len, data, len);
    j->strip_len += len;
    return 0;
}

static int start_strip(pclm_job_t *j)
{
    int sh = j->height - j->lines;
    if (sh > STRIP_H)
        sh = STRIP_H;
    j->strip_y0 = j->lines;
    j->strip_h = sh;
    j->strip_row = 0;
    j->strip_len = 0;
    j->enc = jpeg_enc_create_ex(j->width, sh, JPEG_QUALITY, j->dpi, j->gray, strip_write_cb, j);
    if (!j->enc) {
        j->failed = true;
        return -1;
    }
    return 0;
}

static int finish_strip(pclm_job_t *j)
{
    int rc = jpeg_enc_finish(j->enc);
    jpeg_enc_free(j->enc);
    j->enc = NULL;
    if (rc < 0) {
        j->failed = true;
        return -1;
    }
    uint32_t obj_id = ++j->next_obj;
    if (record_xref(j, obj_id))
        return -1;
    const char *cs = j->gray ? "/DeviceGray" : "/DeviceRGB";
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
                     "%u 0 obj\n<< /Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace %s "
                     "/BitsPerComponent 8 /Filter /DCTDecode /Length %zu >>\nstream\n",
                     (unsigned)obj_id, j->width, j->strip_h, cs, j->strip_len);
    if (n < 0 || (size_t)n >= sizeof(hdr) || append(j, hdr, (size_t)n) ||
        append(j, j->strip_data, j->strip_len) || text(j, "\nendstream\nendobj\n") ||
        add_strip_ref(j, obj_id, j->strip_y0, j->strip_h))
        return -1;
    return 0;
}

static int feed_rgb_row(pclm_job_t *j)
{
    if (!j->enc && start_strip(j))
        return -1;
    if (jpeg_enc_add_line(j->enc, j->rgb_row) < 0) {
        j->failed = true;
        return -1;
    }
    j->lines++;
    j->strip_row++;
    if (j->strip_row == j->strip_h)
        return finish_strip(j);
    return 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers)
        return NULL;
#ifdef ESP_PLATFORM
    // 600 dpi colour JPEG strip buffers need ~140 KiB; refuse on PSRAM-less targets.
    if (!heap_caps_get_total_size(MALLOC_CAP_SPIRAM) && dpi > 300)
        return NULL;
#endif
    pclm_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->dpi = dpi;
    j->paper = paper;
    j->margin = MARGIN_PT * dpi / 72;
    j->width = dots(d->papers[paper].width, dpi) - 2 * j->margin;
    j->height = dots(d->papers[paper].height, dpi) - 2 * j->margin;
    if (j->width < 1 || j->height < 1) {
        free(j);
        return NULL;
    }
    j->rgb_row = malloc((size_t)j->width * 3u);
    if (!j->rgb_row || text(j, "%PDF-1.7\n%PCLm 1.0\n") || record_xref(j, 1) ||
        text(j, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n")) {
        free(j->rgb_row);
        free(j->xref);
        free(j);
        return NULL;
    }
    j->next_obj = 2; // 2 is reserved for /Type /Pages written at job_end
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bpp)
{
    pclm_job_t *j = job;
    if (j->open || j->failed || src_w < 1 || src_w > 20000 || src_h < 1 || src_h > 30000 || (bpp != 1 && bpp != 3))
        return -1;
    j->open = true;
    j->src_w = src_w;
    j->src_h = src_h;
    j->bpp = bpp;
    j->gray = (bpp == 1);
    j->next_y = j->lines = 0;
    j->nstrips = 0;
    return 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    pclm_job_t *j = job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h)
        return -1;
    j->next_y++;
    if (y < j->margin || y - j->margin >= j->height)
        return 0;
    memset(j->rgb_row, 0xff, (size_t)j->width * 3u);
    if (px && j->src_w > j->margin) {
        int copy_w = j->src_w - j->margin;
        if (copy_w > j->width)
            copy_w = j->width;
        const uint8_t *src = px + (size_t)j->margin * (size_t)j->bpp;
        if (j->bpp == 3) {
            memcpy(j->rgb_row, src, (size_t)copy_w * 3u);
        } else {
            for (int x = 0; x < copy_w; ++x) {
                uint8_t g = src[x];
                j->rgb_row[x * 3 + 0] = g;
                j->rgb_row[x * 3 + 1] = g;
                j->rgb_row[x * 3 + 2] = g;
            }
        }
    }
    return feed_rgb_row(j);
}

static int page_end(void *job)
{
    pclm_job_t *j = job;
    if (!j->open || j->failed)
        return -1;
    memset(j->rgb_row, 0xff, (size_t)j->width * 3u);
    while (j->lines < j->height) {
        if (feed_rgb_row(j))
            return -1;
    }

    // Build Content stream listing every JPEG strip XObject top-to-bottom.
    size_t ccap = j->nstrips * 64 + 64;
    char *cbuf = malloc(ccap);
    if (!cbuf) {
        j->failed = true;
        return -1;
    }
    size_t clen = 0;
    int pw = paper_points[j->paper][0], ph = paper_points[j->paper][1];
    double w_pt = (double)j->width * 72.0 / (double)j->dpi;
    double tx_pt = (double)MARGIN_PT;
    for (size_t i = 0; i < j->nstrips; ++i) {
        double sh_pt = (double)j->strips[i].sh * 72.0 / (double)j->dpi;
        double ty_pt = (double)ph - (double)MARGIN_PT - (double)(j->strips[i].y0 + j->strips[i].sh) * 72.0 / (double)j->dpi;
        if (clen + 80 >= ccap) {
            ccap *= 2;
            char *nb = realloc(cbuf, ccap);
            if (!nb) {
                free(cbuf);
                j->failed = true;
                return -1;
            }
            cbuf = nb;
        }
        int k = snprintf(cbuf + clen, ccap - clen, "q %.2f 0 0 %.2f %.2f %.2f cm /Im%zu Do Q\n", w_pt, sh_pt, tx_pt,
                         ty_pt, i);
        if (k < 0) {
            free(cbuf);
            j->failed = true;
            return -1;
        }
        clen += (size_t)k;
    }

    uint32_t content_obj = ++j->next_obj;
    char chdr[96];
    int hn = snprintf(chdr, sizeof(chdr), "%u 0 obj\n<< /Length %zu >>\nstream\n", (unsigned)content_obj, clen);
    if (hn < 0 || (size_t)hn >= sizeof(chdr) || record_xref(j, content_obj) || append(j, chdr, (size_t)hn) ||
        append(j, cbuf, clen) || text(j, "\nendstream\nendobj\n")) {
        free(cbuf);
        return -1;
    }
    free(cbuf);

    uint32_t page_obj = ++j->next_obj;
    if (record_xref(j, page_obj))
        return -1;
    char phead[256];
    int pn = snprintf(phead, sizeof(phead),
                      "%u 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %d %d] /Resources << /XObject <<",
                      (unsigned)page_obj, pw, ph);
    if (pn < 0 || (size_t)pn >= sizeof(phead) || append(j, phead, (size_t)pn))
        return -1;
    for (size_t i = 0; i < j->nstrips; ++i) {
        char entry[48];
        int en = snprintf(entry, sizeof(entry), " /Im%zu %u 0 R", i, (unsigned)j->strips[i].obj_id);
        if (en < 0 || (size_t)en >= sizeof(entry) || append(j, entry, (size_t)en))
            return -1;
    }
    char ptail[96];
    int tn = snprintf(ptail, sizeof(ptail), " >> >> /Contents %u 0 R >>\nendobj\n", (unsigned)content_obj);
    if (tn < 0 || (size_t)tn >= sizeof(ptail) || append(j, ptail, (size_t)tn) || add_page_obj(j, page_obj))
        return -1;

    j->open = false;
    return 0;
}

static int job_end(void *job)
{
    pclm_job_t *j = job;
    if (j->open && page_end(j))
        j->failed = true;
    if (!j->failed) {
        if (record_xref(j, 2) || text(j, "2 0 obj\n<< /Type /Pages /Kids ["))
            goto fail;
        for (size_t i = 0; i < j->npages; ++i) {
            char ref[32];
            int rn = snprintf(ref, sizeof(ref), "%s%u 0 R", i ? " " : "", (unsigned)j->page_objs[i]);
            if (rn < 0 || (size_t)rn >= sizeof(ref) || append(j, ref, (size_t)rn))
                goto fail;
        }
        char ptail[64];
        int ptn = snprintf(ptail, sizeof(ptail), "] /Count %zu >>\nendobj\n", j->npages);
        if (ptn < 0 || (size_t)ptn >= sizeof(ptail) || append(j, ptail, (size_t)ptn))
            goto fail;

        uint64_t xref_pos = j->byte_pos;
        char xhdr[64];
        int xn = snprintf(xhdr, sizeof(xhdr), "xref\n0 %u\n0000000000 65535 f \n", (unsigned)(j->next_obj + 1));
        if (xn < 0 || (size_t)xn >= sizeof(xhdr) || append(j, xhdr, (size_t)xn))
            goto fail;
        for (uint32_t id = 1; id <= j->next_obj; ++id) {
            char line[32];
            int ln = snprintf(line, sizeof(line), "%010llu 00000 n \n", (unsigned long long)j->xref[id]);
            if (ln != 20 || append(j, line, 20))
                goto fail;
        }
        char tr[128];
        int trn = snprintf(tr, sizeof(tr), "trailer\n<< /Size %u /Root 1 0 R >>\nstartxref\n%llu\n%%%%EOF\n",
                           (unsigned)(j->next_obj + 1), (unsigned long long)xref_pos);
        if (trn < 0 || (size_t)trn >= sizeof(tr) || append(j, tr, (size_t)trn) || flush(j) ||
            (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0))
            goto fail;
    }
    goto cleanup;
fail:
    j->failed = true;
cleanup:
    if (j->enc)
        jpeg_enc_free(j->enc);
    free(j->rgb_row);
    free(j->strip_data);
    free(j->strips);
    free(j->page_objs);
    free(j->xref);
    int rc = j->failed ? -1 : 0;
    free(j);
    return rc;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    if (!printer_driver_has_dpi(d, dpi))
        return -1;
    int w = dots(d->papers[0].width, dpi), h = dots(d->papers[0].height, dpi);
    uint8_t *row = malloc((size_t)w * 3u);
    if (!row)
        return -1;
    void *j = job_begin(d, io, dpi, 0);
    if (!j) {
        free(row);
        return -1;
    }
    int rc = page_begin(j, w, h, 3);
    for (int y = 0; y < h && !rc; ++y) {
        const uint8_t *px = NULL;
        if (y >= h / 4 && y < 3 * h / 4) {
            memset(row, 255, (size_t)w * 3u);
            for (int x = w / 8; x < w - w / 8; ++x) {
                uint8_t r = 255, g = 255, b = 255;
                if (y < h / 4 + dpi / 16 || y >= 3 * h / 4 - dpi / 16 || x < w / 8 + dpi / 16 ||
                    x >= w - w / 8 - dpi / 16) {
                    r = g = b = 0;
                } else if (y > h / 2 && y < h / 2 + dpi / 3) {
                    r = (uint8_t)((x - w / 8) * 255 / (w - 2 * (w / 8)));
                    g = 48;
                    b = (uint8_t)(255 - r);
                }
                row[x * 3 + 0] = r;
                row[x * 3 + 1] = g;
                row[x * 3 + 2] = b;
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

const printer_driver_t generic_pclm_driver = {
    .id = "generic-pclm",
    .make_model = "Generic PCLm Printer",
    .usb_mfg = "Generic",
    .usb_mdl = "PCLm Printer",
    .color = true,
    .scanner = false,
    .resolutions = {150, 300, 600},
    .nresolutions = 3,
    .papers = papers,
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
