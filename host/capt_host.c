// Public-callback CAPT behavioral regression fixture; NOT a protocol oracle.
#include "printer_driver.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Unlike assert(), requirements and their setup calls survive -DNDEBUG.
#define REQUIRE(expr) do { if (!(expr)) { \
    fprintf(stderr,"FATAL %s:%d: %s\n",__func__,__LINE__,#expr); exit(1); } } while (0)

// Only the test copy of canon_capt.c redirects allocation names here.
static struct { void *ptr; size_t size; } allocations[16];
static size_t live_bytes, peak_bytes, max_block, attempts, fail_alloc;
static unsigned live_count;
static void *record(void *p, size_t n) {
    if (!p) return NULL;
    for (unsigned i=0; i<16; i++) if (!allocations[i].ptr) {
        allocations[i].ptr=p; allocations[i].size=n;
        live_bytes+=n; live_count++;
        if (live_bytes>peak_bytes) peak_bytes=live_bytes;
        if (n>max_block) max_block=n;
        return p;
    }
    abort();
}
void *capt_test_malloc(size_t n) {
    if (++attempts==fail_alloc) return NULL;
    return record(malloc(n), n);
}
void *capt_test_calloc(size_t n, size_t s) {
    if (++attempts==fail_alloc) return NULL;
    return record(calloc(n,s), n*s);
}
void capt_test_free(void *p) {
    if (p) for (unsigned i=0; i<16; i++) if (allocations[i].ptr==p) {
        live_bytes-=allocations[i].size; live_count--; allocations[i].ptr=NULL; break;
    }
    free(p);
}
static void reset_alloc(size_t fail) {
    REQUIRE(!live_count && !live_bytes);
    attempts=peak_bytes=max_block=0; fail_alloc=fail;
}

enum { IDENT=0xa1a1, BEGIN=0xa2a0, START0=0xa3a2, DATA=0xc0a0,
       DATA_END=0xc0a4, PARMS=0xd0a9, STATUS=0xe0a0, XSTATUS=0xa0a8,
       START1=0xe0a3, START2=0xe0a2, START3=0xe0a4, UPLOAD=0xe0a5,
       SETUP3000=0xe0a6, FIRE=0xe0a7, END=0xe0a9, SETUP6000=0xe0ba,
       SETUP=0xe1a1, GPIO=0xe1a2 };
enum { GOOD, TIMEOUT, DISCONNECT, BAD_OPCODE, BAD_LENGTH, SHORT_STATUS, REJECT_RESERVE };
typedef struct {
    uint8_t tx[16384], rx[256];
    size_t txlen, rxlen, rxpos, fragment, bytes;
    uint64_t hash;
    unsigned counts[65536], received, decoded, printed, completed, busy, full;
    unsigned receive_delay, decode_delay, out_delay, complete_delay, stale_delay, progress_polls;
    unsigned pending, stale_page, early_fire;
    bool no_change, stuck_receive, stuck_decode, stuck_out, stuck_complete, stale_counters, pending_valid, fired;
    bool old_out_pair, old_complete_pair;
    bool long_xstatus, bcd_xstatus, split_xstatus;
    unsigned data_sizes[512], ndata, syncs;
    size_t fail_read_after;
    bool uninit, paper_out, no_complete, sync_fail, payload_fail, dry;
    uint16_t fail_write, fault_cmd;
    int fault;
    uint8_t parms[40], setup_flags[8];
    unsigned nflags, bad_fire, short_payload, zero_reads;
} transport_t;
static transport_t t;
static unsigned checks, failures;
// Optional byte sink for host/capt_sim (not used by capt_host itself).
static FILE *sim_capture;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr,"FAIL %s:%d: %s\n",__func__,__LINE__,#expr); failures++; } } while (0)
static unsigned le16(const uint8_t *p) { return p[0] | ((unsigned)p[1]<<8); }
static void put16(uint8_t *p, unsigned v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static void reset_transport(size_t fragment) {
    memset(&t,0,sizeof(t)); t.fragment=fragment; t.hash=UINT64_C(14695981039346656037);
    reset_alloc(0);
}
static void response(unsigned cmd) {
    // Ordinary status has only status0; extended status includes every consumed
    // counter. Total 42 (0x2a) deliberately avoids the unresolved BCD ambiguity.
    size_t n=cmd==XSTATUS ? (t.long_xstatus ? 88 : 42) : cmd==BEGIN ? 8 : 6;
    if (t.fault_cmd==cmd && t.fault==SHORT_STATUS) n=4+(t.short_payload?t.short_payload:2);
    memset(t.rx,0,sizeof(t.rx)); put16(t.rx,cmd); put16(t.rx+2,(unsigned)n);
    if (cmd==BEGIN && n>=8) {
        put16(t.rx+6,0x1234);
        if (t.fault_cmd==cmd && t.fault==REJECT_RESERVE) t.rx[4]=0x80;
    }
    if (cmd==XSTATUS && n==88 && t.bcd_xstatus) put16(t.rx+2,0x88);
    if (cmd==STATUS || cmd==XSTATUS) {
        unsigned flags=cmd==STATUS && !t.no_change ? 0x100 : 0;
        if (cmd==XSTATUS && t.pending_valid) {
            t.progress_polls++;
            if (!t.stale_counters) {
                if (t.stale_delay) t.stale_delay--;
                else {
                    if (!t.stuck_receive) {
                        if (t.receive_delay) t.receive_delay--; else t.received=t.pending;
                    }
                    if (!t.stuck_decode) {
                        if (t.decode_delay) t.decode_delay--; else t.decoded=t.pending;
                    }
                }
            }
            if (t.fired && !t.stuck_out && !t.stale_counters) {
                if (t.out_delay) t.out_delay--; else t.printed=t.pending;
            }
            if (t.fired && t.printed==t.pending && !t.stuck_complete && !t.stale_counters) {
                if (t.complete_delay) t.complete_delay--; else t.completed=t.pending;
            }
        }
        if (t.uninit) flags|=0x30;
        if (t.busy) { flags|=0x80; t.busy--; }
        if (t.full) { flags|=4; t.full--; }
        if (t.paper_out) flags|=2;
        put16(t.rx+4,flags);
        if (n>=40) {
            unsigned decoding=((t.old_out_pair && t.fired) || t.old_complete_pair)?t.stale_page:t.decoded;
            put16(t.rx+4+14,decoding); put16(t.rx+4+16,t.printed);
            put16(t.rx+4+18,t.no_complete?0:t.printed);
            put16(t.rx+4+20,t.no_complete?0:t.completed);
            put16(t.rx+4+34,t.received);
        }
    }
    if (t.fault_cmd==cmd) {
        if (t.fault==BAD_OPCODE) t.rx[0]^=1;
        if (t.fault==BAD_LENGTH) put16(t.rx+2,511);
    }
    t.rxlen=n; t.rxpos=0;
}
static void packet(void) {
    unsigned cmd=le16(t.tx); t.counts[cmd]++;
    if (cmd==PARMS) {
        REQUIRE(t.txlen==68 && le16(t.tx+4)==0xd0a0);
        memcpy(t.parms,t.tx+8,40);
    }
    if (cmd==SETUP) {
        REQUIRE(t.txlen==76 && t.nflags<8);
        t.setup_flags[t.nflags++]=t.tx[20];
        REQUIRE(le16(t.tx+22)==(t.dry || (t.fault_cmd==BEGIN && t.fault==SHORT_STATUS)?1:0x1234));
    }
    if (cmd==START3) t.uninit=false;
    if (cmd==DATA) {
        REQUIRE(t.ndata<512 && t.txlen>=4 && t.txlen<=16384);
        t.data_sizes[t.ndata++]=(unsigned)t.txlen-4;
    }
    if (cmd==DATA_END) {
        t.pending_valid=true; t.fired=false;
        t.pending=(uint16_t)(t.decoded+1); t.stale_page=t.decoded;
        if (!t.stale_counters && !t.stale_delay && !t.receive_delay && !t.stuck_receive) t.received=t.pending;
        if (!t.stale_counters && !t.stale_delay && !t.decode_delay && !t.stuck_decode) t.decoded=t.pending;
    }
    if (cmd==FIRE) {
        t.fired=true;
        if (le16(t.tx+4)!=t.pending) t.bad_fire++;
        if (t.received!=t.decoded || t.decoded==t.stale_page) t.early_fire++;
        if (!t.out_delay && !t.stuck_out && !t.stale_counters) t.printed=t.decoded;
        if (!t.complete_delay && !t.stuck_complete && !t.stale_counters) t.completed=t.printed;
    }
    if (cmd==END) REQUIRE(le16(t.tx+4)==(t.dry?1:0x1234));
    if (!t.dry && cmd!=DATA && cmd!=DATA_END && cmd!=PARMS) {
        REQUIRE(t.rxpos==t.rxlen); response(cmd);
    }
    t.txlen=0;
}
static int write_cb(void *ctx, const uint8_t *p, size_t n) {
    (void)ctx;
    unsigned cmd=t.txlen ? le16(t.tx) : n>=4 ? le16(p) : 0;
    if (cmd==t.fail_write && (!t.payload_fail || t.txlen)) return -1;
    REQUIRE(t.txlen+n<=sizeof(t.tx));
    if (sim_capture) fwrite(p, 1, n, sim_capture);
    for (size_t i=0;i<n;i++) { t.hash^=p[i]; t.hash*=UINT64_C(1099511628211); }
    t.bytes+=n; memcpy(t.tx+t.txlen,p,n); t.txlen+=n;
    if (t.txlen>=4) {
        unsigned total=le16(t.tx+2); REQUIRE(total>=4 && total<=sizeof(t.tx) && t.txlen<=total);
        if (t.txlen==total) packet();
    }
    return 0;
}
static int read_cb(void *ctx, uint8_t *p, size_t cap, uint32_t timeout) {
    (void)ctx; REQUIRE(timeout==5000 && cap>0 && cap<=256);
    unsigned cmd=le16(t.rx);
    // A permanently stalled progress counter must eventually look like the
    // hardware read timeout, otherwise a synthetic host polls forever.
    if (cmd==XSTATUS && t.progress_polls>100 &&
        (t.stuck_receive || t.stuck_decode || t.stuck_out ||
         t.stuck_complete || t.stale_counters)) {
        if (++t.zero_reads > 1000) return -1;
        return 0;
    }
    if (t.fault_cmd==cmd && t.rxpos>=t.fail_read_after) {
        if (t.fault==TIMEOUT) {
            // A real host read returns a timeout to the driver; a synthetic
            // host that returns 0 forever must not hang the fixture.
            if (++t.zero_reads > 1000) return -1;
            return 0;
        }
        if (t.fault==DISCONNECT) return -1;
    }
    size_t n=t.rxlen-t.rxpos;
    if (n>cap) n=cap;
    if (cmd==XSTATUS && t.split_xstatus && n) {
        // Synthetic transfer cuts: 6-byte prefix, 64 bytes, then the tail.
        size_t limit=t.rxpos<6 ? 6-t.rxpos : 64-((t.rxpos-6)%64);
        if (n>limit) n=limit;
    } else if (t.fragment && n>t.fragment) n=t.fragment;
    if (!n) {
        if (++t.zero_reads > 1000) return -1;
        return 0;
    }
    t.zero_reads=0;
    memcpy(p,t.rx+t.rxpos,n); t.rxpos+=n; return (int)n;
}
static int sync_cb(void *ctx, const char *what) {
    (void)ctx; REQUIRE(!what); t.syncs++; return t.sync_fail?-1:0;
}
static printer_io_t io(void) {
    return (printer_io_t){.write=write_cb,.read=read_cb,.sync=sync_cb};
}
static const char *ids[]={"canon-capt","canon-capt-lbp3000","canon-capt-v3","canon-capt-lbp6000"};
static const printer_driver_t *driver(unsigned variant) {
    const printer_driver_t *d=printer_driver_find(ids[variant]); REQUIRE(d); return d;
}
static void *begin(unsigned variant, int paper) {
    printer_io_t link=io(); return driver(variant)->job_begin(driver(variant),&link,600,paper);
}
static int lines(const printer_driver_t *d, void *job, int width, int height, int bpp, bool noisy) {
    static uint8_t row[5200*3]; REQUIRE(width*bpp<=(int)sizeof(row));
    uint32_t rng=0x739a128bu;
    for (int y=0;y<height;y++) {
        for (int x=0;x<width*bpp;x++) {
            rng^=rng<<13; rng^=rng>>17; rng^=rng<<5;
            row[x]=noisy?(uint8_t)rng:(uint8_t)((x*7+y*13)&255);
        }
        int rc=d->page_line(job,y,(!noisy && y%11==0)?NULL:row);
        if (rc) return rc;
    }
    return 0;
}
static uint64_t healthy(unsigned variant, int paper, size_t fragment, unsigned pages, int bpp, bool noisy) {
    reset_transport(fragment); const printer_driver_t *d=driver(variant);
    t.uninit=true; t.busy=2;
    void *job=begin(variant,paper); CHECK(job); if (!job) return 0;
    CHECK(attempts==5 && live_count==5);
    size_t arrays=paper?125928:122616;
    CHECK(peak_bytes>arrays && peak_bytes<=arrays+512);
    CHECK(max_block==(paper?63904u:62224u));
    for (unsigned page=0;page<pages;page++) {
        int w=noisy?4992:640, h=noisy?328:265;
        t.full=2;
        CHECK(d->page_begin(job,w,h,bpp)==0);
        CHECK(lines(d,job,w,h,bpp,noisy)==0);
        CHECK(d->page_end(job)==0);
        CHECK(attempts==5);
    }
    CHECK(d->job_end(job)==0); CHECK(!live_count && !live_bytes);
    CHECK(t.counts[GPIO]==(variant==1?0u:1u));
    CHECK(t.counts[SETUP3000]==(variant==1?1u:0u));
    CHECK(t.counts[SETUP6000]==(variant==3?1u:0u));
    CHECK(t.counts[START1]==1 && t.counts[START2]==1 && t.counts[START3]==1 && t.counts[UPLOAD]==1);
    CHECK(t.counts[DATA_END]==pages && t.counts[FIRE]==pages && t.counts[END]==1);
    CHECK(!t.bad_fire);
    CHECK(t.syncs==1 && !t.txlen && t.rxpos==t.rxlen);
    CHECK(t.parms[2]==(variant<2?0x30:0xba) && t.parms[3]==(variant<2?0x2a:9));
    CHECK(t.parms[4]==(paper?0x0d:2) && t.parms[12]==(variant<2?0:1));
    CHECK(le16(t.parms+26)==(paper?608u:592u));
    unsigned nlines=le16(t.parms+28), bands=(nlines+69)/70;
    CHECK(nlines%70!=0 && t.ndata>=bands*pages);
    if (noisy) {
        bool chunked=false;
        for (unsigned i=0;i<t.ndata;i++) if (t.data_sizes[i]==16380) chunked=true;
        CHECK(chunked);
    }
    CHECK(t.nflags==2+2*pages && t.setup_flags[0]==1 && t.setup_flags[t.nflags-1]==4);
    printf("baseline %s %s pages=%u bpp=%d noisy=%d fragment=%zu bytes=%zu fnv=%016llx peak=%zu max=%zu packets=%u\n",
           ids[variant],paper?"Letter":"A4",pages,bpp,noisy,fragment,t.bytes,(unsigned long long)t.hash,peak_bytes,max_block,t.ndata);
    return t.hash;
}
static void baselines(void) {
    for (unsigned v=0;v<4;v++) for (int p=0;p<2;p++) {
        static const uint64_t golden[4][2]={
            {UINT64_C(0xd3eefb98e18b0803),UINT64_C(0x91b7e43e20e9e380)},
            {UINT64_C(0x91deaffd1ff0c6b9),UINT64_C(0x7a8f1270bca2c81a)},
            {UINT64_C(0xe9e628b7091bdc41),UINT64_C(0x323d33121a7b8d02)},
            {UINT64_C(0xf77b151c03160f88),UINT64_C(0x505113fab8d6c96b)}
        }; // Captured before CAPT fixes, deterministic input in lines().
        uint64_t h=healthy(v,p,0,1,1,false);
        CHECK(h==golden[v][p]);
        CHECK(healthy(v,p,1,1,1,false)==h);
        CHECK(healthy(v,p,6,1,1,false)==h);
    }
    for (unsigned v=0;v<4;v++) for (int p=0;p<2;p++) healthy(v,p,6,2,1,false);
    CHECK(healthy(1,0,1,2,1,false)==UINT64_C(0x9240fc7277cce727));
    CHECK(healthy(3,1,6,1,3,true)==UINT64_C(0x28fe05b0960066af));
}
static void regressions(void) {
    // Reject a short extended reply before opening a page. Completion/progress
    // gates must not accidentally mask a missing length guard, even with NDEBUG.
    for (unsigned v=0;v<4;v++) {
        reset_transport(1); t.no_change=true;
        const printer_driver_t *drv=driver(v); void *j=begin(v,0); REQUIRE(j);
        t.fault_cmd=XSTATUS; t.fault=SHORT_STATUS;
        CHECK(drv->page_begin(j,640,265,1)<0);
        CHECK(drv->job_end(j)<0); CHECK(t.counts[PARMS]==0);
        CHECK(t.counts[FIRE]==0); CHECK(!live_count && !live_bytes);
    }
    // An extended reply containing only status0 cannot confirm page counters.
    reset_transport(1); const printer_driver_t *d=driver(2); void *job=begin(2,0); REQUIRE(job);
    REQUIRE(d->page_begin(job,640,265,1)==0);
    t.fault_cmd=XSTATUS; t.fault=SHORT_STATUS;
    int page_rc=d->page_end(job), end_rc=d->job_end(job);
    CHECK(page_rc<0); CHECK(end_rc<0); CHECK(t.counts[FIRE]==0); CHECK(!live_count);
    // A rejected raster line must not become a padded successful page on cleanup.
    reset_transport(1); job=begin(1,0); REQUIRE(job);
    REQUIRE(d->page_begin(job,640,265,1)==0);
    CHECK(d->page_line(job,1,NULL)<0);
    size_t before=t.bytes;
    CHECK(d->job_end(job)<0); CHECK(t.bytes==before); CHECK(t.counts[FIRE]==0); CHECK(!live_count);
}

static void reply_shape_tests(void) {
    const printer_driver_t *d=driver(1);
    for (unsigned bcd=0;bcd<2;bcd++) for (unsigned split=0;split<2;split++) {
        reset_transport(0);
        t.long_xstatus=true;
        t.bcd_xstatus=bcd;
        t.split_xstatus=split;
        void *job=begin(1,0); REQUIRE(job);
        REQUIRE(d->page_begin(job,640,265,1)==0);
        CHECK(d->page_end(job)==0);
        CHECK(d->job_end(job)==0);
        CHECK(t.counts[FIRE]==1 && t.counts[END]==1 && t.rxpos==t.rxlen && !live_count);
    }
    // A valid frame with only a two-byte ACK is not a valid job ID reply.
    reset_transport(6);
    t.fault_cmd=BEGIN; t.fault=SHORT_STATUS;
    void *short_job=begin(1,0);
    CHECK(short_job==NULL);
    if (short_job) d->job_end(short_job);
    CHECK(t.counts[SETUP]==0 && t.counts[SETUP3000]==0 && !live_count);

    // A complete ReserveUnit reply can still reject the job: the payload's
    // 0x80 error flag takes precedence over the ID value in bytes 3-4.
    reset_transport(6);
    t.fault_cmd=BEGIN; t.fault=REJECT_RESERVE;
    void *rejected=begin(1,0);
    CHECK(rejected==NULL);
    if (rejected) d->job_end(rejected);
    CHECK(t.counts[BEGIN]==1 && !t.counts[SETUP] && !t.counts[SETUP3000] &&
          !t.counts[FIRE] && !t.counts[END] && !live_count);
}

static void progress_tests(void) {
    // A missing change flag must not hide counters on either ordinary-status variant.
    // Nonzero and wraparound baselines avoid assuming device counters start at zero.
    unsigned bases[]={0,7,65535};
    for (unsigned v=0;v<4;v++) for (unsigned b=0;b<3;b++) {
        reset_transport(1); t.no_change=true;
        t.received=t.decoded=t.printed=t.completed=bases[b];
        const printer_driver_t *d=driver(v); void *job=begin(v,0); REQUIRE(job);
        for (unsigned page=0;page<2;page++) {
            REQUIRE(d->page_begin(job,640,265,1)==0);
            CHECK(d->page_end(job)==0);
            CHECK(!t.bad_fire && !t.early_fire);
        }
        CHECK(d->job_end(job)==0); CHECK(t.counts[XSTATUS]>0);
        CHECK(t.counts[FIRE]==2 && t.counts[END]==1); CHECK(!live_count);
    }
    // The FIRST page needs a fresh baseline too: nonzero old equal counters
    // must not become FIRE when decoding is delayed or permanently stalled.
    for (unsigned v=0;v<4;v++) for (unsigned b=0;b<3;b++) for (unsigned stuck=0;stuck<2;stuck++) {
        reset_transport(1); t.no_change=true;
        t.received=t.decoded=t.printed=t.completed=bases[b];
        const printer_driver_t *d=driver(v); void *job=begin(v,0); REQUIRE(job);
        REQUIRE(d->page_begin(job,640,265,1)==0);
        if (stuck) t.stale_counters=true; else t.stale_delay=3;
        int rc=d->page_end(job);
        CHECK(stuck ? rc<0 : rc==0);
        CHECK(t.counts[FIRE]==(stuck?0u:1u));
        CHECK(t.progress_polls>=4 && !t.bad_fire && !t.early_fire);
        CHECK(stuck ? d->job_end(job)<0 : d->job_end(job)==0);
        CHECK(!live_count && !live_bytes);
    }
    // Delayed counters can be equal but still belong to the previous page.
    for (unsigned v=0;v<4;v++) for (unsigned phase=0;phase<8;phase++) {
        reset_transport(6); t.no_change=true;
        const printer_driver_t *d=driver(v); void *job=begin(v,0); REQUIRE(job);
        for (unsigned page=0;page<2;page++) {
            REQUIRE(d->page_begin(job,640,265,1)==0);
            if (phase==0) t.stale_delay=3;
            if (phase==1) t.decode_delay=3;
            if (phase==2) t.receive_delay=3;
            if (phase==3) t.out_delay=3;
            if (phase==4) t.complete_delay=3;
            if (page==1) {
                if (phase==5) t.stuck_decode=true;
                if (phase==6) t.stuck_receive=true;
                if (phase==7) t.stale_counters=true;
            }
            unsigned fires=t.counts[FIRE], polls=t.progress_polls;
            int rc=d->page_end(job);
            if (phase>=5 && page==1) {
                CHECK(rc<0); CHECK(t.counts[FIRE]==fires);
                CHECK(d->job_end(job)<0); job=NULL; break;
            }
            CHECK(rc==0); CHECK(!t.bad_fire && !t.early_fire);
            if (phase<4) CHECK(t.progress_polls-polls>=4);
        }
        if (job) CHECK(d->job_end(job)==0);
        CHECK(!live_count && !live_bytes);
    }
    // Out and completed must refer to the page actually fired, not any equal pair.
    for (unsigned v=0;v<4;v++) for (unsigned phase=0;phase<4;phase++) {
        reset_transport(0); const printer_driver_t *d=driver(v);
        void *job=begin(v,0); REQUIRE(job); REQUIRE(d->page_begin(job,640,265,1)==0);
        if (phase%2==0) { t.stuck_out=true; t.old_out_pair=phase==2; }
        else t.stuck_complete=true;
        int rc=d->page_end(job);
        CHECK(phase%2==0 ? rc<0 : rc==0);
        if (phase==3) t.old_complete_pair=true;
        CHECK(d->job_end(job)<0); CHECK(t.counts[END]==0);
        CHECK(!t.bad_fire && !t.early_fire && !live_count);
    }
}

static void fault_tests(void) {
    const printer_driver_t *d=driver(1);
    for (unsigned v=0;v<4;v++) for (int p=0;p<2;p++) for (size_t a=1;a<=5;a++) {
        reset_transport(1); reset_alloc(a);
        CHECK(begin(v,p)==NULL); CHECK(!live_count && !live_bytes); CHECK(t.bytes==0);
    }
    for (unsigned v=0;v<4;v++) for (int fault=TIMEOUT;fault<=BAD_LENGTH;fault++) {
        reset_transport(1); t.fault_cmd=IDENT; t.fault=fault;
        CHECK(begin(v,0)==NULL); CHECK(!live_count); CHECK(t.counts[BEGIN]==0);
    }
    // Timeout/disconnect after a partial header or body must also fail, rather
    // than treating a received prefix as a complete packet.
    for (unsigned cmd_i=0;cmd_i<2;cmd_i++) for (int fault=TIMEOUT;fault<=BAD_LENGTH;fault++) {
        reset_transport(1); void *job=begin(1,0); REQUIRE(job);
        t.fault_cmd=cmd_i?XSTATUS:STATUS; t.fault=fault;
        CHECK(d->page_begin(job,640,265,1)<0);
        CHECK(d->job_end(job)<0); CHECK(!live_count && !t.counts[FIRE]);
    }
    for (size_t prefix=1;prefix<=41;prefix++) for (int fault=TIMEOUT;fault<=DISCONNECT;fault++) {
        reset_transport(1); void *j=begin(2,0); REQUIRE(j);
        t.fault_cmd=XSTATUS; t.fault=fault; t.fail_read_after=prefix;
        CHECK(driver(2)->page_begin(j,640,265,1)<0);
        CHECK(driver(2)->job_end(j)<0); CHECK(!live_count);
    }
    unsigned short_sizes[]={2,14,34,35};
    for (unsigned i=0;i<4;i++) {
        reset_transport(0); void *job=begin(2,0); REQUIRE(job);
        t.fault_cmd=XSTATUS; t.fault=SHORT_STATUS; t.short_payload=short_sizes[i];
        CHECK(driver(2)->page_begin(job,640,265,1)<0);
        CHECK(driver(2)->job_end(job)<0); CHECK(!live_count);
    }
    reset_transport(0); t.fault_cmd=XSTATUS; t.fault=SHORT_STATUS; t.short_payload=36;
    void *job=begin(2,0); CHECK(job); if (job) CHECK(driver(2)->job_end(job)==0);
    CHECK(!live_count);
    unsigned write_cmds[]={IDENT,BEGIN,GPIO,SETUP3000,SETUP6000,SETUP,PARMS,DATA,DATA_END,FIRE,END};
    for (unsigned i=0;i<sizeof(write_cmds)/sizeof(write_cmds[0]);i++) for (unsigned payload=0;payload<2;payload++) {
        unsigned cmd=write_cmds[i];
        // Payload failure requires an opcode with a nonempty payload.
        if (payload && (cmd==IDENT || cmd==DATA_END || cmd==PARMS)) continue;
        unsigned v=cmd==GPIO?0:cmd==SETUP6000?3:1;
        reset_transport(6); t.fail_write=(uint16_t)cmd; t.payload_fail=payload;
        const printer_driver_t *drv=driver(v); job=begin(v,0);
        if (!job) { CHECK(cmd==IDENT || cmd==BEGIN || cmd==GPIO || cmd==SETUP3000 || cmd==SETUP6000 || cmd==SETUP); }
        else {
            int rc=drv->page_begin(job,640,265,1);
            if (!rc) rc=lines(drv,job,640,265,1,false);
            if (!rc) rc=drv->page_end(job);
            int end=drv->job_end(job);
            CHECK(rc<0 || end<0); CHECK(end<0); CHECK(!t.syncs);
        }
        CHECK(!live_count && !live_bytes);
    }
    // End-of-job acknowledgement and final transport flush failures propagate.
    for (int fault=TIMEOUT;fault<=BAD_LENGTH;fault++) {
        reset_transport(6); job=begin(1,0); REQUIRE(job);
        REQUIRE(d->page_begin(job,640,265,1)==0 && d->page_end(job)==0);
        t.fault_cmd=END; t.fault=fault;
        CHECK(d->job_end(job)<0); CHECK(!live_count);
    }
    reset_transport(1); job=begin(1,0); REQUIRE(job); t.sync_fail=true;
    CHECK(d->job_end(job)<0); CHECK(!live_count && t.syncs==1);
    // Infinite busy/full and output/completion stalls are bounded.
    reset_transport(0); t.busy=650;
    CHECK(begin(1,0)==NULL); CHECK(!live_count);
    reset_transport(0); job=begin(1,0); REQUIRE(job); t.full=1300;
    CHECK(d->page_begin(job,640,265,1)<0); CHECK(d->job_end(job)<0); CHECK(!live_count);
    for (unsigned phase=0;phase<3;phase++) {
        reset_transport(0); job=begin(1,0); REQUIRE(job);
        REQUIRE(d->page_begin(job,640,265,1)==0);
        if (phase<2) { t.no_complete=true; t.paper_out=phase==0; CHECK(d->page_end(job)<0); }
        else { REQUIRE(d->page_end(job)==0); t.no_complete=true; }
        CHECK(d->job_end(job)<0); CHECK(!live_count);
    }
    // Validation failures latch, but normal cleanup of an open valid page still
    // pads/ejects as the public API promises (cancel cleanup was not removed).
    for (unsigned invalid=0;invalid<9;invalid++) {
        reset_transport(1); job=begin(1,0); REQUIRE(job);
        int rc;
        if (invalid==0) rc=d->page_begin(job,0,265,1);
        else if (invalid==1) rc=d->page_begin(job,640,265,4);
        else if (invalid==2) rc=d->page_line(job,0,NULL);
        else if (invalid==3) rc=d->page_end(job);
        else {
            REQUIRE(d->page_begin(job,640,265,1)==0);
            if (invalid==4) rc=d->page_begin(job,640,265,1);
            else if (invalid==5) rc=d->page_line(job,-1,NULL);
            else if (invalid==6) rc=d->page_line(job,265,NULL);
            else if (invalid==7) rc=d->page_line(job,1,NULL);
            else { REQUIRE(d->page_line(job,0,NULL)==0); rc=d->page_line(job,0,NULL); }
        }
        CHECK(rc<0); size_t bytes=t.bytes;
        CHECK(d->job_end(job)<0); CHECK(t.bytes==bytes && !t.counts[FIRE]); CHECK(!live_count);
    }
    reset_transport(1); job=begin(1,0); REQUIRE(job);
    REQUIRE(d->page_begin(job,640,265,1)==0);
    CHECK(d->job_end(job)==0); CHECK(t.counts[FIRE]==1 && !live_count);
    reset_transport(0); t.dry=true; printer_io_t link=io(); link.read=NULL;
    job=d->job_begin(d,&link,600,0); CHECK(job);
    if (job) { CHECK(d->page_begin(job,640,265,1)==0); CHECK(d->job_end(job)==0); }
    CHECK(t.counts[FIRE]==1 && !live_count);
    int invalid_paper[]={-1,2};
    for (unsigned i=0;i<2;i++) {
        reset_transport(0); link=io();
        CHECK(d->job_begin(d,&link,600,invalid_paper[i])==NULL);
        CHECK(t.bytes==0 && attempts==0);
    }
    reset_transport(0); link=io();
    CHECK(d->job_begin(d,&link,300,0)==NULL); CHECK(t.bytes==0 && attempts==0);
    link.write=NULL; CHECK(d->job_begin(d,&link,600,0)==NULL); CHECK(!live_count);
}
int main(int argc, char **argv) {
    if (argc>2 || (argc==2 && strcmp(argv[1],"baseline") && strcmp(argv[1],"regressions") && strcmp(argv[1],"faults") && strcmp(argv[1],"progress") && strcmp(argv[1],"replies"))) {
        fprintf(stderr,"usage: capt_host [baseline|regressions|faults|progress|replies]\n"); return 2;
    }
    if (argc==1 || !strcmp(argv[1],"baseline")) baselines();
    if (argc==1 || !strcmp(argv[1],"regressions")) regressions();
    if (argc==1 || !strcmp(argv[1],"faults")) fault_tests();
    if (argc==1 || !strcmp(argv[1],"progress")) progress_tests();
    if (argc==1 || !strcmp(argv[1],"replies")) reply_shape_tests();
    printf("CAPT: %u checks, %u failures\n",checks,failures);
    return failures?1:0;
}

