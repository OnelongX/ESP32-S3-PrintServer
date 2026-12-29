// Strict bounded JSON subset: no escapes, floating values, unknown or repeated keys.
// V1 fields are ASCII identifiers, canonical base64/hex/URLs and unsigned integers.
#include "printer_fw_manifest.h"
#include <stdio.h>
#include <string.h>

typedef struct { const char *p,*end; } cursor_t;
typedef struct { const char *p; size_t n; } str_t;
static void ws(cursor_t *c) { while(c->p<c->end && strchr(" \t\r\n",*c->p) && *c->p) c->p++; }
static bool take(cursor_t *c,char ch) { ws(c); if(c->p==c->end || *c->p!=ch) return false; c->p++; return true; }
static bool text(cursor_t *c,str_t *s)
{
    if(!take(c,'"')) return false;
    s->p=c->p;
    while(c->p<c->end && *c->p!='"') {
        unsigned char b=(unsigned char)*c->p++;
        if(b<32 || b>=127 || b=='\\') return false;
    }
    if(c->p==c->end) return false;
    s->n=(size_t)(c->p++-s->p);
    return true;
}
static bool equal(str_t s,const char *p) { return strlen(p)==s.n && !memcmp(s.p,p,s.n); }
static bool number(cursor_t *c,uint64_t *n)
{
    ws(c);
    const char *start=c->p;
    *n=0;
    while(c->p<c->end && *c->p>='0' && *c->p<='9') {
        unsigned d=(unsigned)(*c->p++-'0');
        if(*n>(UINT64_MAX-d)/10u) return false;
        *n=*n*10u+d;
    }
    return c->p>start && (*start!='0' || c->p==start+1);
}
static int field(cursor_t *c,const char *const *keys,unsigned count,unsigned *seen)
{
    str_t key;
    if(!text(c,&key) || !take(c,':')) return -1;
    for(unsigned i=0;i<count;i++) if(equal(key,keys[i])) {
        if(*seen&(1u<<i)) return -1;
        *seen|=1u<<i;
        return (int)i;
    }
    return -1;
}
static int b64(unsigned char c)
{
    if(c>='A' && c<='Z') return c-'A';
    if(c>='a' && c<='z') return c-'a'+26;
    if(c>='0' && c<='9') return c-'0'+52;
    return c=='+'?62:c=='/'?63:-1;
}
static bool decode(str_t s,uint8_t *out,size_t cap,size_t *n)
{
    *n=0;
    if(!s.n || s.n%4) return false;
    for(size_t i=0;i<s.n;i+=4) {
        const char *p=s.p+i;
        int a=b64(p[0]),b=b64(p[1]),c=b64(p[2]),d=b64(p[3]);
        if(a<0 || b<0 || *n>=cap) return false;
        out[(*n)++]=(uint8_t)(a*4+b/16);
        if(c<0) return i+4==s.n && p[2]=='=' && p[3]=='=' && !(b&15);
        if(*n>=cap) return false;
        out[(*n)++]=(uint8_t)(b*16+c/4);
        if(d<0) return i+4==s.n && p[3]=='=' && !(c&3);
        if(*n>=cap) return false;
        out[(*n)++]=(uint8_t)(c*64+d);
    }
    return true;
}
bool printer_fw_manifest_envelope(const char *json,size_t n,printer_fw_envelope_t *out)
{
    if(!json || !out || n>PFW_WIRE_LIMIT) return false;
    memset(out,0,sizeof *out);
    cursor_t c={json,json+n};
    unsigned seen=0;
    static const char *const keys[]={"key_id","payload","signature"};
    if(!take(&c,'{')) return false;
    do {
        int f=field(&c,keys,3,&seen);
        str_t s;
        if(f<0 || !text(&c,&s)) return false;
        if(f==0) {
            if(!equal(s,"oneprint-v1")) return false;
            memcpy(out->key,s.p,s.n);
        } else if(f==1) {
            if(!decode(s,out->data,sizeof out->data,&out->length)) return false;
        } else {
            size_t len;
            if(!decode(s,out->signature,sizeof out->signature,&len) || len!=sizeof out->signature) return false;
        }
    } while(take(&c,','));
    if(seen!=7 || !take(&c,'}')) return false;
    ws(&c);
    return c.p==c.end;
}
static bool artifact(cursor_t *c,const printer_fw_profile_t *p,char url[128])
{
    ws(c);
    if(c->end-c->p>=4 && !memcmp(c->p,"null",4)) { c->p+=4; return true; }
    if(!take(c,'{')) return false;
    // Older signed V1 manifests pin the same private path on the website.
    // Accept only these two exact origins, always fetch via the device API.
    char sha[65], exact[128], legacy[128];
    for(size_t i=0;i<32;i++) snprintf(sha+2*i,3,"%02x",p->sha256[i]);
    _Static_assert(sizeof(PFW_DEVICE_ADAPTER_ROOT "/firmware/v1/.dl")+64 <= sizeof exact, "private URL too long");
    snprintf(exact,sizeof exact,PFW_DEVICE_ADAPTER_ROOT "/firmware/v1/%s.dl",sha);
    snprintf(legacy,sizeof legacy,"https://oneprint.cloud/api/v1/device/firmware/v1/%s.dl",sha);
    static const char *const keys[]={"url","size","sha256"};
    unsigned seen=0;
    do {
        int f=field(c,keys,3,&seen);
        if(f<0) return false;
        if(f==1) {
            uint64_t len;
            if(!number(c,&len) || len!=p->length) return false;
        } else {
            str_t s;
            if(!text(c,&s)) return false;
            if(f==0 ? (!equal(s,exact) && !equal(s,legacy)) : !equal(s,sha)) return false;
        }
    } while(take(c,','));
    if(seen!=7 || !take(c,'}')) return false;
    strcpy(url,exact);
    return true;
}
bool printer_fw_manifest_payload(const char *json,size_t n,const printer_fw_profile_t *p,
                                 uint64_t now,printer_fw_manifest_t *out)
{
    if(!p || p!=printer_fw_profile(0x03f0,p->pid) || !json || !out || n>PFW_MANIFEST_LIMIT) return false;
    printer_fw_manifest_t m={0};
    cursor_t c={json,json+n};
    unsigned seen=0;
    uint64_t start=0;
    char pid[5];
    snprintf(pid,sizeof pid,"%04x",p->pid);
    static const char *const keys[]={"schema","revision","not_before","expires_at","vid","pid","artifact"};
    if(!take(&c,'{')) return false;
    do {
        int f=field(&c,keys,7,&seen);
        if(f<0) return false;
        if(f<4) {
            uint64_t v;
            if(!number(&c,&v) || !v) return false;
            if(f==0 && v!=1) return false;
            if(f==1) { if(v>UINT32_MAX) return false; m.revision=(uint32_t)v; }
            if(f==2) start=v;
            if(f==3) m.expires=v;
        } else if(f<6) {
            str_t s;
            if(!text(&c,&s) || !equal(s,f==4?"03f0":pid)) return false;
        } else if(!artifact(&c,p,m.url)) return false;
    } while(take(&c,','));
    if(seen!=127 || !take(&c,'}') || start>now || now>=m.expires || m.expires>UINT64_C(4102444800)) return false;
    ws(&c);
    if(c.p!=c.end) return false;
    *out=m;
    return true;
}
