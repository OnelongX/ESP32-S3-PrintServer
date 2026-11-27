#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "fake_brother_scanner.h"
#include "../src/usb_scan_wait.h"
#include <string.h>

static int lines, stop, image_case;

static brother_rejection_t last;
static brother_wait_t stall;
static int stalls, rejections;
static void stalled(const brother_wait_t *w) { ++stalls; stall=*w; }
static void capture(const brother_rejection_t *d) { ++rejections; last = *d; }

static int line(void *p, int y, const uint8_t *rgb)
{
    int w = *(const int *)p;
    assert(y == lines++);
    for (int x = 0; x < w; ++x) {
        const uint8_t *c = rgb + 3 * x;
        int native_y = image_case == 1 ? y * 2 : y;
        if (native_y % 5 == 0 || (image_case == 3 && y>=1718) || (image_case == 2 && (x >= 13 || y >= 9))) {
            assert(c[0] == 255 && c[1] == 255 && c[2] == 255);
        } else if (native_y % 4 == 0) {
            assert(c[0] > c[2] && c[1] < c[2]);
        } else {
            assert(c[0] == 80 + native_y % 150 && c[1] == c[0] && c[2] == c[0]);
        }
    }
    return stop && lines == stop;
}

static void run(fake_brother_t *d, const pixma_params_t *p, int expected, int want_lines, int want_cancel)
{
    stalls = rejections = lines = 0;
    int old = d->closes, cancels = d->cancels;
    brother_scan_io_t io = fake_brother_io(d);
    io.rejected = capture; io.stalled = stalled;
    assert(brother_scan(&io, p, line, (void *)&p->w, NULL) == expected);
    assert(stalls == (expected == PIXMA_ETIMEDOUT));
    assert(rejections == (expected == PIXMA_EPROTO));
    assert(lines == want_lines && d->closes == old + 1 && d->cancels == cancels + want_cancel && !d->errors);
}

// An idle IN URB on real OTG remains owned after a software timeout. Model
// this specifically: unlike the protocol fake, an unsolicited pre-read does
// not complete with a zero-length packet and cannot be followed by an OUT.
static scan_wait_t pending;
static brother_scan_io_t backend;
static bool queried, fail_query, fail_close;
static unsigned last_ep, first_ep;
static const char *stage, *first_failure;
static int guarded_read(void *ctx, uint8_t *buf, size_t len, int ms)
{
    last_ep = 0x81;
    if (!queried) {
        scan_wait_submitted(&pending, last_ep, len);
        return PIXMA_ETIMEDOUT;
    }
    return backend.bulk.read(ctx, buf, len, ms);
}
static int guarded_write(void *ctx, const uint8_t *buf, size_t len, int ms)
{
    if (scan_wait_next(&pending, 2, len) == SCAN_WAIT_CONFLICT) return PIXMA_EIO;
    last_ep = 2;
    if (len >= 2 && buf[1] == 'I') {
        if (fail_query) return PIXMA_ETIMEDOUT;
        queried = true;
    }
    return backend.bulk.write(ctx, buf, len, ms);
}
static int guarded_session(void *ctx, uint8_t req, uint8_t reply[5])
{
    last_ep = 0;
    int n = backend.session(ctx, req, reply);
    return req == 2 && fail_close ? PIXMA_ETIMEDOUT : n;
}
static void record_phase(void *ctx, const char *name)
{
    (void)ctx;
    if (first_failure) return;
    if (name) stage = name;
    else { first_failure = stage; first_ep = last_ep; }
}
static void check_transport(const pixma_params_t *p, bool query_err, bool image_err, bool close_err,
                            int expected, const char *failed_stage, unsigned ep)
{
    fake_brother_t d = {.fragment=3, .malformed=image_err};
    backend = fake_brother_io(&d);
    brother_scan_io_t io = backend;
    io.bulk.read = guarded_read; io.bulk.write = guarded_write;
    io.bulk.phase = record_phase; io.session = guarded_session;
    pending = (scan_wait_t){0}; queried = false; stage = first_failure = NULL;
    fail_query = query_err; fail_close = close_err; lines = 0;
    assert(brother_scan(&io, p, line, (void *)&p->w, NULL) == expected);
    assert(!pending.ep && d.closes == 1 && !d.errors);
    if (failed_stage) assert(first_failure && !strcmp(first_failure, failed_stage) && first_ep == ep);
    else assert(!first_failure && lines == p->h && stage && !strcmp(stage, "brother_close"));
}

// Substitute only the first synthetic image transfer; geometry and session
// cleanup still go through the real decoder and normal fake transport.
static bool in_image;
static const uint8_t *fault;
static size_t fault_size;
static int fault_write(void *ctx, const uint8_t *buf, size_t n, int ms)
{
    if (n > 1 && buf[1] == 'X') in_image = true;
    return backend.bulk.write(ctx, buf, n, ms);
}
static int fault_read(void *ctx, uint8_t *buf, size_t n, int ms)
{
    if (!in_image) return backend.bulk.read(ctx, buf, n, ms);
    if (!fault) return PIXMA_ETIMEDOUT; // truncated synthetic transfer
    assert(fault_size <= n);
    memcpy(buf, fault, fault_size);
    fault = NULL;
    return (int)fault_size;
}
static void check_record(const pixma_params_t *p, const uint8_t *data, size_t size, int declared, brother_reject_t why,
                         int actual, int expected)
{
    fake_brother_t d = {0};
    backend = fake_brother_io(&d);
    brother_scan_io_t io = backend;
    io.bulk.read = fault_read; io.bulk.write = fault_write; io.rejected = capture;
    fault = data; fault_size = size; in_image = false; rejections = lines = 0;
    assert(brother_scan(&io, p, line, (void *)&p->w, NULL) == PIXMA_EPROTO);
    assert(rejections == 1 && last.reason == why && last.header == data[0] && last.declared == declared);
    assert(last.row == 0 && last.actual == actual && last.expected == expected);
    assert(!lines && !d.errors && d.closes == 1 && d.cancels == 1);
}

// Offline capture replay: receive the raster stream (including its unmodified
// trailer) on stdin; only geometry/session are synthetic. Never output pixels.
static int replay_read(void *ctx,uint8_t *buf,size_t n,int ms)
{
    if (!in_image) return backend.bulk.read(ctx,buf,n,ms);
    int count=(int)fread(buf,1,n,stdin);
    return count ? count : PIXMA_ETIMEDOUT;
}
static int count_line(void *ctx,int y,const uint8_t *rgb)
{
    (void)ctx; (void)rgb; assert(y==lines++); return 0;
}
static int replay(int w,int h,int dpi,int max_w,int max_h,int mm)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    fake_brother_t d={.bed_w=max_w,.bed_h=max_h,.native_dpi=dpi,.bed_mm=mm};
    backend=fake_brother_io(&d); brother_scan_io_t io=backend;
    io.bulk.read=replay_read; io.bulk.write=fault_write; io.rejected=capture;
    pixma_params_t p={.dpi=300,.w=(w*300+dpi-1)/dpi,.h=3508};
    int rc=brother_scan(&io,&p,count_line,NULL,NULL);
    assert(!rc && !rejections && lines==p.h && d.bottom==max_h && d.closes==1 && !d.cancels && !d.errors);
    printf("PASS replay: %d x %d, complete rows and clean end\n",w,h);
    return 0;
}

int main(int argc,char **argv)
{
    if(argc==8 && !strcmp(argv[1],"--replay")) return replay(atoi(argv[2]),atoi(argv[3]),atoi(argv[4]),atoi(argv[5]),atoi(argv[6]),atoi(argv[7]));
    assert(argc==1);
    assert(brother_scan_model(0x04f9, 0x024d) && brother_scan_model(0x04f9, 0x0270) && brother_scan_model(0x04f9, 0x0271));
    assert(!brother_scan_model(0x04a9, 0x0271) && !brother_scan_model(0x04f9, 0x0324));
    pixma_params_t p = {.dpi = 150, .x = 17, .y = 5, .w = 35, .h = 21};
    check_record(&p, (const uint8_t[]){0x18,1,0,0}, 4, 1, BR_KIND, 0x18, 0);
    check_record(&p, (const uint8_t[]){0x06,1,0,0}, 4, 1, BR_PACKBITS, 0, 1);
    check_record(&p, (const uint8_t[]){0x10,1,0,0}, 4, 1, BR_RGB_SIZE, 1, 3);
    check_record(&p, (const uint8_t[]){0x04,1,0,0}, 4, 1, BR_WIDTH, 1, 48);
    check_record(&p, (const uint8_t[]){0x44,8,0}, 3,-1,BR_WRAPPER_SIZE,8,7);
    check_record(&p, (const uint8_t[]){0x46,7,0}, 3,-1,BR_KIND,0x46,0);
    check_record(&p, (const uint8_t[]){0x44,7,0,0,0,0,0,0,0,0,0,0}, 12,0,BR_PACKET_SIZE,0,496);
    check_record(&p, (const uint8_t[]){0x48,7,0,0,0,0,0,0,0,0,255,255}, 12,65535,BR_PACKET_SIZE,65535,496);
    check_record(&p, (const uint8_t[]){0x4c,7,0,0,0,0,0,0,0,0,1,0,0}, 13,1,BR_WIDTH,1,48);
    // Truncation in each layer must never yield a white row or success.
    const uint8_t truncated[13]={0x44,7,0,0,0,0,0,0,0,0,48,0,0};
    for(size_t bytes=1;bytes<=sizeof(truncated);++bytes) {
        fake_brother_t dev={0}; backend=fake_brother_io(&dev);
        brother_scan_io_t io=backend; io.bulk.write=fault_write; io.bulk.read=fault_read; io.rejected=capture; io.stalled=stalled;
        in_image=false; fault=truncated; fault_size=bytes; stalls=rejections=lines=0;
        assert(brother_scan(&io,&p,line,&p.w,NULL)==PIXMA_ETIMEDOUT);
        brother_field_t field = bytes<3 ? BR_LENGTH : bytes<10 ? BR_WRAPPER : bytes<12 ? BR_INNER_LENGTH : BR_PAYLOAD;
        int boundary = bytes<3 ? 3 : bytes<10 ? 10 : bytes<12 ? 12 : 60;
        assert(stalls==1 && stall.field==field && stall.missing==boundary-(int)bytes && !stall.zlp && stall.polls);
        assert(!lines && !rejections && dev.cancels==1 && dev.closes==1 && !dev.errors);
    }
    check_transport(&p, false, false, false, PIXMA_OK, NULL, 0);
    check_transport(&p, true, false, false, PIXMA_ETIMEDOUT, "brother_geometry", 2);
    check_transport(&p, false, true, true, PIXMA_EPROTO, "brother_read", 0x81);
    check_transport(&p, false, false, true, PIXMA_ETIMEDOUT, "brother_close", 0);
    fake_brother_t d = {.fragment = 1};
    run(&d, &p, PIXMA_OK, 21, 0);
    assert(d.left == 16 && d.top == 5 && d.right == 64 && d.bottom == 26);
    d.wrapped = true;
    run(&d, &p, PIXMA_OK, 21, 0); // every wrapper, LE16 and payload split byte by byte
    pixma_params_t wide = {.dpi=150,.w=1240,.h=8};
    d.bed_w=1240;
    run(&d, &wide, PIXMA_OK, 8, 0); // observed 7360 geometry, inner length needs both bytes
    const uint8_t short_tail[]={0x82,3,0,1,0,0x84,0x80};
    const uint8_t long_tail[]={0x82,7,0,1,0,0x84,0,0,0,0,0x80};
    for (int is_long=0;is_long<2;++is_long) {
        const size_t total=is_long ? sizeof(long_tail) : sizeof(short_tail);
        d.trailer=is_long ? long_tail : short_tail;
        d.trailer_size=total;
        run(&d,&wide,PIXMA_OK,8,0);
        for (size_t len=1;len<total;++len) {
            d.trailer_size=len;
            run(&d,&wide,PIXMA_ETIMEDOUT,8,1);
            brother_field_t field=len<3 ? BR_TRAILER_LENGTH : len<total-1 ? BR_TRAILER_STATUS_BYTES : BR_TRAILER_MARKER;
            size_t boundary=len<3 ? 3 : len<total-1 ? total-1 : total;
            assert(stalls==1 && stall.field==field && stall.missing==(int)(boundary-len) && stall.zlp==250 && !stall.polls);
        }
    }
    uint8_t bad_tail[sizeof(long_tail)];
    d.trailer=bad_tail; d.trailer_size=sizeof(short_tail);
    memcpy(bad_tail,short_tail,sizeof(short_tail));
    bad_tail[2]=1;
    run(&d,&wide,PIXMA_EPROTO,8,1);
    assert(last.reason==BR_TRAILER_SIZE && last.declared==259);
    bad_tail[2]=0; bad_tail[1]=0;
    run(&d,&wide,PIXMA_EPROTO,8,1);
    assert(last.reason==BR_TRAILER_SIZE && last.declared==0);
    bad_tail[1]=3; bad_tail[5]=0x80;
    run(&d,&wide,PIXMA_EPROTO,8,1);
    assert(last.reason==BR_TRAILER_STATUS && last.actual==3 && last.declared==3);
    bad_tail[5]=0x84; bad_tail[6]=0x81;
    run(&d,&wide,PIXMA_EPROTO,8,1);
    assert(last.reason==BR_TRAILER_END && last.actual==0x81 && last.expected==0x80);
    memcpy(bad_tail,long_tail,sizeof(long_tail));
    d.trailer_size=sizeof(long_tail); bad_tail[9]=1;
    run(&d,&wide,PIXMA_EPROTO,8,1);
    assert(last.reason==BR_TRAILER_STATUS && last.actual==7 && last.declared==7);
    d.trailer=short_tail; d.trailer_size=sizeof(short_tail); d.tail_row=2;
    run(&d,&wide,PIXMA_EPROTO,2,1);
    assert(last.reason==BR_SHORT_PAGE && last.header==0x82 && last.actual==2 && last.expected==8);
    d.tail_plane=1;
    run(&d,&wide,PIXMA_EPROTO,2,1);
    assert(last.reason==BR_END_PLANES && last.actual==1);
    d.tail_plane=d.tail_row=0; d.trailer=NULL; d.bed_w=0; d.wrapped=false;
    d.short_prefix = true;
    run(&d, &p, PIXMA_OK, 21, 0);
    assert(d.left == 16 && d.top == 5 && d.right == 64 && d.bottom == 26);
    d.short_prefix = false;
    d.no_end = true;
    run(&d, &p, PIXMA_OK, 21, 0);
    d.no_end = false;
    // Full A4 output can exceed the negotiated 291-mm physical bed. Round
    // only at that edge. The 36 margin rows must be white, not copied samples.
    pixma_params_t a4={.dpi=150,.w=16,.h=1754};
    d.bed_mm=291; d.bed_h=1719; d.fragment=41; d.wrapped=d.no_end=true;
    image_case=3;
    run(&d,&a4,PIXMA_OK,1754,0); assert(d.bottom==1718);
    d.pending_end=true;
    run(&d,&a4,PIXMA_ETIMEDOUT,1718,1);
    assert(stall.field==BR_HEADER && stall.row==stall.goal && stall.goal==1718 && stall.polls && !stall.zlp);
    d.pending_end=false; d.tail_row=1717;
    run(&d,&a4,PIXMA_ETIMEDOUT,1717,1); // quiet but missing a commanded row
    assert(stall.zlp && !stall.polls && stall.bed_mm==291 && stall.bed_max==1719);
    d.no_end=false; d.tail_row=0; d.bed_h=1718;
    d.trailer=short_tail; d.trailer_size=sizeof(short_tail);
    run(&d,&a4,PIXMA_OK,1754,0); assert(d.bottom==1718);
    d.tail_row=1717;
    run(&d,&a4,PIXMA_EPROTO,1717,1); // no one-row exception for short format
    assert(last.reason==BR_SHORT_PAGE && last.expected==1718);
    d.trailer=NULL; d.tail_row=0; d.stall_payload=true; image_case=0;
    run(&d,&p,PIXMA_ETIMEDOUT,1,1);
    assert(stall.field==BR_PAYLOAD && stall.missing==43 && stall.planes==1 && stall.row==1 && stall.goal==21);
    d.stall_payload=false; d.wrapped=false; d.bed_h=d.bed_mm=0;
    d.native_dpi = 300;
    image_case = 1;
    run(&d, &p, PIXMA_OK, 21, 0);
    d.native_dpi = 0;
    image_case = 2;
    d.bed_w = 30;
    d.bed_h = 14;
    run(&d, &p, PIXMA_OK, 21, 0);
    d.bed_w = d.bed_h = 0;
    image_case = 0;
    d.malformed = true;
    run(&d, &p, PIXMA_EPROTO, 0, 1);
    assert(last.reason == BR_PACKET_SIZE && last.header == 0x12 && last.declared == 65535 && last.expected == 496 && last.row == 0);
    d.malformed = false;
    d.short_page = true;
    run(&d, &p, PIXMA_EPROTO, 1, 1);
    assert(last.reason == BR_SHORT_PAGE && last.header == 0x80 && last.declared == -1 && last.actual == 1 && last.expected == 21 && last.row == 1);
    d.short_page = false;
    d.no_data = true;
    run(&d, &p, PIXMA_ETIMEDOUT, 0, 1);
    d.no_data = false;
    d.busy = true;
    run(&d, &p, PIXMA_EBUSY, 0, 0);
    d.busy = false;
    stop = 3;
    run(&d, &p, PIXMA_ECANCELED, 3, 1);
    stop = 0;
    run(&d, &p, PIXMA_OK, 21, 0);
    puts("Brother USB scan: split records, color, geometry, EOF/ZLP, malformed, timeout, cancel, and reuse passed");
    return 0;
}
