// Optional offline Hi-SCoA comparison against a separately checked-out captdriver.
// Never link the external GPL reference into OnePrint. See docs/lbp3000-offline-print.md.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../components/printers/canon_capt.c"
#include "hiscoa-compress.h"
static unsigned next(unsigned *x) {
    *x ^= *x << 13; *x ^= *x >> 17; *x ^= *x << 5; return *x;
}
int main(void) {
    static unsigned char in[608*70], a[65000], b[65000];
    unsigned exact=0, fill=0, mismatch=0, cases=0;
    for (unsigned stride=592;stride<=608;stride+=16) for (unsigned h=1;h<=70;h++) for (unsigned mode=0;mode<5;mode++) {
        unsigned seed=0x739a128bu;
        for (unsigned i=0;i<stride*h;i++) {
            unsigned col=i%stride, y=i/stride;
            in[i]=mode==0?0:mode==1?255:mode==2?(unsigned char)next(&seed):
                  mode==3?(col>20&&col<45&&y<35?255:0):(unsigned char)(col*7+y*13);
        }
        memset(a,0xa5,sizeof(a)); memset(b,0x3c,sizeof(b));
        size_t na=hiscoa_encode_band(a,sizeof(a),in,stride,h);
        size_t nb=hiscoa_compress_band(b,sizeof(b),in,stride,h,HISCOA_EOB_NORMAL,&hiscoa_default_params);
        cases++;
        if (na==nb && !memcmp(a,b,na)) exact++;
        else if (na+4==nb && !memcmp(a,b,na) && !memcmp(b+na,"\xbc\xbc\xbc\xbc",4)) fill++;
        else { mismatch++; printf("unexpected stride=%u lines=%u mode=%u len=%zu/%zu\n",stride,h,mode,na,nb); }
    }
    printf("Hi-SCoA reference: %u cases, %u exact, %u reference-only trailing padding, %u unexpected\n",cases,exact,fill,mismatch);
    // Pin the observed reference-only padding differences as well as the payload.
    return cases != 700 || exact != 673 || fill != 27 || mismatch != 0;
}
