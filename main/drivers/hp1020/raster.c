// GPL-2.0-or-later. Based on encode.js, hp1020-macos-driver and JBIG-KIT.
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdatomic.h>
#include "raster.h"
#include "jbig_ar.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define LARGE(n) heap_caps_malloc(n,MALLOC_CAP_SPIRAM)
#else
#define LARGE(n) malloc(n)
#endif
#define CAP (5600*1024)
#define HD_WIDTH 9536
#define HD_HEIGHT 6824
#define HD_LEFT 192
#define HD_TOP 192
#define HD_STRIDE 1200
typedef uint8_t U;
extern void encode_zero_run(struct jbg_arenc_state*,unsigned);
typedef struct {
 struct jbg_arenc_state s;
 U *buf, lines[2][HD_STRIDE], head[1796];
 int pos,start,y,width,height,stride,bpp;
 bool old, overflow;
#ifdef ESP_PLATFORM
 int64_t next_yield;
#endif
} Page;
static atomic_uint last_page[3];

void hp_ipp_raster_metrics(unsigned values[3]){
 for(int i=0;i<3;i++)values[i]=atomic_load(&last_page[i]);
}

static void output(int b,void *arg){
 Page *p=arg;
 if(p->pos<CAP)p->buf[p->pos++]=b;
 else p->overflow=true;
}
static void line(Page *p){
 int y=p->y++;
 U *a=p->lines[y&1],*b=p->lines[!(y&1)];
 if(!(y%128)){p->start=p->pos;arith_encode_init(&p->s,y!=0);}
 bool same=!memcmp(a,b,p->stride);
 arith_encode(&p->s,405,same==p->old);p->old=same;
 if(!same){
  unsigned zeros=0;
  uint32_t l=0,u=b[0]<<8;
  for(int k=0;k<p->stride;k++){
   // Keep the next-row context intact when skipping four blank bytes.
   if(k+4<p->stride&&!(l&0xfff)&&!(u&0x7ffc0)){
    uint32_t current,next;
    memcpy(&current,a+k,sizeof current);
    memcpy(&next,b+k+1,sizeof next);
    if(!(current|next)){
     zeros+=32;
     l=u=0;
     k+=3;
     continue;
    }
   }
   l|=a[k];if(k+1<p->stride)u|=b[k+1];
   // Only these bits can affect current pixels or contexts in the next 8 shifts.
   if(!(l&0xfff)&&!(u&0x7ffc0)){
    zeros+=8;l<<=8;u<<=8;continue;
   }
   if(zeros){encode_zero_run(&p->s,zeros);zeros=0;}
   for(int i=0;i<8;i++){
    l<<=1;u<<=1;arith_encode(&p->s,((u>>10)&1008)|((l>>9)&15),(l>>8)&1);
   }
  }
  if(zeros)encode_zero_run(&p->s,zeros);
 }
 if(p->y%128==0||p->y==p->height){
  arith_encode_flush(&p->s);
  if(p->pos>=CAP)return;
  while(p->pos>p->start&&!p->buf[p->pos-1])p->pos--;
  if(p->pos>p->start&&p->buf[p->pos-1]==255)output(0,p);
  output(255,p);output(2,p);
 }
#ifdef ESP_PLATFORM
 if(!(y%32)){
  int64_t now=esp_timer_get_time();
  if(now>=p->next_yield){
   p->next_yield=now+50000;
   vTaskDelay(1);
  }
 }
#endif
}
static uint32_t get(const U *b){return (uint32_t)b[0]<<24|b[1]<<16|b[2]<<8|b[3];}
static U *word(U *b,uint32_t v){*b++=v>>24;*b++=v>>16;*b++=v>>8;*b++=v;return b;}
static U *record(U *b,int t,int size,int n,const int *a){
 b=word(word(word(word(b,16+12*n+size),t),n),(n*12<<16)|0x5a5a);
 while(n--){b=word(word(word(b,12),(a[0]<<16)|256),a[1]);a+=2;}
 return b;
}
#define UEL "\033%-12345X"
static int finish(Page *p){
 if(p->overflow)return 0;
 static const char intro[]=UEL "@PJL JOB\n@PJL SET JAMRECOVERY=OFF\n@PJL SET DENSITY=3\n@PJL SET ECONOMODE=OFF\n@PJL SET RET=MEDIUM\n@PJL INFO STATUS\n@PJL USTATUS DEVICE = ON\n@PJL USTATUS JOB = ON\n@PJL USTATUS PAGE = ON\n@PJL USTATUS TIMED = 30\n@PJL SET JOBATTR=\"JobAttr4=20000101000000\"\0" UEL "JZJZ";
 static const char end[]=UEL "@PJL EOJ\n" UEL;
 U *h=p->head,*b=p->buf;
 memcpy(h,intro,sizeof intro-1);h+=sizeof intro-1;
 int w=p->width,r=p->height,bpp=p->bpp?p->bpp:1;
 h=record(h,0,0,3,(int[]){1,0,2,1,0,0});
 h=record(h,2,0,13,(int[]){23,0,17,w/bpp,18,r,16,bpp,12,w,13,r,7,1,8,600,9,600,5,7,4,1,3,9,6,1});
 h=record(h,4,20,0,NULL);
 h=word(word(word(word(word(h,256),p->stride*8),r),128),0x035c);
 int off=h-p->head,n=p->pos,m=(n+65535)/65536,pad=16+((-n)&3);
 int last=off+n+16*m;
 if(last+pad+48+sizeof end>CAP)return 0;
 for(int i=m-1;i>=0;i--){
  int start=i*65536,len=i==m-1?n-start:65536;
  U *q=b+off+start+16*i;
  memmove(q+16,b+start,len);record(q,5,len+(i==m-1?pad:0),0,NULL);
 }
 memcpy(b,p->head,off);memset(b+last,0,pad);
 h=b+last+pad;
 h=record(record(record(h,6,0,0,NULL),3,0,0,NULL),1,0,0,NULL);
 memcpy(h,end,sizeof end-1);return h-b+sizeof end-1;
}
typedef int (*Reader)(void *, U *, int);
typedef struct {
 Reader read;
 void *context;
 U buffer[8192];
 unsigned next, end;
} Input;

typedef struct {
 Input input;
 U data[9928 * 3];
 U gray[HD_WIDTH], previous[HD_WIDTH];
 U pattern[4][HD_STRIDE];
} Decode;

static int read_exact(Input *in, U *dst, unsigned count){
 unsigned remaining=count;
 while(remaining){
  if(in->next==in->end){
   int got=in->read(in->context,in->buffer,sizeof(in->buffer));
   if(got<=0)return !got&&remaining==count?0:-1;
   in->next=0;
   in->end=(unsigned)got;
  }
  unsigned take=in->end-in->next;
  if(take>remaining)take=remaining;
  memcpy(dst,in->buffer+in->next,take);
  dst+=take;
  remaining-=take;
  in->next+=take;
 }
 return 1;
}

typedef struct {
 unsigned width, height, dpi, bits, unit, bytes;
 bool inverted;
} Geometry;

static bool geometry(Page *p, Geometry *g, bool apple, bool hd){
 const U *h=p->head;
 *g=(Geometry){
  .width=get(h+(apple?12:372)), .height=get(h+(apple?16:376)),
  .dpi=get(h+(apple?20:276)), .bits=apple?h[0]:get(h+388)
 };
 if(g->dpi!=300&&(!hd||(g->dpi!=600&&g->dpi!=1200)))return false;
 unsigned scale=g->dpi/300;
 if(g->width<2479*scale||g->width>2482*scale||
    g->height<3506*scale||g->height>3509*scale)return false;
 unsigned cs=apple?h[1]:get(h+400);
 g->inverted=!apple&&cs==3;
 if(g->bits==24){
  if(cs!=1&&(apple||cs!=19))return false;
 }else if((g->bits!=8&&g->bits!=1)||(cs!=0&&!g->inverted&&(apple||cs!=18)))return false;
 g->unit=(g->bits+7)/8;
 g->bytes=(g->width*g->bits+7)/8;
 if(!apple&&(get(h+280)!=g->dpi||get(h+396)||get(h+392)!=g->bytes||
             get(h+384)!=(g->bits==1?1:8)))return false;

 bool high=g->dpi==1200;
 p->width=high?HD_WIDTH:4960;
 p->height=high?HD_HEIGHT:7016;
 p->stride=high?HD_STRIDE:624;
 p->bpp=high?2:1;
 return true;
}

static bool read_row(Decode *d, const Geometry *g){
 for(unsigned pos=0;pos<g->bytes;){
  U spec;
  if(read_exact(&d->input,&spec,1)!=1)return false;
  if(spec==128){
   memset(d->data+pos,g->inverted?0:255,g->bytes-pos);
   return true;
  }
  unsigned size=(spec<128?spec+1:257-spec)*g->unit;
  if(size>g->bytes-pos||read_exact(&d->input,d->data+pos,spec<128?g->unit:size)!=1)
   return false;
  if(spec<128){
   if(g->unit==1)memset(d->data+pos,d->data[pos],size);
   else for(unsigned i=g->unit;i<size;i+=g->unit)
    memcpy(d->data+pos+i,d->data+pos,g->unit);
  }
  pos+=size;
 }
 return true;
}

static void gray_row(Decode *d, const Geometry *g, unsigned left, unsigned width){
 unsigned count=g->width-left;
 if(count>width)count=width;
 if(g->bits==8&&!g->inverted)memcpy(d->gray,d->data+left,count);
 else for(unsigned i=0;i<count;i++){
  unsigned x=i+left;
  unsigned tone;
  if(g->bits==8)tone=d->data[x];
  else if(g->bits==1)tone=(d->data[x/8]&(0x80>>(x%8)))?255:0;
  else {
   const U *rgb=d->data+x*3;
   tone=(77*rgb[0]+150*rgb[1]+29*rgb[2])>>8;
  }
  d->gray[i]=g->inverted?255-tone:tone;
 }
 memset(d->gray+count,255,width-count);
}

static void dither(U *dst, const U *src, unsigned width, unsigned phase, bool double_width){
 static const U thresholds[4][4]={{8,136,40,168},{200,72,232,104},
                                  {56,184,24,152},{248,120,216,88}};
 const U *t=thresholds[phase];
 for(unsigned x=0;x<width;x+=8){
  unsigned packed=0;
  if(!double_width){
   uint64_t block;
   memcpy(&block,src+x,sizeof block);
   if(!block){dst[x/8]=255;continue;}
   if(block==UINT64_MAX){dst[x/8]=0;continue;}
  }
  for(unsigned i=0;i<8;i++){
   unsigned px=x+i;
   unsigned threshold=px&3;
   if(double_width){px/=2;threshold=(px%2)*2+(i%2);}
   packed=(packed<<1)|(src[px]<t[threshold]);
  }
  dst[x/8]=(U)packed;
 }
}

static void add_rows(Page *p, Decode *d, const U *gray, unsigned count, bool double_width){
 unsigned initialized=0;
 while(count--&&p->y<p->height&&!p->overflow){
  unsigned phase=p->y&3;
  U *row=d->pattern[phase];
  if(!(initialized&(1u<<phase))){
   memset(row+p->width/8,0,p->stride-p->width/8);
   dither(row,gray,p->width,phase,double_width);
   initialized|=1u<<phase;
  }
  memcpy(p->lines[p->y&1],row,p->stride);
  line(p);
 }
}

static bool page(Page *p, Decode *d, const Geometry *g){
 bool high=g->dpi==1200, doubled=g->dpi==300;
 unsigned top=high?HD_TOP:0;
 unsigned bottom=high?HD_TOP+2*HD_HEIGHT:(unsigned)p->height/(doubled?2:1);
 bool have_previous=false;
 for(unsigned y=0;y<g->height&&!p->overflow;){
  U repeats;
  if(read_exact(&d->input,&repeats,1)!=1||repeats>=g->height-y||!read_row(d,g))
   return false;
  unsigned end=y+repeats+1;
  unsigned from=y<top?top:y, to=end>bottom?bottom:end;
  y=end;
  if(from>=to)continue;
  gray_row(d,g,high?HD_LEFT:0,p->width/(doubled?2:1));
  if(!high){add_rows(p,d,d->gray,(to-from)*(doubled?2:1),doubled);continue;}
  unsigned rows=to-from;
  if(have_previous){
   for(unsigned x=0;x<HD_WIDTH;x++){
    unsigned a=d->previous[x],b=d->gray[x];
    // Preserve isolated dark strokes against white and average intermediate tones.
    d->previous[x]=(a<48&&b>=235)?a:(b<48&&a>=235)?b:(a+b+1)/2;
   }
   add_rows(p,d,d->previous,1,false);
   rows--;
  }
  if(rows>=2)add_rows(p,d,d->gray,rows/2,false);
  have_previous=rows%2;
  if(have_previous)memcpy(d->previous,d->gray,HD_WIDTH);
 }
 memset(d->gray,255,p->width/(doubled?2:1));
 add_rows(p,d,d->gray,p->height-p->y,doubled);
 return !p->overflow;
}

static Page *alloc_page(void){
#ifdef ESP_PLATFORM
 Page *hot=heap_caps_calloc(1,sizeof(Page),MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
 if(hot)return hot;
 return heap_caps_calloc(1,sizeof(Page),MALLOC_CAP_SPIRAM);
#else
 return calloc(1,sizeof(Page));
#endif
}

int raster(void *context, Reader reader, bool (*emit)(U *,size_t), bool (*drain)(void), bool hd){
 Decode *d=LARGE(sizeof(Decode));
 Page *p=alloc_page();
 int result=-2;
 if(!p||!d)goto done;
 d->input.context=context;
 d->input.read=reader;
 d->input.next=d->input.end=0;

 result=-1;
 U sig[12];
 if(read_exact(&d->input,sig,4)!=1)goto done;
 bool apple=!memcmp(sig,"UNIR",4);
 unsigned count=0;
 if(apple){
  if(read_exact(&d->input,sig+4,8)!=1||memcmp(sig,"UNIRAST\0",8))goto done;
  count=get(sig+8);
  if(count>100)goto done;
 }else if(memcmp(sig,"RaS2",4))goto done;
 for(unsigned i=0;;i++){
  int got=read_exact(&d->input,p->head,apple?32:1796);
  if(!got){if(i&&(!count||i==count))result=(int)i;break;}
  if(got<0||i>=100||(count&&i>=count))break;
  Geometry g;
  if(!geometry(p,&g,apple,hd))break;
  p->pos=p->start=p->y=0;
  p->old=p->overflow=false;
#ifdef ESP_PLATFORM
  p->next_yield=esp_timer_get_time()+50000;
#endif
  memset(p->lines,0,sizeof p->lines);
  p->s.file=p;
  p->s.byte_out=output;
  U *encoded=p->buf=LARGE(CAP);
  if(!encoded&&drain&&drain())encoded=p->buf=LARGE(CAP);
  if(!encoded){result=-2;break;}
  int bytes=page(p,d,&g)?finish(p):0;
  if(!bytes){free(encoded);break;}
#ifdef ESP_PLATFORM
  if(drain){
   U *smaller=heap_caps_realloc(encoded,bytes,MALLOC_CAP_SPIRAM);
   if(smaller)encoded=smaller;
  }
#endif
  if(!emit(encoded,bytes)){result=-2;break;}
  atomic_store(&last_page[0],g.dpi);
  atomic_store(&last_page[1],p->bpp);
  atomic_store(&last_page[2],(unsigned)bytes);
 }
done:
 free(p);
 free(d);
 return result;
}
