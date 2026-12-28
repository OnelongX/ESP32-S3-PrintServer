// GPL-2.0-or-later. Check the actual page record from the embedded encoder.
#pragma once
#include <stdint.h>
#include <string.h>
static inline uint32_t zjs_word(const uint8_t *p){
 return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}
static inline int web_page_bpp(const uint8_t *data,size_t n){
 size_t off=0;
 while(off+4<=n&&off<512&&memcmp(data+off,"JZJZ",4))off++;
 if(off>=512||off+4+52+172>n)return 0;
 const uint8_t *p=data+off+4;
 if(zjs_word(p)!=52||zjs_word(p+4)!=0)return 0;
 p+=52;
 if(zjs_word(p)!=172||zjs_word(p+4)!=2||zjs_word(p+8)!=13)return 0;
 uint32_t bpp=zjs_word(p+60),width=zjs_word(p+72),height=zjs_word(p+84);
 if(zjs_word(p+56)!=0x100100||zjs_word(p+68)!=0x0c0100||zjs_word(p+80)!=0x0d0100)return 0;
 if(bpp==2&&width==9536&&height==6824)return 2;
 return bpp==1&&width==4960&&height==7016?1:0;
}
