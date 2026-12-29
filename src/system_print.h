// Single-use, in-memory authorization. The caller holds the offer lock.
// Compare the TCP peer, never Host, forwarded headers or IPP user names.
#include <netinet/in.h>
#define SYSTEM_ON "application/x-oneprint-system-on"
#define SYSTEM_OFF "application/x-oneprint-system-off"
#define SYSTEM_MAX (30u * 1024 * 1024)
typedef struct {
    bool supported;
    uint32_t serial;
    uint64_t until;
    struct sockaddr_storage peer;
} system_grant_t;

static bool system_peer(airprint_http_t *h, struct sockaddr_storage *addr)
{
    memset(addr,0,sizeof *addr);
    return airprint_http_peer_sockaddr(h,addr) &&
           (addr->ss_family==AF_INET || addr->ss_family==AF_INET6);
}

static bool system_owner(const system_grant_t *g,airprint_http_t *h)
{
    struct sockaddr_storage addr;
    if(!system_peer(h,&addr)||addr.ss_family!=g->peer.ss_family)return false;
    if(addr.ss_family==AF_INET)
        return ((struct sockaddr_in *)&addr)->sin_addr.s_addr==
               ((const struct sockaddr_in *)&g->peer)->sin_addr.s_addr;
    const struct sockaddr_in6 *a=(const struct sockaddr_in6 *)&addr;
    const struct sockaddr_in6 *b=(const struct sockaddr_in6 *)&g->peer;
    return a->sin6_scope_id==b->sin6_scope_id&&!memcmp(&a->sin6_addr,&b->sin6_addr,sizeof a->sin6_addr);
}

static bool system_available(const system_grant_t *g,airprint_http_t *h,uint64_t now)
{
    struct sockaddr_storage addr;
    return g->supported && (g->until>now ? system_owner(g,h) : system_peer(h,&addr));
}

static bool system_set(system_grant_t *g,airprint_http_t *h,uint64_t now,bool on)
{
    static uint32_t next;
    if(!system_available(g,h,now))return false;
    if(on){
        if(g->until>now||!system_peer(h,&g->peer))return false;
        if(++next==UINT32_MAX)next=1;
        g->serial=next;
    }
    g->until=on?now+300:0;
    return true;
}

static uint32_t system_serial(const system_grant_t *g,airprint_http_t *h,uint64_t now)
{
    return g->until>now && g->supported && system_owner(g,h)?g->serial:UINT32_MAX;
}

// Forward bounded blocks. Never allocate a page-sized upload on the bridge.
// For chunked requests, only sign after the terminating chunk, including
// when exactly SYSTEM_MAX bytes have arrived.
typedef struct {
    airprint_http_t *http;
    const char *format;
    int64_t length;
    size_t sent;
    bool eof;
} system_input_t;

static int system_read(system_input_t *in,unsigned char *dst,size_t capacity)
{
    if(in->eof)return 0;
    size_t limit=in->length<0?SYSTEM_MAX:(size_t)in->length;
    if(limit>SYSTEM_MAX || in->sent>limit)return -1;
    if(in->sent==limit){
        unsigned char extra;
        if(in->length<0 && airprint_http_read_some(in->http,&extra,1)!=0)return -1;
        in->eof=true;
        return 0;
    }
    if(capacity>limit-in->sent)capacity=limit-in->sent;
    if(!capacity)return -1;
    size_t used=0;
    while(used<capacity){
        int n=airprint_http_read_some(in->http,dst+used,capacity-used);
        if(n<0)return -1;
        if(!n){
            if(in->length>=0||in->sent+used<44)return -1;
            in->eof=true;
            break;
        }
        used+=n;
    }
    if(!in->sent && in->format){
        bool any=!strcmp(in->format,"application/octet-stream");
        if(used<44 || !(((any||!strcmp(in->format,"image/urf"))&&!memcmp(dst,"UNIRAST\0",8)) ||
                        ((any||!strcmp(in->format,"image/pwg-raster"))&&!memcmp(dst,"RaS2",4))))return -1;
    }
    in->sent+=used;
    if(in->length>=0 && in->sent==limit)in->eof=true;
    return (int)used;
}
