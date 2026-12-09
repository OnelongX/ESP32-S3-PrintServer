// Canon G3010 family: CN IJ 5.60 IVEC envelope around one PWG stream per page.
// SendData requires the compressed length before the payload. Hold one page,
// not a full job, in the same PSRAM pool used by the mutually exclusive scanner.
#include "printer_driver.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "canon_bjl.h"
#ifdef ESP_PLATFORM
#include "shared_buf.h"
#endif

#define W 4800
#define ROW (W * 3u)
#define HDR 1796
static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const struct { int x, y, h, wpt, hpt, left, bottom, right, top; } geo[] = {
    {80, 71, 6826, 595, 842, 9, 14, 585, 833},
    {151, 71, 6411, 612, 792, 18, 14, 594, 783},
};
typedef struct {
    printer_io_t io;
    uint8_t *spool, *row, *previous;
    size_t cap, used;
    int paper, w, h, bpp, y, rows, copies;
    bool open, pending, started, encode_failed, link_failed, private_spool, fixed_stamp;
} job_t;

static int emit(job_t *j, const void *p, size_t n)
{
    if (!j->link_failed && j->io.write(j->io.ctx, p, n) < 0) j->link_failed = true;
    return j->link_failed ? -1 : 0;
}

static int command(job_t *j, const char *op, const char *params)
{
    char xml[1024];
    int n = snprintf(xml, sizeof xml,
        "<?xml version=\"1.0\" encoding=\"utf-8\" ?>"
        "<cmd xmlns:ivec=\"http://www.canon.com/ns/cmd/2008/07/common/\""
        " xmlns:vcn=\"http://www.canon.com/ns/cmd/2008/07/canon/\">"
        "<ivec:contents><ivec:operation>%s</ivec:operation><ivec:param_set servicetype=\"print\">"
        "<ivec:jobID>00000002</ivec:jobID>%s</ivec:param_set></ivec:contents></cmd>", op, params);
    if (n <= 0 || (size_t)n >= sizeof xml) { j->link_failed = true; return -1; }
    return emit(j, xml, (size_t)n);
}

static void header_u32(job_t *j, int off, unsigned v)
{
    uint8_t *p = j->spool + 4 + off;
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

static int append(job_t *j, const void *p, size_t n)
{
    if (n > j->cap - j->used) { j->encode_failed = true; return -1; }
    memcpy(j->spool + j->used, p, n);
    j->used += n;
    return 0;
}

static bool eq(const uint8_t *a, const uint8_t *b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

static int pack(job_t *j)
{
    const uint8_t *r = j->previous;
    uint8_t count = (uint8_t)(j->copies - 1);
    if (append(j, &count, 1)) return -1;
    for (int x = 0; x < W;) {
        int max = W - x < 128 ? W - x : 128;
        int n = 1;
        while (n < max && eq(r + 3*x, r + 3*(x+n))) ++n;
        if (n > 1 || max == 1) {
            uint8_t run[] = {(uint8_t)(n-1), r[3*x], r[3*x+1], r[3*x+2]};
            if (append(j, run, sizeof run)) return -1;
        } else {
            while (n < max && (x+n+1 == W || !eq(r + 3*(x+n), r + 3*(x+n+1)))) ++n;
            count = n == 1 ? 0 : (uint8_t)(257-n);
            if (append(j, &count, 1) || append(j, r+3*x, (size_t)n*3)) return -1;
        }
        x += n;
    }
    return 0;
}

static int row_done(job_t *j)
{
    ++j->rows;
    if (j->copies && j->copies < 256 && !memcmp(j->row, j->previous, ROW)) { ++j->copies; return 0; }
    if (j->copies && pack(j)) return -1;
    uint8_t *tmp = j->row;
    j->row = j->previous;
    j->previous = tmp;
    j->copies = 1;
    return 0;
}

static int send_page(job_t *j, bool more)
{
    char args[400];
    j->pending = false;
    if (j->io.stopped && j->io.stopped(j->io.ctx)) return -1;
    if (!j->started) {
        char stamp[16] = "20200101000000";
#ifdef ESP_PLATFORM
        time_t now = time(NULL);
        struct tm utc;
        if (!j->fixed_stamp && now >= 1577836800 && gmtime_r(&now, &utc))
            strftime(stamp, sizeof stamp, "%Y%m%d%H%M%S", &utc);
#endif
        snprintf(args, sizeof args, "<ivec:mismatch_mode>none</ivec:mismatch_mode>"
                 "<ivec:datetime>%s</ivec:datetime>", stamp);
        if (command(j, "StartJob", "<ivec:bidi>0</ivec:bidi><vcn:forcepmdetection>OFF</vcn:forcepmdetection>"
                    "<ivec:jobname/><ivec:username/><ivec:computername/>"
                    "<ivec:job_description><![CDATA[OnePrint]]></ivec:job_description>"
                    "<vcn:host_environment>linux</vcn:host_environment>") ||
            command(j, "SetJobConfiguration", args)) return -1;
        snprintf(args, sizeof args, "<ivec:papersize>%s</ivec:papersize><ivec:papertype>stationery</ivec:papertype>"
                 "<ivec:borderlessprint>OFF</ivec:borderlessprint><ivec:printcolormode>%s</ivec:printcolormode>"
                 "<ivec:duplexprint>OFF</ivec:duplexprint>", papers[j->paper].pwg, "color");
        if (command(j, "SetConfiguration", args)) return -1;
        j->started = true;
    }
    snprintf(args, sizeof args, "<vcn:ijoperation>SetPageConfiguration</vcn:ijoperation><vcn:nextpage>%s</vcn:nextpage>",
             more ? "ON" : "OFF");
    if (command(j, "VendorCmd", args)) return -1;
    snprintf(args, sizeof args, "<ivec:format>PWGRaster</ivec:format><ivec:datasize>%zu</ivec:datasize>", j->used);
    if (command(j, "SendData", args)) return -1;
    for (size_t pos = 0; pos < j->used;) {
        size_t n = j->used - pos;
        if (n > 4096) n = 4096;
        // SendData has promised the full binary payload. No XML is legal
        // until it ends; let the transport reset a partially sent job.
        if (j->io.stopped && j->io.stopped(j->io.ctx)) { j->link_failed = true; return -1; }
        if (emit(j, j->spool + pos, n)) return -1;
        pos += n;
    }
    return 0;
}

static job_t *allocate(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper, bool probe)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper > 1) return NULL;
    job_t *j = BJL_MALLOC_BULK(sizeof(*j) + ROW * 2);
    if (!j) return NULL;
    memset(j, 0, sizeof *j);
    if (probe) {
        j->cap = 32 * 1024;
        j->spool = BJL_MALLOC_BULK(j->cap);
        j->private_spool = j->fixed_stamp = true;
    } else {
#ifdef ESP_PLATFORM
        j->spool = sbuf_acquire(SBUF_PRINT, &j->cap);
#else
        j->cap = 7u * 1024 * 1024;
        j->spool = malloc(j->cap);
#endif
    }
    if (!j->spool) { free(j); return NULL; }
    j->row = (uint8_t *)(j + 1);
    j->previous = j->row + ROW;
    j->io = *io;
    j->paper = paper;
    return j;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    return allocate(d, io, dpi, paper, false);
}

static int page_begin(void *ctx, int w, int h, int bpp)
{
    job_t *j = ctx;
    if (j->link_failed || j->encode_failed) return -1;
    if (j->open || w < 1 || h < 1 || (bpp != 1 && bpp != 3) || j->cap < 4+HDR) {
        j->encode_failed = true;
        return -1;
    }
    if (j->pending && send_page(j, true)) return -1;
    // The print mode is job-wide. Use color mode with RGB wire data even for a gray source.
    j->w=w; j->h=h; j->bpp=bpp; j->y=j->rows=j->copies=0; j->open=true;
    j->used = 4+HDR;
    memset(j->spool, 0, j->used);
    memcpy(j->spool, "RaS2PwgRaster", 13);
    memcpy(j->spool+4+128, "plain", 5);
    memcpy(j->spool+4+1732, papers[j->paper].name, strlen(papers[j->paper].name));
    int p=j->paper;
    header_u32(j,276,600); header_u32(j,280,600);
    header_u32(j,284,geo[p].left); header_u32(j,288,geo[p].bottom);
    header_u32(j,292,geo[p].right); header_u32(j,296,geo[p].top);
    header_u32(j,340,1); header_u32(j,352,geo[p].wpt); header_u32(j,356,geo[p].hpt);
    header_u32(j,372,W); header_u32(j,376,geo[p].h); header_u32(j,384,8); header_u32(j,388,24);
    header_u32(j,392,ROW); header_u32(j,400,19); header_u32(j,420,3); header_u32(j,452,1);
    header_u32(j,464,geo[p].left*600); header_u32(j,468,geo[p].bottom*600);
    header_u32(j,472,geo[p].right*600); header_u32(j,476,geo[p].top*600); header_u32(j,480,0xffffff);
    return 0;
}

static int page_line(void *ctx, int y, const uint8_t *px)
{
    job_t *j = ctx;
    if (j->link_failed || j->encode_failed) return -1;
    if (!j->open || y != j->y || y >= j->h) { j->encode_failed = true; return -1; }
    ++j->y;
    int x=geo[j->paper].x, top=geo[j->paper].y;
    if (y < top || y >= top+geo[j->paper].h) return 0;
    int take=j->w-x;
    if (take>W) take=W;
    if (!px || take<=0) memset(j->row,255,ROW);
    else {
        if (j->bpp==3) memcpy(j->row,px+(size_t)x*3,(size_t)take*3);
        else for (int i=0;i<take;++i) memset(j->row+3*i,px[x+i],3);
        memset(j->row+3*take,255,(size_t)(W-take)*3);
    }
    return row_done(j);
}

static int page_end(void *ctx)
{
    job_t *j = ctx;
    if (j->link_failed || j->encode_failed) return -1;
    if (!j->open || j->y != j->h) { j->encode_failed = true; return -1; }
    while (j->rows < geo[j->paper].h) {
        memset(j->row,255,ROW);
        if (row_done(j)) return -1;
    }
    if (pack(j)) return -1;
    j->open=false; j->pending=true;
    return 0;
}

static int job_end(void *ctx)
{
    job_t *j = ctx;
    if (j->pending && !j->link_failed && !j->encode_failed)
        send_page(j, false); // checks cancellation before emitting any bytes
    // The failing raster callback already signals a document failure. If the
    // previous page finished on the wire, EndJob can close it even when the
    // next page was discarded. Never append XML to a broken binary payload.
    if (j->started && !j->link_failed &&
        (command(j, "EndJob", "") || (j->io.sync && j->io.sync(j->io.ctx, NULL) < 0)))
        j->link_failed = true;
    int rc = j->link_failed ? -1 : 0;
#ifdef ESP_PLATFORM
    if (j->private_spool) free(j->spool);
    else sbuf_release(SBUF_PRINT, 0);
#else
    free(j->spool);
#endif
    free(j);
    return rc;
}

static int fixed_page(const printer_driver_t *d, const printer_io_t *io, int dpi, bool probe)
{
    job_t *j=allocate(d,io,dpi,0,probe);
    if (!j) return -1;
    uint8_t *r=BJL_MALLOC_BULK(4960*3);
    int rc=r ? page_begin(j,4960,7016,3) : -1;
    if (!rc) {
        memset(r,255,4960*3);
        for(int x=800;x<4160;++x) {
            unsigned band=(x-800)/840;
            for(int c=0;c<3;++c) r[x*3+c]=(band==(unsigned)c)?230:35;
        }
        for(int y=0;y<7016 && !rc;++y) {
            rc=page_line(j,y,y>=2600 && y<4300?r:NULL);
            if (io->progress && (y&63)==63) io->progress(io->ctx,y+1,7016);
        }
        if (!rc) rc=page_end(j);
    }
    free(r);
    int end = job_end(j);
    return end || rc || (io->stopped && io->stopped(io->ctx)) ? -1 : 0;
}

static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    return fixed_page(d, io, dpi, false);
}

static int canon_g3010_probe(const printer_driver_t *d, const printer_io_t *io)
{
    return fixed_page(d, io, 600, true);
}

const printer_driver_t canon_g3010_driver = {
    .id="canon-g3010-ivec", .make_model="Canon G3010 series", .usb_mfg="Canon", .usb_mdl="G3010 series",
    .usb_vid=0x04a9,.usb_pid=0x183b,.color=true,.scanner=true,.resolutions={600},.nresolutions=1,
    .papers=papers,.npapers=2,.margin_left=640,.margin_right=640,.margin_top=300,.margin_bottom=510,
    .job_begin=job_begin,.page_begin=page_begin,.page_line=page_line,.page_end=page_end,.job_end=job_end,.test_page=test_page,.probe=canon_g3010_probe,
};
