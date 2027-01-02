// Synthetic rows only. Exercise the actual ESP32 decoder and RAM lease.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int64_t now;
static bool oom;
#define esp_timer_get_time() now
#define heap_caps_malloc(size, flags) (oom ? NULL : malloc(size))
#define erase(p, n) memset(p, 0, n)
#include "../src/cloud_scan_cache.inc"

static char wire[8192], expected[8192];
static void sample(unsigned width,unsigned revision) {
    char *p=wire+sprintf(wire,"qr1 %u",revision);
    char *q=expected+sprintf(expected,"{\"permanent\":true,\"revision\":%u,\"model\":\"Test\",\"rows\":[",revision);
    for(unsigned i=0;i<width;i++){
        *p++='\n';
        if(i)*q++=',';
        *q++='"';
        for(unsigned j=0;j<width;j++)*p++=*q++=(i+j)%2?'1':'0';
        *q++='"';
    }
    *p=0;
    strcpy(q,"]}");
}

int main(void) {
    assert(!scan_known(1));
    assert(!scan_update(NULL,1,"Test"));
    assert(!scan_update("qr1 1",1,"Test"));
    assert(!scan_update("qr1 0",1,"Test"));
    assert(!scan_update("qr1 1000000000",1,"Test"));
    assert(!scan_update("qr1 1\n101",1,"Test"));
    for(unsigned width=21;width<=80;width+=4){
        sample(width,1);
        assert(scan_update(wire,1,"Test"));
        assert(!strcmp(scan_cache.json,expected));
        assert(scan_known(1)==1);
        wire[strlen(wire)-1]='2';
        assert(!scan_update(wire,1,"Test"));
        wire[strlen(wire)-1]=0;
        assert(!scan_update(wire,1,"Test"));
    }
    sample(22,1);
    assert(!scan_update(wire,1,"Test"));
    sample(37,2);
    assert(scan_update(wire,1,"Test")&&!strcmp(scan_cache.json,expected));
    assert(!scan_update("qr1 1",1,"Test"));
    now=59000000;
    char *json=scan_cache.json;
    assert(scan_update("qr1 2",1,"Test")&&scan_cache.json==json);
    now+=59000000;
    assert(scan_known(1)==2);
    now+=1000000;
    assert(!scan_update("qr1 2",1,"Test")&&!scan_cache.json);
    assert(scan_update(wire,1,"Test"));
    assert(!scan_known(2)&&!scan_cache.json);
    assert(scan_update(wire,2,"Test"));
    oom=true;
    sample(37,3);
    assert(!scan_update(wire,2,"Test")&&!scan_known(2));
    scan_forget();
    puts("cloud_scan_cache_host OK");
}
