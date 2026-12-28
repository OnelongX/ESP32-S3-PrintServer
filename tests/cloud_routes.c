#include <assert.h>
#include <stdio.h>
#include "../main/cloud_routes.h"

int main(void){
    cloud_cursor_t cursor={0};
    cloud_routes_t r={0};
    route_start(&r,&cursor);
    assert(!route_next(&r,&cursor,0));
    route_add(&r,0);
    route_add(&r,1);
    route_add(&r,1);
    route_start(&r,&cursor);
    assert(route_next(&r,&cursor,0)==1);
    assert(!route_next(&r,&cursor,1));
    for(unsigned i=2;i<=9;i++)route_add(&r,i);
    assert(r.count==8);
    for(unsigned round=0;round<2;round++){
        route_start(&r,&cursor);
        for(unsigned i=0;i<4;i++)assert(route_next(&r,&cursor,i)==round*4+i+1);
        assert(!route_next(&r,&cursor,4));
    }
    cursor.preferred=7;
    cloud_routes_t changed={.ip={5,6,7,8},.count=4};
    route_start(&changed,&cursor);
    assert(route_next(&changed,&cursor,0)==7);
    assert(route_next(&changed,&cursor,1)==8);
    assert(route_next(&changed,&cursor,2)==5);
    cursor.preferred=3;
    route_start(&changed,&cursor);
    assert(!cursor.preferred);
    assert(route_next(&changed,&cursor,0)==6);
    route_fallback(&changed,1,42);
    assert(changed.count==5&&changed.ip[0]==6&&changed.ip[1]==42&&changed.ip[2]==7);
    route_fallback(&changed,1,6);
    assert(changed.count==5&&changed.ip[1]==42);
    route_fallback(&r,1,42);
    assert(r.count==8&&route_next(&r,&cursor,1)==42);
    puts("DNS fallback, deduplication, rotation, retry limit and preferred edge OK");
}
