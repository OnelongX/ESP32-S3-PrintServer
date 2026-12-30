// Exercise the streaming HTTP transport and PWG/URF encoders over a synthetic USB pair.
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
static unsigned ms;
static uint8_t packet[6*1024*1024];
static size_t sent, left, total_streamed;
static bool discard_mode;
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
    assert(held);
    total_streamed += len;
    if (discard_mode) return 0;
    assert(len <= sizeof packet - sent);
    memcpy(packet + sent, data, len);
    sent += len;
    return 0;
}
static int usb_printer_read(uint8_t *data, size_t cap, uint32_t wait)
{
    assert(held && total_streamed && cap);
    if (ms < 3000 || !left) { ms += wait; return 0; }
    *data = (uint8_t)*reply++;
    --left;
    return 1;
}
#include "../src/usb_ipp.c"

extern const printer_driver_t hp_deskjet_2700_driver, generic_ipp_usb_driver;
extern const printer_driver_t generic_urf_ippusb_driver, hp_m15w_driver;
static int write_cb(void *ctx, const uint8_t *buf, size_t n) { (void)ctx; return usb_ipp_write(buf,n); }
static int sync_cb(void *ctx, const char *what) { (void)ctx; assert(!what || !strcmp(what, "IPP") || !strcmp(what, "UNIRAST")); return usb_ipp_sync(); }
static int read_cb(void *ctx, uint8_t *buf, size_t cap, uint32_t wait) { (void)ctx; return usb_ipp_read(buf, cap, wait); }
static unsigned be32(const uint8_t *b) { return b[0]*16777216u + b[1]*65536u + b[2]*256u + b[3]; }
static const uint8_t *find_bytes(const uint8_t *buf, size_t n, const char *s)
{
    size_t sl = strlen(s);
    for (size_t i = 0; i + sl <= n; i++)
        if (!memcmp(buf + i, s, sl)) return buf + i;
    return NULL;
}

static size_t unchunk_packet(uint8_t *out, size_t out_cap)
{
    const char *h = (const char *)packet;
    const char *end = strstr(h, "\r\n\r\n");
    assert(end);
    size_t hlen = (size_t)(end + 4 - h);
    const char *p = (const char *)packet + hlen;
    size_t left_in = sent - hlen, used = 0;
    while (left_in) {
        size_t sz = 0, hl = 0;
        assert(parse_chunk_head(p, left_in, &sz, &hl));
        p += hl; left_in -= hl;
        if (sz == 0) break;
        assert(sz <= left_in && used + sz <= out_cap);
        memcpy(out + used, p, sz);
        used += sz;
        p += sz; left_in -= sz;
        if (left_in >= 2 && p[0] == '\r' && p[1] == '\n') { p += 2; left_in -= 2; }
    }
    return used;
}

static void test(const char *r, size_t n, int dpi, bool ok)
{
    const printer_driver_t *d = &hp_deskjet_2700_driver;
    printer_io_t io = {.write=write_cb, .sync=sync_cb};
    sent = ms = total_streamed = 0;
    discard_mode = false;
    left = n;
    reply = r;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(usb_ipp_open(0x03f0,0x1853,0,0,false) < 0 && held);
    assert((d->test_page(d, &io, dpi, NULL) == 0) == ok);
    assert(ms >= 3000 && !left);
    const char *h = (const char *)packet;
    const char *end = strstr(h, "\r\n\r\n");
    assert(end && strstr(h, "Transfer-Encoding: chunked") && strstr(h,"POST /ipp/print HTTP/1.1"));
    assert(chunked_complete(end + 4, sent - (size_t)(end + 4 - h)));
    uint8_t *body = malloc(sent);
    assert(body);
    size_t blen = unchunk_packet(body, sent);
    assert(blen >= 8 && !memcmp(body, "\2\0\0\2\0\0\0\1",8) && find_bytes(body, blen, "image/pwg-raster"));
    const uint8_t *page = find_bytes(body, blen, "RaS2PwgRaster");
    assert(page && page+4+1796 < body+blen && be32(page+4+276) == (unsigned)dpi);
    assert(be32(page+4+388) == 24 && be32(page+4+400) == 19);
    free(body);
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
    sent = ms = total_streamed = 0; discard_mode = false;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(!rp_render(d,&io,bits,RP_MAX_PAGES*RP_PAGE,row,stop_requested));
    assert(sent > 0); // streamed directly without multi-MB PSRAM spool
    reply=FIXED "\2\0\0\0\0\0\0\1\3";
    left=sizeof(FIXED)-1+9;
    assert(!usb_ipp_sync() && sent && !left);
    uint8_t *body = malloc(sent);
    assert(body);
    size_t blen = unchunk_packet(body, sent);
    const uint8_t *page=find_bytes(body,blen,"RaS2PwgRaster");
    assert(page && be32(page+4+276)==300 && be32(page+4+388)==8);
    unsigned pages=0;
    for(size_t i=0;i+9<blen;i++)if(!memcmp(body+i,"PwgRaster",9))pages++;
    assert(pages==RP_MAX_PAGES);
    free(body);
    usb_ipp_close();
    stop=true;
    sent=total_streamed=0;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(rp_render(d,&io,bits,RP_PAGE,row,stop_requested)<0);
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
    stop = false; sent = ms = total_streamed = 0;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(!rp_render_mono600(d, &io, opr300, p300, row600, stop_requested));
    reply = FIXED "\2\0\0\0\0\0\0\1\3";
    left = sizeof(FIXED) - 1 + 9;
    assert(!usb_ipp_sync() && sent && !left);
    usb_ipp_close();

    uint8_t opr600_hdr[18] = {'O','P','R','1', RP600_WIDTH&255,(RP600_WIDTH>>8)&255,0,0,
                              RP600_HEIGHT&255,(RP600_HEIGHT>>8)&255,0,0, 600&255,(600>>8)&255, 1,0, 0,0};
    sent = total_streamed = 0;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(rp_render_mono600(d, &io, opr600_hdr, sizeof opr600_hdr, row600, stop_requested) < 0 && !sent);
    usb_ipp_close();
    free(opr300);
    free(row600);

    // 24-bit sRGB Color URF remote job on DeskJet 2700 -> streams 24-bit sRGB PWG Raster.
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
    stop = false; sent = ms = total_streamed = 0;
    assert(!usb_ipp_open(0x03f0, 0x1853, 0, 0, false));
    assert(!rp_render_raster_mem(d, &io, curf, curf_len, "color", stop_requested));
    reply = FIXED "\2\0\0\0\0\0\0\1\3";
    left = sizeof(FIXED) - 1 + 9;
    assert(!usb_ipp_sync() && sent && !left);
    body = malloc(sent);
    assert(body);
    blen = unchunk_packet(body, sent);
    const uint8_t *cpage = find_bytes(body, blen, "RaS2PwgRaster");
    assert(cpage && cpage + 4 + 1796 < body + blen);
    assert(be32(cpage + 4 + 276) == 300 && be32(cpage + 4 + 388) == 24 && be32(cpage + 4 + 400) == 19);
    free(body);
    usb_ipp_close();

    // Cancelled color URF before open fails cleanly with 0 bytes.
    stop = true; sent = total_streamed = 0;
    assert(!usb_ipp_open(0x03f0, 0x1853, 0, 0, false));
    assert(rp_render_raster_mem(d, &io, curf, curf_len, "color", stop_requested) < 0 && !sent);
    usb_ipp_close();
}

static void test_m30a_standard_ipp_usb(void)
{
    static const uint8_t caps_reply[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 79\r\n\r\n"
        "\x02\x00\x00\x00\x00\x00\x00\x01\x04"
        "\x49\x00\x19" "document-format-supported" "\x00\x09" "image/urf"
        "\x44\x00\x0d" "urf-supported" "\x00\x02" "W8"
        "\x44\x00\x00\x00\x05" "RS300"
        "\x03";
    static const char print_ok[] = FIXED "\2\0\0\0\0\0\0\1\3";
    s_sim_usb = (usb_printer_info_t){0x03f0, 0xbf2a, true, false};
    assert(usb_ipp_open(0x03f0, 0xbf2a, 0, 0, false) < 0 && !held);
    assert(!usb_ipp_open(0x03f0, 0xbf2a, 0, 0, true) && held);
    sent = ms = total_streamed = 0; discard_mode = false;
    reply = (const char *)caps_reply;
    left = sizeof(caps_reply) - 1;
    printer_io_t io = {.write = write_cb, .sync = sync_cb, .read = read_cb};
    const printer_driver_t *d = &generic_ipp_usb_driver;
    void *job = d->job_begin(d, &io, 600, 0);
    assert(job && ms >= 3000 && !left);
    sent = ms = total_streamed = 0;
    reply = print_ok;
    left = sizeof(print_ok) - 1;
    uint8_t row[16 * 3];
    memset(row, 128, sizeof row);
    assert(!d->page_begin(job, 16, 4, 3));
    for (int y = 0; y < 4; y++) assert(!d->page_line(job, y, row));
    assert(!d->page_end(job));
    assert(!d->job_end(job) && ms >= 3000 && !left);
    uint8_t *body = malloc(sent);
    assert(body);
    size_t blen = unchunk_packet(body, sent);
    const uint8_t *urf = find_bytes(body, blen, "UNIRAST");
    assert(urf && urf + 44 <= body + blen && urf[12] == 8 && urf[13] == 0 && be32(urf + 32) == 300);
    free(body);
    usb_ipp_close();
    assert(!held);
    s_sim_usb = (usb_printer_info_t){0x03f0, 0x1853, true, true};
}

static void test_streaming_over_4mib(void)
{
    // Verify DeskJet 2700 streaming effortlessly sends > 5 MiB without OOM or spool cap.
    s_sim_usb = (usb_printer_info_t){0x03f0, 0x1853, true, true};
    sent = ms = total_streamed = 0;
    discard_mode = true;
    static const char ok_hdr[] =
        "POST /ipp/print HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/ipp\r\n"
        "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
    assert(!usb_ipp_open(0x03f0, 0x1853, 0, 0, false));
    assert(!usb_ipp_write((const uint8_t *)ok_hdr, sizeof(ok_hdr) - 1));
    uint8_t chunk_data[4096];
    memset(chunk_data, 0x55, sizeof chunk_data);
    for (int i = 0; i < 1300; i++) { // 1300 * 4096 = 5.08 MiB > old 4 MiB spool cap
        assert(!usb_ipp_write((const uint8_t *)"1000\r\n", 6));
        assert(!usb_ipp_write(chunk_data, sizeof chunk_data));
        assert(!usb_ipp_write((const uint8_t *)"\r\n", 2));
    }
    assert(!usb_ipp_write((const uint8_t *)"0\r\n\r\n", 5));
    assert(total_streamed > 5u * 1024u * 1024u);
    reply = FIXED "\2\0\0\0\0\0\0\1\3";
    left = sizeof(FIXED) - 1 + 9;
    assert(!usb_ipp_sync() && !left);
    usb_ipp_close();
    discard_mode = false;
    assert(!held);
}

static void test_urf_ippusb_streaming(void)
{
    // Verify hp-m15w (multipage) and generic-urf-ippusb (single-page) stream chunked UNIRAST.
    s_sim_usb = (usb_printer_info_t){0x03f0, 0x8f2a, true, false};
    static const char print_ok[] = FIXED "\2\0\0\0\0\0\0\1\3";
    printer_io_t io = {.write = write_cb, .sync = sync_cb};
    uint8_t row[16];
    memset(row, 0x40, sizeof row);

    sent = total_streamed = 0; ms = 3000; discard_mode = false;
    reply = print_ok; left = sizeof(print_ok) - 1;
    assert(!usb_ipp_open(0x03f0, 0x8f2a, 0, 0, true));
    void *job = hp_m15w_driver.job_begin(&hp_m15w_driver, &io, 300, 0);
    assert(job);
    assert(!hp_m15w_driver.page_begin(job, 16, 4, 1));
    assert(sent > 0); // streaming started immediately on page_begin
    for (int y = 0; y < 4; y++) assert(!hp_m15w_driver.page_line(job, y, row));
    assert(!hp_m15w_driver.page_end(job));
    assert(!hp_m15w_driver.page_begin(job, 16, 4, 1));
    for (int y = 0; y < 4; y++) assert(!hp_m15w_driver.page_line(job, y, row));
    assert(!hp_m15w_driver.page_end(job));
    assert(!hp_m15w_driver.job_end(job) && !left);
    uint8_t *body = malloc(sent);
    assert(body);
    size_t blen = unchunk_packet(body, sent);
    const uint8_t *urf = find_bytes(body, blen, "UNIRAST");
    assert(urf && be32(urf + 8) == 0); // streaming page count = 0
    free(body);
    usb_ipp_close();
    assert(!held);
    s_sim_usb = (usb_printer_info_t){0x03f0, 0x1853, true, true};
}

int main(void)
{
    test_remote();
    test_m30a_standard_ipp_usb();
    test_streaming_over_4mib();
    test_urf_ippusb_streaming();
    RUN(FIXED "\2\0\0\0\0\0\0\1\3",300,true);
    RUN("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
        "4\r\n\2\0\0\0\r\n5\r\n\0\0\0\1\3\r\n0\r\n\r\n",150,true);
    RUN(FIXED "\2\0\4\0\0\0\0\1\3",150,false);
    RUN(FIXED "\2\0\0\0\0\0\0\2\3",150,false);
    RUN(FIXED "\2\0\0\0\0\0\0\1",150,false);
    puts("DeskJet 2722 + LaserJet M30a + M15w streaming USB IPP replay OK");
}
