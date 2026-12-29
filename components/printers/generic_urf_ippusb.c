// IPP-USB persona over the printer-class usblp bulk endpoint with UNIRAST W8.
// The delivered iP2780 target exposes class7/1/2 and parses HTTP chunked
// requests directly. One HTTP/IPP Print-Job per network page. Target: A4 simplex.
#include "printer_driver.h"
#include "usb_ipp_transport.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#else
#include <unistd.h>
#endif

static const printer_paper_t papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};

typedef struct {
    printer_io_t io;
    bool open, failed, color;
    int dpi, src_w, src_h, bpp, out_bpp, next_y;
    uint8_t buf[4096];
    size_t used;
    bool buffering, multipage, job_request, doc_mode;
    int doc_pages;
    uint8_t *request;
    size_t request_len, request_cap;
} urf_job_t;

static void be16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static int raw_write(urf_job_t *j, const void *p, size_t n)
{
    if (j->buffering && !j->failed) {
        if (j->request_len + n > j->request_cap) {
            size_t cap = j->request_cap ? j->request_cap : 8192;
            while (cap < j->request_len + n) cap *= 2;
            uint8_t *q = realloc(j->request, cap);
            if (!q) j->failed = true;
            else { j->request = q; j->request_cap = cap; }
        }
        if (!j->failed) {
            memcpy(j->request + j->request_len, p, n);
            j->request_len += n;
        }
        return j->failed ? -1 : 0;
    }
    if (!j->failed && n && j->io.write(j->io.ctx, p, n) < 0) j->failed = true;
    return j->failed ? -1 : 0;
}
static int chunk_flush(urf_job_t *j)
{
    if (j->failed || !j->used) return j->failed ? -1 : 0;
    if (j->doc_mode) {
        // Multipage mode first accumulates the raw URF pages; the HTTP/IPP
        // wrapper is built once at job_end with the real page count.
        if (raw_write(j, j->buf, j->used)) return -1;
        j->used = 0;
        return 0;
    }
    char h[24];
    int n = snprintf(h, sizeof(h), "%zx\r\n", j->used);
    if (n < 0 || (size_t)n >= sizeof(h) || raw_write(j, h, (size_t)n) ||
        raw_write(j, j->buf, j->used) || raw_write(j, "\r\n", 2)) return -1;
    j->used = 0;
    return 0;
}
static int chunk_append(urf_job_t *j, const void *data, size_t n)
{
    const uint8_t *p = data;
    while (n && !j->failed) {
        if (j->used == sizeof(j->buf) && chunk_flush(j)) return -1;
        size_t take = sizeof(j->buf) - j->used;
        if (take > n) take = n;
        memcpy(j->buf + j->used, p, take);
        j->used += take; p += take; n -= take;
    }
    return j->failed ? -1 : 0;
}
static int chunk_byte(urf_job_t *j, uint8_t b) { return chunk_append(j, &b, 1); }
static int ipp_attr(urf_job_t *j, uint8_t tag, const char *name, const char *val)
{
    uint16_t nl = (uint16_t)strlen(name), vl = (uint16_t)strlen(val);
    uint8_t b[2];
    if (chunk_byte(j, tag)) return -1;
    be16(b, nl); if (chunk_append(j, b, 2) || chunk_append(j, name, nl)) return -1;
    be16(b, vl); return chunk_append(j, b, 2) || chunk_append(j, val, vl) ? -1 : 0;
}

static int start_request(urf_job_t *j, unsigned pages)
{
    static const char http_hdr[] =
        "POST /ipp/print HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/ipp\r\n"
        "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
    static const uint8_t ipp_hdr[9] = {0x02,0x00,0x00,0x02,0x00,0x00,0x00,0x01,0x01};
    uint8_t doc_head[12] = {'U','N','I','R','A','S','T',0,0,0,0,1};
    be32(doc_head + 8, (uint32_t)pages);
    if (raw_write(j, http_hdr, sizeof(http_hdr)-1) || chunk_append(j, ipp_hdr, sizeof(ipp_hdr)) ||
        ipp_attr(j,0x47,"attributes-charset","utf-8") ||
        ipp_attr(j,0x48,"attributes-natural-language","en") ||
        ipp_attr(j,0x45,"printer-uri","ipp://localhost/ipp/print") ||
        ipp_attr(j,0x42,"requesting-user-name","ESP32") ||
        ipp_attr(j,0x42,"job-name","ESP32 Print Bridge") ||
        ipp_attr(j,0x49,"document-format","image/urf") || chunk_byte(j,0x02) ||
        ((j->io.sides == 1 || j->io.sides == 2) &&
         ipp_attr(j,0x44,"sides", j->io.sides == 1 ? "two-sided-long-edge" : "two-sided-short-edge")) ||
        chunk_byte(j,0x03) || chunk_append(j,doc_head,sizeof(doc_head))) return -1;
    return 0;
}

static int write_page_header(urf_job_t *j)
{
    uint8_t ph[32] = {0};
    ph[0] = (uint8_t)(j->out_bpp * 8); // W8=8, SRGB24=24
    ph[1] = j->out_bpp == 3 ? 1 : 0;   // sRGB=1, grayscale=0
    ph[2] = (uint8_t)(j->io.sides == 1 ? 2 : j->io.sides == 2 ? 3 : 0); // 0=simplex, 2=long-edge, 3=short-edge
    ph[3] = 4; // quality
    be32(ph+4, 1); // roll-fed media
    be32(ph+8, 0); // media type
    be32(ph+12,(uint32_t)j->src_w);
    be32(ph+16,(uint32_t)j->src_h);
    be32(ph+20,(uint32_t)j->dpi);
    return chunk_append(j, ph, sizeof(ph));
}

static void pixel_at(const urf_job_t *j, const uint8_t *px, int x, uint8_t out[3])
{
    if (!px) {
        out[0] = out[1] = out[2] = 0xff;
        return;
    }
    const uint8_t *p = px + (size_t)x * (size_t)j->bpp;
    if (j->out_bpp == 3) {
        out[0] = p[0];
        out[1] = p[1];
        out[2] = p[2];
    } else if (j->bpp == 1) {
        out[0] = p[0];
    } else {
        out[0] = (uint8_t)((77u*p[0] + 150u*p[1] + 29u*p[2] + 128u) >> 8);
    }
}
static bool same_pixel(const urf_job_t *j, const uint8_t a[3], const uint8_t b[3])
{
    return j->out_bpp == 3 ? (a[0] == b[0] && a[1] == b[1] && a[2] == b[2]) : (a[0] == b[0]);
}
static bool white_pixel(const urf_job_t *j, const uint8_t a[3])
{
    return j->out_bpp == 3 ? (a[0] == 0xff && a[1] == 0xff && a[2] == 0xff) : (a[0] == 0xff);
}
static int encode_row(urf_job_t *j, const uint8_t *px)
{
    if (chunk_byte(j, 0)) return -1; // one physical output row
    if (!px) return chunk_byte(j, 0x80);
    const size_t b = (size_t)j->out_bpp;
    int last = j->src_w - 1;
    uint8_t p[3], q[3], r[3];
    while (last >= 0) {
        pixel_at(j, px, last, p);
        if (!white_pixel(j, p)) break;
        last--;
    }
    for (int x = 0; x <= last;) {
        int run = 1;
        pixel_at(j, px, x, p);
        while (x + run <= last && run < 128) {
            pixel_at(j, px, x + run, q);
            if (!same_pixel(j, p, q)) break;
            run++;
        }
        if (run >= 2 || x == last) {
            if (chunk_byte(j, (uint8_t)(run - 1)) || chunk_append(j, p, b)) return -1;
            x += run;
            continue;
        }
        int start = x, lit = 0;
        while (x <= last && lit < 128) {
            pixel_at(j, px, x, p);
            if (x + 2 <= last) {
                pixel_at(j, px, x + 1, q);
                pixel_at(j, px, x + 2, r);
                if (same_pixel(j, p, q) && same_pixel(j, p, r)) break;
            }
            x++; lit++;
        }
        if (lit == 1) {
            pixel_at(j, px, start, p);
            if (chunk_byte(j, 0) || chunk_append(j, p, b)) return -1;
        } else {
            if (chunk_byte(j, (uint8_t)(257 - lit))) return -1;
            for (int k = start; k < start + lit; k++) {
                pixel_at(j, px, k, p);
                if (chunk_append(j, p, b)) return -1;
            }
        }
    }
    return chunk_byte(j, 0x80); // trailing white fills to row width
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper)
{
    if (!io || !io->write || (dpi != 300 && dpi != 600) || paper < 0 || paper >= 2) return NULL;
    urf_job_t *j = calloc(1,sizeof(*j));
    if (!j) return NULL;
    j->io = *io; j->dpi = dpi; j->color = d && d->color;
    // Assemble the complete HTTP request in memory. Cancel-Job can then drop
    // a partial page without leaving an unterminated chunk stream in the
    // IPP-USB printer's parser.
    j->buffering = true;
    j->multipage = d && d->usb_ipp;
    j->doc_mode = j->multipage;
    return j;
}
static int page_begin(void *job,int src_w,int src_h,int bpp)
{
    urf_job_t *j = job;
    if (!j || j->open || j->failed || src_w < 1 || src_w > 10000 || src_h < 1 || src_h > 20000 ||
        (bpp != 1 && bpp != 3)) return -1;
    j->src_w=src_w; j->src_h=src_h; j->bpp=bpp; j->out_bpp=(j->color && bpp==3)?3:1; j->next_y=0;
    j->buffering=true;
    if (j->multipage) {
        j->doc_pages++;
    } else {
        j->used=0; j->request_len=0;
        if (start_request(j, 1)) return -1;
    }
    if (write_page_header(j)) return -1;
    j->open=true;
    return 0;
}
static int page_line(void *job,int y,const uint8_t *px)
{
    urf_job_t *j=job;
    if (!j->open || j->failed || y != j->next_y || y >= j->src_h) return -1;
    j->next_y++;
    return encode_row(j,px);
}
static int page_end(void *job)
{
    urf_job_t *j=job;
    if (!j->open || j->failed) return -1;
    while (j->next_y < j->src_h)
        if (encode_row(j,NULL) || ++j->next_y < 0) return -1;
    if (j->io.stopped && j->io.stopped(j->io.ctx)) return -1;
    if (j->multipage) {
        if (chunk_flush(j)) return -1;
        j->open=false;
        return 0;
    }
    if (chunk_flush(j) || raw_write(j,"0\r\n\r\n",5)) return -1;
    j->buffering = false;
    if (!j->io.sync) return -1;
    if ((j->request_len && raw_write(j,j->request,j->request_len) < 0)) return -1;
    j->request_len = 0;
    if (j->io.sync(j->io.ctx,"UNIRAST")) return -1;
    j->open=false;
    return 0;
}
static int job_end(void *job)
{
    urf_job_t *j=job;
    if (j->multipage) {
        bool canceled = j->io.stopped && j->io.stopped(j->io.ctx);
        if (!canceled && !j->failed && j->doc_pages > 0 && j->request_len) {
            // The controller may cancel immediately after the document
            // truncates; give the IPP cancel flag a moment to arrive so an
            // aborted job does not leave an unsolicited HTTP response in the
            // simulator/printer IN endpoint for the next job.
#ifdef ESP_PLATFORM
            vTaskDelay(pdMS_TO_TICKS(30));
#else
            usleep(30000);
#endif
            if (j->io.stopped && j->io.stopped(j->io.ctx)) canceled = true;
        }
        if (!canceled && !j->failed && j->doc_pages > 0 && j->request_len) {
            uint8_t *raw_doc = j->request;
            size_t raw_len = j->request_len;
            unsigned pages = (unsigned)j->doc_pages;
            j->request = NULL; j->request_len = 0; j->request_cap = 0;
            j->doc_mode = false; j->buffering = true; j->used = 0;
            if (start_request(j, pages) || chunk_append(j, raw_doc, raw_len) ||
                chunk_flush(j) || raw_write(j, "0\r\n\r\n", 5)) j->failed = true;
            j->buffering = false;
            if (!j->failed && raw_write(j, j->request, j->request_len) < 0) j->failed = true;
            if (!j->failed && j->io.sync && j->io.sync(j->io.ctx, "UNIRAST") < 0) j->failed = true;
            free(raw_doc);
            j->request_len = 0;
        }
        int rc=j->failed || j->open ? -1 : 0;
        free(j->request);
        free(j);
        return rc;
    }
    int rc=j->failed || j->open ? -1 : 0;
    free(j->request);
    free(j);
    return rc;
}
static int test_page(const printer_driver_t *d,const printer_io_t *io,int dpi,const char *label)
{
    (void)d;(void)label;
    int w=dpi==300?2480:4960, h=dpi==300?3508:7016;
    uint8_t *row=malloc((size_t)w); if(!row)return -1;
    memset(row,255,(size_t)w);
    for(int x=w/4;x<w*3/4;x++) row[x]=0;
    urf_job_t *j=job_begin(d,io,dpi,0); if(!j){free(row);return -1;}
    int rc=page_begin(j,w,h,1); if(!rc) rc=page_line(j,0,row);
    if(!rc) rc=page_end(j);
    int end=job_end(j); free(row); return rc||end?-1:0;
}

const printer_driver_t generic_urf_ippusb_driver = {
    .id="generic-urf-ippusb", .make_model="IPP-USB UNIRAST W8 (reference)",
    .usb_mfg="Canon", .usb_mdl="iP2700 series",
    .usb_vid=0x04a9,.usb_pid=0x10d3,
    .color=false,.scanner=false,.usb_ipp=false,
    .resolutions={300,600},.nresolutions=2,
    .papers=papers,.npapers=2,
    .margin_left=0,.margin_right=0,.margin_top=0,.margin_bottom=0,
    .job_begin=job_begin,.page_begin=page_begin,.page_line=page_line,
    .page_end=page_end,.job_end=job_end,.test_page=test_page,
};

// Epson EcoTank L3110 exposes class7/1/2 printer interface first; its formal
// airprint_ippusb profile accepts the same buffered HTTP/IPP UNIRAST W8
// requests. Keep distinct identity and leave legacy epson-escpr untouched.
const printer_driver_t epson_l3110_urf_driver = {
    .id="epson-l3110-urf", .make_model="Epson EcoTank L3110 (URF IPP-USB)",
    .usb_mfg="Epson", .usb_mdl="L3110 Series",
    .usb_vid=0x04b8,.usb_pid=0x1142,
    .color=true,.scanner=false,.usb_ipp=false,
    .resolutions={300,600},.nresolutions=2,
    .papers=papers,.npapers=2,
    .margin_left=0,.margin_right=0,.margin_top=0,.margin_bottom=0,
    .job_begin=job_begin,.page_begin=page_begin,.page_line=page_line,
    .page_end=page_end,.job_end=job_end,.test_page=test_page,
};

const printer_driver_t epson_l3150_urf_driver = {
    .id="epson-l3150-urf", .make_model="Epson EcoTank L3150 (URF IPP-USB)",
    .usb_mfg="Epson", .usb_mdl="L3150 Series", .usb_vid=0x04b8,.usb_pid=0x1143,
    .color=true,.scanner=false,.usb_ipp=false,.resolutions={300,600},.nresolutions=2,
    .papers=papers,.npapers=2,.margin_left=0,.margin_right=0,.margin_top=0,.margin_bottom=0,
    .job_begin=job_begin,.page_begin=page_begin,.page_line=page_line,
    .page_end=page_end,.job_end=job_end,.test_page=test_page,
};
const printer_driver_t epson_l3250_urf_driver = {
    .id="epson-l3250-urf", .make_model="Epson EcoTank L3250 (URF IPP-USB)",
    .usb_mfg="Epson", .usb_mdl="L3250 Series", .usb_vid=0x04b8,.usb_pid=0x118a,
    .color=true,.scanner=false,.usb_ipp=false,.resolutions={300,600},.nresolutions=2,
    .papers=papers,.npapers=2,.margin_left=0,.margin_right=0,.margin_top=0,.margin_bottom=0,
    .job_begin=job_begin,.page_begin=page_begin,.page_line=page_line,
    .page_end=page_end,.job_end=job_end,.test_page=test_page,
};
const printer_driver_t epson_l4168_urf_driver = {
    .id="epson-l4168-urf", .make_model="Epson EcoTank L4168 (URF IPP-USB)",
    .usb_mfg="Epson", .usb_mdl="L4160 Series", .usb_vid=0x04b8,.usb_pid=0x1135,
    .color=true,.duplex=DUPLEX_NORMAL,.scanner=false,.usb_ipp=false,.resolutions={300,600},.nresolutions=2,
    .papers=papers,.npapers=2,.margin_left=0,.margin_right=0,.margin_top=0,.margin_bottom=0,
    .job_begin=job_begin,.page_begin=page_begin,.page_line=page_line,
    .page_end=page_end,.job_end=job_end,.test_page=test_page,
};
const printer_driver_t epson_l4268_urf_driver = {
    .id="epson-l4268-urf", .make_model="Epson EcoTank L4268 (URF IPP-USB)",
    .usb_mfg="Epson", .usb_mdl="L4260 Series", .usb_vid=0x04b8,.usb_pid=0x118e,
    .color=true,.duplex=DUPLEX_NORMAL,.scanner=false,.usb_ipp=false,.resolutions={300,600},.nresolutions=2,
    .papers=papers,.npapers=2,.margin_left=0,.margin_right=0,.margin_top=0,.margin_bottom=0,
    .job_begin=job_begin,.page_begin=page_begin,.page_line=page_line,
    .page_end=page_end,.job_end=job_end,.test_page=test_page,
};

const printer_driver_t hp_m126a_urf_driver = {
    .id="hp-m126a-urf", .make_model="HP LaserJet Pro MFP M126a (URF IPP-USB)",
    .usb_mfg="HP", .usb_mdl="HP LaserJet Pro MFP M126a", .usb_vid=0x03f0,.usb_pid=0x222a,
    .color=false,.scanner=false,.usb_ipp=false,.resolutions={300,600},.nresolutions=2,
    .papers=papers,.npapers=2,.margin_left=0,.margin_right=0,.margin_top=0,.margin_bottom=0,
    .job_begin=job_begin,.page_begin=page_begin,.page_line=page_line,
    .page_end=page_end,.job_end=job_end,.test_page=test_page,
};

// HP LaserJet Pro M15w exposes only class7/1/4 IPP-USB interfaces (no usblp).
// Use the buffered URF request builder over the usb_ipp HTTP transport.
// URF is the profile's native IPP-USB document format and is decoded by the
// formal AirPrint IPP-USB simulator, so it also gives verifiable page capture.
const printer_driver_t hp_m15w_driver = {
    .id="hp-m15w", .make_model="HP LaserJet Pro M15w (URF IPP-USB)",
    .usb_mfg="HP", .usb_mdl="HP LaserJet M15w",
    .usb_vid=0x03f0,.usb_pid=0x8f2a,
    .color=false,.scanner=false,.usb_ipp=true,
    .resolutions={300,600},.nresolutions=2,
    .papers=papers,.npapers=2,
    .margin_left=0,.margin_right=0,.margin_top=0,.margin_bottom=0,
    .job_begin=job_begin,.page_begin=page_begin,.page_line=page_line,
    .page_end=page_end,.job_end=job_end,.test_page=test_page,
};
