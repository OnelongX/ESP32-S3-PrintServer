#pragma once
#include <stdint.h>

// Sole owner is the CUPS worker. Each operation takes one DNS snapshot.
typedef struct { uint32_t ip[8]; unsigned count, first; } cloud_routes_t;
typedef struct { uint32_t preferred; unsigned next; } cloud_cursor_t;

static void route_add(cloud_routes_t *r,uint32_t ip){
    if(!ip||r->count>=sizeof r->ip/sizeof r->ip[0])return;
    for(unsigned i=0;i<r->count;i++)if(r->ip[i]==ip)return;
    r->ip[r->count++]=ip;
}
// Keep failed attempts at the front, add a distinct alternate, then resume
// the remaining DNS answers in their original rotation.
static void route_fallback(cloud_routes_t *r,unsigned tried,uint32_t ip){
    if(!ip||tried>=4||tried>r->count)return;
    cloud_routes_t out={0};
    for(unsigned i=0;i<tried;i++)route_add(&out,r->ip[(r->first+i)%r->count]);
    route_add(&out,ip);
    for(unsigned i=tried;i<r->count;i++)route_add(&out,r->ip[(r->first+i)%r->count]);
    *r=out;
}
static void route_start(cloud_routes_t *r,cloud_cursor_t *cursor){
    if(!r->count)return;
    r->first=cursor->next%r->count;
    for(unsigned i=0;i<r->count;i++)
        if(r->ip[i]==cursor->preferred){r->first=i;return;}
    cursor->preferred=0;
}
static uint32_t route_next(const cloud_routes_t *r,cloud_cursor_t *cursor,unsigned attempt){
    if(attempt>=r->count||attempt>=4)return 0;
    unsigned index=(r->first+attempt)%r->count;
    cursor->next=(index+1)%r->count;
    cursor->preferred=0;
    return r->ip[index];
}
