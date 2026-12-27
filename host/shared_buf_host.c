#include "shared_buf.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>

static int blocks;
static uint8_t *allocate(size_t want, size_t *got, void *ctx) {
    (void)ctx;
    if (want > 256) return NULL;
    *got = want ? want : 256;
    if (want == 42) --*got;
    uint8_t *p = malloc(*got);
    assert(p);
    ++blocks;
    return p;
}
static void release(uint8_t *p, void *ctx) {
    (void)ctx;
    --blocks;
    free(p);
}
int main(void) {
    size_t n;
    uint8_t fixed[128];
    sbuf_init(fixed,sizeof fixed);
    assert(!sbuf_acquire_sized(SBUF_NONE,10,&n));
    assert(!sbuf_acquire_sized(SBUF_PRINT,129,&n) && !n);
    assert(sbuf_acquire_sized(SBUF_PRINT,100,&n)==fixed && n==100);
    sbuf_release(SBUF_PRINT,101);
    assert(!sbuf_content(SBUF_PRINT));
    assert(!sbuf_drop_kept() && sbuf_size()==128);
    sbuf_set_allocator(allocate,release,NULL);
    for (int k=0;k<500;k++) {
        assert(!sbuf_acquire_sized(SBUF_PRINT,42,&n) && !blocks);
        assert(!sbuf_acquire_sized(SBUF_PRINT,257,&n) && !blocks);
        assert(sbuf_acquire(SBUF_SCAN,&n) && n==256);
        assert(!sbuf_acquire_sized(SBUF_PRINT,128,&n));
        sbuf_release(SBUF_SCAN,220);
        assert(sbuf_read_begin(SBUF_SCAN,&n) && n==220);
        assert(!sbuf_acquire_sized(SBUF_PRINT,128,&n) && !sbuf_drop_kept());
        sbuf_read_end();
        assert(sbuf_acquire_sized(SBUF_PRINT,128,&n) && n==128 && blocks==1);
        sbuf_release(SBUF_PRINT,0);
        assert(!blocks && !sbuf_size());
    }
    puts("PASS shared buffer: limits, allocation failure, scan readers, 500 release cycles");
}
