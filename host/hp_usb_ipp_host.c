// Exercise the real HTTP spool and PWG encoder together over a synthetic USB pair.
#include "printer_driver.h"
#include "../src/remote_print.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define USB_IPP_HOST_TEST
#define ESP_OK 0
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) do { (void)(tag); if (0) printf(__VA_ARGS__); } while (0)
#define heap_caps_malloc(n, flags) malloc(n)
#define heap_caps_free free
typedef int esp_err_t;
typedef struct { unsigned vid, pid; bool ipp_usb, ipp_usb_vendor; } usb_printer_info_t;
static bool held;
static unsigned ms, wake_delay_ms = 3000;
static uint8_t packet[12*1024*1024];
static size_t sent, left;
static const char *reply;
static int64_t esp_timer_get_time(void) { return (int64_t)ms * 1000; }
static bool usb_printer_connected(void) { return true; }
static usb_printer_info_t s_sim_usb = {0x03f0, 0x1853, true, true};
static bool usb_printer_get_info(usb_printer_info_t *info)
{
    *info = s_sim_usb;
    return true;
}
static int usb_printer_job_begin_wait(void *stop, void *ctx)
{
    assert(!stop && !ctx);
    if (held) return -1;
    held = true;
    return 0;
}
static void usb_printer_job_end(bool reset) { assert(held && !reset); held = false; }
static bool usb_printer_job_ready(void) { return held; }
static bool usb_printer_job_active(void) { return held; }
static int usb_printer_port_status(uint8_t *st) { *st = 0; return -1; }
static void usb_printer_cancel(void) { assert(held); }
static int usb_printer_flush(void) { return held ? 0 : -1; }
static int usb_printer_write(const uint8_t *data, size_t len)
{
    assert(held && len <= sizeof packet - sent);
    memcpy(packet + sent, data, len);
    sent += len;
    return 0;
}
static int usb_printer_read(uint8_t *data, size_t cap, uint32_t wait)
{
    assert(held && sent && cap);
    if (ms < wake_delay_ms || !left) { ms += wait; return 0; }
    *data = (uint8_t)*reply++;
    --left;
    return 1;
}
#include "../src/usb_ipp.c"

extern const printer_driver_t hp_deskjet_2700_driver, generic_ipp_usb_driver, hp_m15w_driver;
static int write_cb(void *ctx, const uint8_t *buf, size_t n) { (void)ctx; return usb_ipp_write(buf,n); }
static int sync_cb(void *ctx, const char *what)
{
    (void)ctx;
    assert(!what || !strcmp(what, "IPP") || !strcmp(what, "UNIRAST"));
    return usb_ipp_sync();
}
static int read_cb(void *ctx, uint8_t *buf, size_t cap, uint32_t wait) { (void)ctx; return usb_ipp_read(buf, cap, wait); }
static unsigned be32(const uint8_t *b) { return b[0]*16777216u + b[1]*65536u + b[2]*256u + b[3]; }
static const uint8_t *find_bytes_in(const uint8_t *buf, size_t len, const char *s)
{
    size_t slen = strlen(s);
    for (size_t i = 0; i + slen <= len; i++)
        if (!memcmp(buf + i, s, slen)) return buf + i;
    return NULL;
}

static const uint8_t *find_bytes(const char *s)
{
    return find_bytes_in(packet, sent, s);
}

static void verify_chunked_wire(const uint8_t *wire, size_t wire_len,
                                uint8_t *body_head, size_t body_head_cap,
                                size_t *out_head_len, size_t *out_body_total)
{
    const char *h = (const char *)wire;
    const char *end = strstr(h, "\r\n\r\n");
    assert(end && (size_t)(end + 4 - h) < wire_len);
    size_t hlen = (size_t)(end + 4 - h);
    assert(strstr(h, "POST /ipp/print HTTP/1.1") == h);
    const char *te = strstr(h, "Transfer-Encoding: chunked\r\n");
    assert(te && te < end);
    const char *cl = strstr(h, "Content-Length:");
    assert(!cl || cl > end);

    size_t pos = hlen, total = 0, copied = 0;
    bool done = false;
    while (pos < wire_len) {
        size_t csz = 0, chlen = 0;
        assert(parse_chunk_head((const char *)wire + pos, wire_len - pos, &csz, &chlen));
        pos += chlen;
        if (csz == 0) {
            assert(pos + 2 == wire_len && wire[pos] == '\r' && wire[pos + 1] == '\n');
            pos += 2;
            done = true;
            break;
        }
        assert(csz + 2 <= wire_len - pos);
        if (copied < body_head_cap) {
            size_t take = body_head_cap - copied;
            if (take > csz) take = csz;
            memcpy(body_head + copied, wire + pos, take);
            copied += take;
        }
        pos += csz;
        assert(wire[pos] == '\r' && wire[pos + 1] == '\n');
        pos += 2;
        total += csz;
    }
    assert(done && pos == wire_len && total > 0);
    *out_head_len = copied;
    *out_body_total = total;
}

static void test(const char *r, size_t n, int dpi, bool ok)
{
    const printer_driver_t *d = &hp_deskjet_2700_driver;
    printer_io_t io = {.write=write_cb, .sync=sync_cb};
    sent = ms = 0;
    left = n;
    reply = r;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(usb_ipp_open(0x03f0,0x1853,0,0,false) < 0 && held);
    assert((d->test_page(d, &io, dpi, NULL) == 0) == ok);
    assert(ms >= 3000 && !left);
    const char *h = (const char *)packet;
    const char *end = strstr(h, "\r\n\r\n");
    const char *cl = strstr(h, "Content-Length: ");
    assert(end && cl && !strstr(h, "Transfer-Encoding") && strstr(h,"POST /ipp/print HTTP/1.1"));
    assert((size_t)atoi(cl+16) == sent - (size_t)(end+4-h));
    assert(!memcmp(end+4, "\2\0\0\2\0\0\0\1",8) && find_bytes("image/pwg-raster"));
    const uint8_t *page = find_bytes("RaS2PwgRaster");
    assert(page && page+4+1796 < packet+sent && be32(page+4+276) == (unsigned)dpi);
    assert(be32(page+4+388) == 24 && be32(page+4+400) == 19);
    usb_ipp_close();
    assert(!held);
}

#define FIXED "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\n"
#define RUN(r,dpi,ok) test(r,sizeof(r)-1,dpi,ok)
static bool stop_requested(void *ctx) { return *(bool *)ctx; }

static void test_remote(void)
{
    const printer_driver_t *d = &hp_deskjet_2700_driver;
    assert(!strcmp(rp_route(d,0x03f0,0x1853,true),"mono"));
    assert(!rp_route(d,0x03f0,0x1853,false));
    assert(!rp_route(d,0x03f0,0x1854,true));
    assert(!rp_route(NULL,0x03f0,0x1853,true));
    assert(!strcmp(rp_route(NULL,0x03f0,0x1853,false),"cups"));
    bool stop = false;
    printer_io_t io = {.write=write_cb,.ctx=&stop};
    uint8_t *bits = calloc(RP_MAX_PAGES,RP_PAGE), row[RP_WIDTH];
    assert(bits);
    for(size_t page=0;page<RP_MAX_PAGES;page++)memset(bits+page*RP_PAGE+310*900,0xff,310*40);
    sent = ms = 0;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(!rp_render(d,&io,bits,RP_MAX_PAGES*RP_PAGE,row,stop_requested));
    assert(!sent); // only commit a fully rendered job
    reply=FIXED "\2\0\0\0\0\0\0\1\3";
    left=sizeof(FIXED)-1+9;
    assert(!usb_ipp_sync() && sent && !left);
    const uint8_t *page=find_bytes("RaS2PwgRaster");
    assert(page && be32(page+4+276)==300 && be32(page+4+388)==8);
    unsigned pages=0;
    for(size_t i=0;i+9<sent;i++)if(!memcmp(packet+i,"PwgRaster",9))pages++;
    assert(pages==RP_MAX_PAGES);
    usb_ipp_close();
    stop=true;
    sent=0;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(rp_render(d,&io,bits,RP_PAGE,row,stop_requested)<0 && !sent);
    usb_ipp_close();
    free(bits);

    // DeskJet 2700 advertises {150, 300} dpi: 300 dpi OPR1 succeeds, 600 dpi OPR1 is rejected.
    assert(!rp_has_600(d));
    size_t runs300 = (RP_PAGE + 127) / 128;
    uint8_t *opr300 = malloc(RP600_HDR_BYTES + runs300 * 2), *row600 = malloc(RP600_WIDTH);
    assert(opr300 && row600);
    memcpy(opr300, "OPR1", 4);
    opr300[4] = RP_WIDTH & 255; opr300[5] = (RP_WIDTH >> 8) & 255; opr300[6] = 0; opr300[7] = 0;
    opr300[8] = RP_HEIGHT & 255; opr300[9] = (RP_HEIGHT >> 8) & 255; opr300[10] = 0; opr300[11] = 0;
    opr300[12] = 300 & 255; opr300[13] = (300 >> 8) & 255; opr300[14] = 1; opr300[15] = 0;
    size_t p300 = RP600_HDR_BYTES, rem300 = RP_PAGE;
    while (rem300 > 0) {
        size_t r = rem300 > 128 ? 128 : rem300;
        opr300[p300++] = (uint8_t)(257 - r);
        opr300[p300++] = 0;
        rem300 -= r;
    }
    stop = false; sent = ms = 0;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(!rp_render_mono600(d, &io, opr300, p300, row600, stop_requested));
    reply = FIXED "\2\0\0\0\0\0\0\1\3";
    left = sizeof(FIXED) - 1 + 9;
    assert(!usb_ipp_sync() && sent && !left);
    usb_ipp_close();

    uint8_t opr600_hdr[18] = {'O','P','R','1', RP600_WIDTH&255,(RP600_WIDTH>>8)&255,0,0,
                              RP600_HEIGHT&255,(RP600_HEIGHT>>8)&255,0,0, 600&255,(600>>8)&255, 1,0, 0,0};
    sent = 0;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(rp_render_mono600(d, &io, opr600_hdr, sizeof opr600_hdr, row600, stop_requested) < 0 && !sent);
    usb_ipp_close();
    free(opr300);
    free(row600);

    // 24-bit sRGB Color URF remote job on DeskJet 2700 -> spools 24-bit sRGB PWG Raster.
    assert(rp_color_supported(d));
    uint8_t curf[512];
    size_t curf_len = 0;
    memcpy(curf, "UNIRAST\0\0\0\0\1", 12); curf_len = 12;
    uint8_t ph[32] = {0};
    ph[0] = 24; ph[1] = 1; ph[3] = 4;
    ph[14] = (RP_WIDTH >> 8) & 255;  ph[15] = RP_WIDTH & 255;
    ph[18] = (RP_HEIGHT >> 8) & 255; ph[19] = RP_HEIGHT & 255;
    ph[22] = (300 >> 8) & 255;       ph[23] = 300 & 255;
    memcpy(curf + curf_len, ph, 32); curf_len += 32;
    curf[curf_len++] = 15;
    curf[curf_len++] = 63; curf[curf_len++] = 0xd0; curf[curf_len++] = 0x40; curf[curf_len++] = 0x20;
    curf[curf_len++] = 128;
    for (int rem_y = RP_HEIGHT - 16; rem_y > 0; ) {
        int run = rem_y > 256 ? 256 : rem_y;
        curf[curf_len++] = (uint8_t)(run - 1);
        curf[curf_len++] = 128;
        rem_y -= run;
    }
    stop = false; sent = ms = 0;
    assert(!usb_ipp_open(0x03f0, 0x1853, 0, 0, false));
    assert(!rp_render_raster_mem(d, &io, curf, curf_len, "color", stop_requested));
    assert(!sent); // deferred commit until usb_ipp_sync()
    reply = FIXED "\2\0\0\0\0\0\0\1\3";
    left = sizeof(FIXED) - 1 + 9;
    assert(!usb_ipp_sync() && sent && !left);
    const uint8_t *cpage = find_bytes("RaS2PwgRaster");
    assert(cpage && cpage + 4 + 1796 < packet + sent);
    assert(be32(cpage + 4 + 276) == 300 && be32(cpage + 4 + 388) == 24 && be32(cpage + 4 + 400) == 19);
    usb_ipp_close();

    // Truncated or cancelled color URF must fail and send 0 bytes.
    sent = 0;
    assert(!usb_ipp_open(0x03f0, 0x1853, 0, 0, false));
    assert(rp_render_raster_mem(d, &io, curf, curf_len - 4, "color", stop_requested) < 0 && !sent);
    usb_ipp_close();
    stop = true; sent = 0;
    assert(!usb_ipp_open(0x03f0, 0x1853, 0, 0, false));
    assert(rp_render_raster_mem(d, &io, curf, curf_len, "color", stop_requested) < 0 && !sent);
    usb_ipp_close();
}

static void test_m30a_standard_ipp_usb(void)
{
    // HP LaserJet MFP M30a (03f0:bf2a) over standard 7/1/4 IPP-over-USB:
    // verifies 3-second pre-first-byte wake patience across both Get-Printer-Attributes
    // and Print-Job exchanges in one usb_ipp session.
    static const uint8_t caps_reply[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 79\r\n\r\n"
        "\x02\x00\x00\x00\x00\x00\x00\x01\x04"
        "\x49\x00\x19" "document-format-supported" "\x00\x09" "image/urf"
        "\x44\x00\x0d" "urf-supported" "\x00\x02" "W8"
        "\x44\x00\x00\x00\x05" "RS300"
        "\x03";
    static const char print_ok[] = FIXED "\2\0\0\0\0\0\0\1\3";
    s_sim_usb = (usb_printer_info_t){0x03f0, 0xbf2a, true, false};
    assert(usb_ipp_open(0x03f0, 0xbf2a, 0, 0, false) < 0 && !held); // must require standard 7/1/4
    assert(!usb_ipp_open(0x03f0, 0xbf2a, 0, 0, true) && held);
    sent = ms = 0;
    reply = (const char *)caps_reply;
    left = sizeof(caps_reply) - 1;
    printer_io_t io = {.write = write_cb, .sync = sync_cb, .read = read_cb};
    const printer_driver_t *d = &generic_ipp_usb_driver;
    void *job = d->job_begin(d, &io, 600, 0);
    assert(job && ms >= 3000 && !left);
    sent = ms = 0; // simulate a second 3-second laser wake/processing pause on Print-Job
    reply = print_ok;
    left = sizeof(print_ok) - 1;
    uint8_t row[16 * 3];
    memset(row, 128, sizeof row);
    assert(!d->page_begin(job, 16, 4, 3));
    for (int y = 0; y < 4; y++) assert(!d->page_line(job, y, row));
    assert(!d->page_end(job));
    assert(!d->job_end(job) && ms >= 3000 && !left);
    const uint8_t *urf = find_bytes("UNIRAST");
    assert(urf && urf + 44 <= packet + sent && urf[12] == 8 && urf[13] == 0 && be32(urf + 32) == 300);
    usb_ipp_close();
    assert(!held);
    s_sim_usb = (usb_printer_info_t){0x03f0, 0x1853, true, true};
}

static void test_large_color_photo_streaming(void)
{
    // Reproduces the 300 dpi A4 color photo (2478 x 3506) that previously hit
    // the 4 MiB spool limit at line 1515/3506 (~4.19 MB). Fill 1300 rows with
    // high-entropy RGB pixels so PackBits PWG output exceeds 8 MiB and streams
    // via Transfer-Encoding: chunked with 0 spool blocks retained after spill.
    const printer_driver_t *d = &hp_deskjet_2700_driver;
    printer_io_t io = {.write = write_cb, .sync = sync_cb};
    const int w = 2478, h = 3506;
    uint8_t *row = malloc((size_t)w * 3u);
    assert(row);

    static const char chunked_ok[] =
        "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
        "4\r\n\2\0\0\0\r\n5\r\n\0\0\0\1\3\r\n0\r\n\r\n";
    sent = ms = 0;
    reply = chunked_ok;
    left = sizeof(chunked_ok) - 1;
    assert(!usb_ipp_open(0x03f0, 0x1853, 0, 0, false));
    void *job = d->job_begin(d, &io, 300, 0);
    assert(job && !usb_ipp_wrote());
    assert(!d->page_begin(job, w, h, 3));
    uint32_t rng = 0x12345678u;
    bool saw_spill = false;
    for (int y = 0; y < h; y++) {
        if (y < 1300) {
            for (int x = 0; x < w * 3; x++) {
                rng = rng * 1664525u + 1013904223u;
                row[x] = (uint8_t)(rng >> 24);
            }
            assert(!d->page_line(job, y, row));
        } else {
            assert(!d->page_line(job, y, NULL));
        }
        if (usb_ipp_wrote()) {
            saw_spill = true;
            assert(s.nblocks == 0 && s.streaming);
        }
    }
    assert(saw_spill && sent > 8u * 1024u * 1024u);
    assert(!d->page_end(job));
    assert(!d->job_end(job));
    assert(ms >= 3000 && !left && s.nblocks == 0 && !s.streaming);

    uint8_t head_buf[4096];
    size_t head_len = 0, body_total = 0;
    verify_chunked_wire(packet, sent, head_buf, sizeof(head_buf), &head_len, &body_total);
    assert(body_total > 8u * 1024u * 1024u);
    assert(!memcmp(head_buf, "\2\0\0\2\0\0\0\1", 8));
    assert(find_bytes_in(head_buf, head_len, "image/pwg-raster"));
    const uint8_t *page = find_bytes_in(head_buf, head_len, "RaS2PwgRaster");
    assert(page && page + 4 + 1796 <= head_buf + head_len);
    assert(be32(page + 4 + 276) == 300 && be32(page + 4 + 388) == 24 && be32(page + 4 + 400) == 19);
    usb_ipp_close();
    assert(!held && !usb_ipp_wrote());

    // Streamed DeskJet job must still fail when the printer returns an IPP error.
    static const char ipp_err[] = FIXED "\2\0\4\0\0\0\0\1\3";
    sent = ms = 0;
    reply = ipp_err;
    left = sizeof(ipp_err) - 1;
    assert(!usb_ipp_open(0x03f0, 0x1853, 0, 0, false));
    job = d->job_begin(d, &io, 300, 0);
    assert(job && !d->page_begin(job, w, 120, 3));
    for (int y = 0; y < 120; y++) {
        for (int x = 0; x < w * 3; x++) {
            rng = rng * 1664525u + 1013904223u;
            row[x] = (uint8_t)(rng >> 24);
        }
        assert(!d->page_line(job, y, row));
    }
    assert(usb_ipp_wrote() && !d->page_end(job));
    assert(d->job_end(job) < 0 && !left);
    usb_ipp_close();
    free(row);
}

static void test_standard_ipp_usb_streaming(void)
{
    // Two-phase standard 7/1/4 session: small spooled Get-Printer-Attributes
    // followed by a >5 MiB streamed chunked color Print-Job.
    static const uint8_t caps_reply[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 83\r\n\r\n"
        "\x02\x00\x00\x00\x00\x00\x00\x01\x04"
        "\x49\x00\x19" "document-format-supported" "\x00\x09" "image/urf"
        "\x44\x00\x0d" "urf-supported" "\x00\x06" "SRGB24"
        "\x44\x00\x00\x00\x05" "RS300"
        "\x03";
    static const char print_ok[] = FIXED "\2\0\0\0\0\0\0\1\3";
    s_sim_usb = (usb_printer_info_t){0x03f0, 0xbf2a, true, false};
    assert(!usb_ipp_open(0x03f0, 0xbf2a, 0, 0, true) && held);
    sent = ms = 0;
    reply = (const char *)caps_reply;
    left = sizeof(caps_reply) - 1;
    printer_io_t io = {.write = write_cb, .sync = sync_cb, .read = read_cb};
    const printer_driver_t *d = &generic_ipp_usb_driver;
    void *job = d->job_begin(d, &io, 300, 0);
    assert(job && ms >= 3000 && !left);
    // Reset wire capture buffer for Exchange 2 (Print-Job).
    sent = ms = 0;
    reply = print_ok;
    left = sizeof(print_ok) - 1;
    const int w = 2480, h = 750;
    uint8_t *row = malloc((size_t)w * 3u);
    assert(row);
    uint32_t rng = 0x87654321u;
    assert(!d->page_begin(job, w, h, 3));
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w * 3; x++) {
            rng = rng * 1664525u + 1013904223u;
            row[x] = (uint8_t)(rng >> 24);
        }
        assert(!d->page_line(job, y, row));
    }
    assert(s.streaming && s.nblocks == 0 && sent > 5u * 1024u * 1024u);
    assert(!d->page_end(job));
    assert(!d->job_end(job) && ms >= 3000 && !left);
    uint8_t head_buf[2048];
    size_t head_len = 0, body_total = 0;
    verify_chunked_wire(packet, sent, head_buf, sizeof(head_buf), &head_len, &body_total);
    assert(body_total > 5u * 1024u * 1024u);
    const uint8_t *urf = find_bytes_in(head_buf, head_len, "UNIRAST");
    assert(urf && urf + 44 <= head_buf + head_len && urf[12] == 24 && urf[13] == 1 && be32(urf + 32) == 300);
    free(row);
    usb_ipp_close();
    assert(!held);
    s_sim_usb = (usb_printer_info_t){0x03f0, 0x1853, true, true};
}

static void test_stream_abort_clean_close(void)
{
    // Abort a streamed chunked request mid-stream without 0\r\n\r\n or sync():
    // usb_ipp_close() must terminate the HTTP chunk framing and drain the
    // printer's reply so the next job starts on a clean HTTP boundary.
    static const char hdr[] =
        "POST /ipp/print HTTP/1.1\r\nHost: localhost\r\n"
        "Content-Type: application/ipp\r\nTransfer-Encoding: chunked\r\n"
        "Connection: close\r\n\r\n";
    static const char abort_reply[] = FIXED "\2\0\4\0\0\0\0\1\3";
    uint8_t chunk[4096];
    memset(chunk, 0x5a, sizeof(chunk));

    sent = ms = 0;
    assert(!usb_ipp_open(0x03f0, 0x1853, 0, 0, false));
    assert(!usb_ipp_write((const uint8_t *)hdr, sizeof(hdr) - 1));
    for (int i = 0; i < 160; i++) {
        assert(!usb_ipp_write((const uint8_t *)"1000\r\n", 6));
        assert(!usb_ipp_write(chunk, sizeof(chunk)));
        assert(!usb_ipp_write((const uint8_t *)"\r\n", 2));
    }
    assert(s.streaming && s.nblocks == 0 && usb_ipp_wrote() && sent > USB_IPP_SPOOL_MAX);
    reply = abort_reply;
    left = sizeof(abort_reply) - 1;
    usb_ipp_close();
    assert(!held && !left);
    assert(sent >= 5 && !memcmp(packet + sent - 5, "0\r\n\r\n", 5));

    // Next job must succeed cleanly after the drained abort.
    RUN(FIXED "\2\0\0\0\0\0\0\1\3", 150, true);
}

static void test_m15w_streaming_usb_ipp(void)
{
    // HP LaserJet Pro M15w (03f0:8f2a) over standard 7/1/4 usb_ipp:
    // 1. Small 3-page remote mono print stays in the 512 KiB reversible spool (!sent before sync).
    // 2. Large >1.5 MiB multi-page 600 dpi job spills cleanly into live chunked USB streaming.
    const printer_driver_t *d = &hp_m15w_driver;
    static const char print_ok[] = FIXED "\2\0\0\0\0\0\0\1\3";
    s_sim_usb = (usb_printer_info_t){0x03f0, 0x8f2a, true, false};

    bool stop = false;
    printer_io_t io_nosync = {.write = write_cb, .ctx = &stop};
    uint8_t *bits = calloc(RP_MAX_PAGES, RP_PAGE), row[RP_WIDTH];
    assert(bits);
    for (size_t pg = 0; pg < RP_MAX_PAGES; pg++)
        memset(bits + pg * RP_PAGE + 310 * 800, 0xff, 310 * 16);
    sent = ms = 0;
    assert(!usb_ipp_open(0x03f0, 0x8f2a, 0, 0, true));
    assert(!rp_render(d, &io_nosync, bits, RP_MAX_PAGES * RP_PAGE, row, stop_requested));
    assert(!sent && !usb_ipp_wrote());
    reply = print_ok;
    left = sizeof(print_ok) - 1;
    assert(!usb_ipp_sync() && sent && !left && ms >= 3000);
    assert(find_bytes("Content-Length: ") && find_bytes("UNIRAST"));
    usb_ipp_close();
    free(bits);

    // Multi-page >1.5 MiB 600 dpi noisy mono stream -> spills past 512 KiB spool.
    printer_io_t io = {.write = write_cb, .sync = sync_cb};
    const int w = 4960, h = 200;
    uint8_t *row600 = malloc((size_t)w);
    assert(row600);
    sent = ms = 0;
    reply = print_ok;
    left = sizeof(print_ok) - 1;
    assert(!usb_ipp_open(0x03f0, 0x8f2a, 0, 0, true));
    void *job = d->job_begin(d, &io, 600, 0);
    assert(job);
    uint32_t rng = 0xdeadbeefu;
    for (int pg = 0; pg < 2; pg++) {
        assert(!d->page_begin(job, w, h, 1));
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                rng = rng * 1664525u + 1013904223u;
                row600[x] = (uint8_t)(rng >> 24);
            }
            assert(!d->page_line(job, y, row600));
        }
        assert(!d->page_end(job));
    }
    assert(s.streaming && s.nblocks == 0 && usb_ipp_wrote() && sent > 1500u * 1024u);
    assert(!d->job_end(job) && !left && !s.streaming && ms >= 3000);
    uint8_t head_buf[2048];
    size_t head_len = 0, body_total = 0;
    verify_chunked_wire(packet, sent, head_buf, sizeof(head_buf), &head_len, &body_total);
    assert(body_total > 1500u * 1024u);
    const uint8_t *urf = find_bytes_in(head_buf, head_len, "UNIRAST");
    assert(urf && urf + 44 <= head_buf + head_len);
    assert(be32(urf + 8) == 0 && urf[12] == 8 && urf[13] == 0 && be32(urf + 32) == 600);
    free(row600);
    usb_ipp_close();
    assert(!held);

    // Non-HP IPP-over-USB printer (e.g. Epson) waking for 12 s before first reply byte.
    s_sim_usb = (usb_printer_info_t){0x04b8, 0x1142, true, false};
    wake_delay_ms = 12000;
    sent = ms = 0;
    reply = print_ok;
    left = sizeof(print_ok) - 1;
    assert(!usb_ipp_open(0x04b8, 0x1142, 0, 0, true));
    assert(!d->test_page(d, &io, 300, NULL) && ms >= 12000 && !left);
    usb_ipp_close();
    wake_delay_ms = 3000;
    s_sim_usb = (usb_printer_info_t){0x03f0, 0x1853, true, true};
}

int main(void)
{
    test_remote();
    test_m30a_standard_ipp_usb();
    test_large_color_photo_streaming();
    test_standard_ipp_usb_streaming();
    test_stream_abort_clean_close();
    test_m15w_streaming_usb_ipp();
    RUN(FIXED "\2\0\0\0\0\0\0\1\3",300,true);
    RUN("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
        "4\r\n\2\0\0\0\r\n5\r\n\0\0\0\1\3\r\n0\r\n\r\n",150,true);
    RUN(FIXED "\2\0\4\0\0\0\0\1\3",150,false);
    RUN(FIXED "\2\0\0\0\0\0\0\2\3",150,false);
    RUN(FIXED "\2\0\0\0\0\0\0\1",150,false);
    // Non-chunked requests remain bounded by USB_IPP_SPOOL_MAX (512 KiB) and
    // must fail without sending any USB bytes.
    sent = 0;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(!usb_ipp_write(packet,USB_IPP_SPOOL_MAX));
    assert(usb_ipp_write(packet,1) < 0 && !sent && !usb_ipp_wrote());
    usb_ipp_close();
    puts("DeskJet 2722 + LaserJet M30a USB IPP replay + streaming OK");
}
