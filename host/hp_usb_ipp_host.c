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
static unsigned ms;
static uint8_t packet[4*1024*1024];
static size_t sent, left;
static const char *reply;
static int64_t esp_timer_get_time(void) { return (int64_t)ms * 1000; }
static bool usb_printer_connected(void) { return true; }
static bool usb_printer_get_info(usb_printer_info_t *info)
{
    *info = (usb_printer_info_t){0x03f0,0x1853,true,true};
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
    if (ms < 3000 || !left) { ms += wait; return 0; }
    *data = (uint8_t)*reply++;
    --left;
    return 1;
}
#include "../src/usb_ipp.c"

extern const printer_driver_t hp_deskjet_2700_driver;
static int write_cb(void *ctx, const uint8_t *buf, size_t n) { (void)ctx; return usb_ipp_write(buf,n); }
static int sync_cb(void *ctx, const char *what) { (void)ctx; assert(!what); return usb_ipp_sync(); }
static unsigned be32(const uint8_t *b) { return b[0]*16777216u + b[1]*65536u + b[2]*256u + b[3]; }
static const uint8_t *find_bytes(const char *s)
{
    for (size_t i = 0; i + strlen(s) <= sent; i++)
        if (!memcmp(packet + i, s, strlen(s))) return packet + i;
    return NULL;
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
}

int main(void)
{
    test_remote();
    RUN(FIXED "\2\0\0\0\0\0\0\1\3",300,true);
    RUN("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
        "4\r\n\2\0\0\0\r\n5\r\n\0\0\0\1\3\r\n0\r\n\r\n",150,true);
    RUN(FIXED "\2\0\4\0\0\0\0\1\3",150,false);
    RUN(FIXED "\2\0\0\0\0\0\0\2\3",150,false);
    RUN(FIXED "\2\0\0\0\0\0\0\1",150,false);
    sent = 0;
    assert(!usb_ipp_open(0x03f0,0x1853,0,0,false));
    assert(!usb_ipp_write(packet,sizeof packet));
    assert(usb_ipp_write(packet,1) < 0 && !sent);
    usb_ipp_close();
    puts("DeskJet 2722 PWG + USB IPP replay OK");
}
