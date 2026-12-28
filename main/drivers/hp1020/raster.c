// OnePrintHP 2026-12-29: integrated GPL encoder from whuib/ESP32-PrintBridge 9a22c91 (see NOTICE.md).
// GPL-2.0-or-later. Based on encode.js, hp1020-macos-driver and JBIG-KIT.
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include "jbig_ar.h"
#include "raster.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#define LARGE(n) heap_caps_malloc(n,MALLOC_CAP_SPIRAM)
#define LARGE_ZERO(n) heap_caps_calloc(1,n,MALLOC_CAP_SPIRAM)
static inline void *alloc_fast(size_t n){
 void *p=heap_caps_calloc(1,n,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
 return p?p:heap_caps_calloc(1,n,MALLOC_CAP_SPIRAM);
}
extern bool printer_wait_idle(void);
#else
#define LARGE(n) malloc(n)
#define LARGE_ZERO(n) calloc(1,n)
static inline void *alloc_fast(size_t n){return calloc(1,n);}
#endif
#define CAP (5600*1024)
#define A4_WIDTH 4960
#define A4_HEIGHT 7016
#define MAX_WIDTH (A4_WIDTH+4)
// Match OpenPrinting foo2zjs-wrapper A4 model 1 (-z1 -P -L0 -u192x96 -l192x96):
// clip the 4.064 mm physical unprintable border for native 1200x600 dpi output.
#define HD_CLIP_X 192
#define HD_CLIP_Y 192
#define HD_WIDTH 9536
#define HD_HEIGHT 6824
#define HD_STRIDE 1200
#define RBUF_CAP 8192
#define RING_SLOTS 128
#define RING_MASK (RING_SLOTS-1)
typedef uint8_t U;
// Core JBIG encoder state; kept compact (~8.4 KiB) so it fits in internal SRAM
// while remaining directly usable by host unit tests (tests/large.c, golden.c).
typedef struct {
 struct jbg_arenc_state s;
 U *buf;
 _Alignas(4) U lines[2][HD_STRIDE];
 U head[1796];
 int pos,start,y,width,height,stride,bpp,in_dpi;
 bool old,nonblank_prev;
 uint8_t dirty_mask;
#ifdef ESP_PLATFORM
 int64_t last_yield_us;
#endif
} Page;
static void output(int b,void *arg){
 Page *p=arg;
 if(p->pos<CAP)p->buf[p->pos++]=b;
}
static void line_core(Page *p,bool is_blank){
 int y=p->y++;
#ifdef ESP_PLATFORM
 if(!(y&63)){
  int64_t now=esp_timer_get_time();
  if(now-p->last_yield_us>=50000){vTaskDelay(1);p->last_yield_us=esp_timer_get_time();}
 }
#endif
 if(p->pos>=CAP)return;
 int cur=y&1,prv=cur^1;
 U *a=p->lines[cur],*b=p->lines[prv];
 if(!(y%128)){p->start=p->pos;arith_encode_init(&p->s,y!=0);}
 bool same;
 if(is_blank){
  same=!p->nonblank_prev;
  if(!same){
   if(p->dirty_mask&(1u<<cur)){memset(a,0,p->stride);p->dirty_mask&=(uint8_t)~(1u<<cur);}
   jbig_encode_line(&p->s,a,b,p->stride,0==p->old,1,p->buf,&p->pos,CAP);
  }else{
   jbig_encode_line(&p->s,a,b,p->stride,1==p->old,0,p->buf,&p->pos,CAP);
  }
  p->old=same;
  p->nonblank_prev=false;
 }else{
  bool prev_nonblank=p->nonblank_prev;
  if(!prev_nonblank&&(p->dirty_mask&(1u<<prv))){
   memset(b,0,p->stride);p->dirty_mask&=(uint8_t)~(1u<<prv);
  }
  p->dirty_mask|=(uint8_t)(1u<<cur);
  same=!memcmp(a,b,p->stride);
  jbig_encode_line(&p->s,a,b,p->stride,same==p->old,!same,p->buf,&p->pos,CAP);
  p->old=same;
  p->nonblank_prev=prev_nonblank||!same;
 }
 if(p->y%128==0||p->y==p->height){
  arith_encode_flush(&p->s);
  if(p->pos>=CAP)return;
  while(p->pos>p->start&&!p->buf[p->pos-1])p->pos--;
  if(p->pos>p->start&&p->buf[p->pos-1]==255)output(0,p);
  output(255,p);output(2,p);
 }
}
static __attribute__((unused)) void line(Page *p){line_core(p,false);}
static uint32_t get(const U *b){return (uint32_t)b[0]<<24|b[1]<<16|b[2]<<8|b[3];}
static U *word(U *b,uint32_t v){*b++=v>>24;*b++=v>>16;*b++=v>>8;*b++=v;return b;}
static U *record(U *b,int t,int size,int n,const int *a){
 b=word(word(word(word(b,16+12*n+size),t),n),(n*12<<16)|0x5a5a);
 while(n--){b=word(word(word(b,12),(a[0]<<16)|256),a[1]);a+=2;}
 return b;
}
#define UEL "\033%-12345X"
static int finish(Page *p){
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
typedef int (*Reader)(void*,U*,int);
typedef struct {
 void *ctx;
 Reader read;
 U buf[RBUF_CAP];
 int at,end;
} BufRead;
static int br_fill(BufRead *br){
 br->at=0;
 int n=br->read(br->ctx,br->buf,RBUF_CAP);
 br->end=n>0?n:0;
 return n;
}
static inline int br_get(BufRead *br){
 if(br->at<br->end)return br->buf[br->at++];
 return br_fill(br)>0?br->buf[br->at++]:-1;
}
// Returns 1 on exact n bytes, 0 on clean EOF at byte 0, -1 on error/short EOF.
static int br_read(BufRead *br,U *dst,int n){
 int left=n;
 while(left>0){
  int avail=br->end-br->at;
  if(!avail){
   int r=br_fill(br);
   if(r<=0)return (r==0&&left==n)?0:-1;
   avail=r;
  }
  int k=avail<left?avail:left;
  memcpy(dst,br->buf+br->at,k);
  br->at+=k;dst+=k;left-=k;
 }
 return 1;
}
static bool br_skip(BufRead *br,int n){
 while(n>0){
  int avail=br->end-br->at;
  if(!avail){
   int r=br_fill(br);
   if(r<=0)return false;
   avail=r;
  }
  int k=avail<n?avail:n;
  br->at+=k;n-=k;
 }
 return true;
}
typedef struct {
 U pending[HD_WIDTH];
 U deferred[HD_WIDTH];
 U cache[4][HD_STRIDE];
} ColdBuf;
#ifdef ESP_PLATFORM
enum { ROW_DATA=0, ROW_BLANK=1 };
typedef struct { uint16_t count; uint8_t kind; } RingSlot;
typedef struct {
 Page *page;
 U (*data)[HD_STRIDE];
 RingSlot slots[RING_SLOTS];
 atomic_uint head,tail;
 atomic_bool eof,abort,quit,prod_wait,cons_wait;
 TaskHandle_t prod_task,cons_task;
 SemaphoreHandle_t start_sem,done_sem,exit_sem;
} PipeRing;
static void jbig_task(void *arg){
 PipeRing *r=arg;
 for(;;){
  xSemaphoreTake(r->start_sem,portMAX_DELAY);
  if(atomic_load_explicit(&r->quit,memory_order_acquire))break;
  Page *p=r->page;
  p->last_yield_us=esp_timer_get_time();
  for(;;){
   unsigned t=atomic_load_explicit(&r->tail,memory_order_relaxed);
   unsigned h=atomic_load_explicit(&r->head,memory_order_acquire);
   if(t==h){
    if(atomic_load_explicit(&r->abort,memory_order_acquire))break;
    if(atomic_load_explicit(&r->eof,memory_order_acquire)){
     h=atomic_load_explicit(&r->head,memory_order_acquire);
     if(t==h)break;
    }else{
     atomic_store_explicit(&r->cons_wait,true,memory_order_seq_cst);
     h=atomic_load_explicit(&r->head,memory_order_seq_cst);
     if(t==h&&!atomic_load_explicit(&r->eof,memory_order_seq_cst)&&
        !atomic_load_explicit(&r->abort,memory_order_seq_cst)){
      ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(5));
     }
     atomic_store_explicit(&r->cons_wait,false,memory_order_relaxed);
     continue;
    }
   }
   if(atomic_load_explicit(&r->abort,memory_order_relaxed))break;
   RingSlot sl=r->slots[t&RING_MASK];
   if(sl.kind==ROW_BLANK){
    for(unsigned i=0;i<sl.count;i++)line_core(p,true);
   }else{
    memcpy(p->lines[p->y&1],r->data[t&RING_MASK],p->stride);
    line_core(p,false);
   }
   atomic_store_explicit(&r->tail,t+1,memory_order_seq_cst);
   if(atomic_load_explicit(&r->prod_wait,memory_order_seq_cst))
    xTaskNotifyGive(r->prod_task);
  }
  xSemaphoreGive(r->done_sem);
 }
 xSemaphoreGive(r->exit_sem);
 vTaskDelete(NULL);
}
static inline void ring_push(PipeRing *r,uint8_t kind,uint16_t count,const U *row,int stride){
 unsigned h=atomic_load_explicit(&r->head,memory_order_relaxed);
 for(;;){
  unsigned t=atomic_load_explicit(&r->tail,memory_order_acquire);
  if(h-t<RING_SLOTS)break;
  atomic_store_explicit(&r->prod_wait,true,memory_order_seq_cst);
  t=atomic_load_explicit(&r->tail,memory_order_seq_cst);
  if(h-t>=RING_SLOTS)ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(5));
  atomic_store_explicit(&r->prod_wait,false,memory_order_relaxed);
 }
 unsigned idx=h&RING_MASK;
 r->slots[idx]=(RingSlot){.count=count,.kind=kind};
 if(kind==ROW_DATA)memcpy(r->data[idx],row,stride);
 atomic_store_explicit(&r->head,h+1,memory_order_seq_cst);
 if(atomic_load_explicit(&r->cons_wait,memory_order_seq_cst))
  xTaskNotifyGive(r->cons_task);
}
#endif
typedef struct {
 BufRead br;
 _Alignas(4) U in[2*MAX_WIDTH];
 U rgb[128*3];
 _Alignas(4) U tmp[HD_STRIDE];
 ColdBuf *cold;
 int out_y;
 bool has_deferred,pending_blank,deferred_blank;
#ifdef ESP_PLATFORM
 PipeRing *ring;
 int64_t last_yield_us;
#endif
} Decode;
static inline void emit_blank(Page *p,Decode *d,int count){
 if(count<=0)return;
 if(d->out_y+count>p->height)count=p->height-d->out_y;
 if(count<=0)return;
 d->out_y+=count;
#ifdef ESP_PLATFORM
 if(d->ring){
  ring_push(d->ring,ROW_BLANK,(uint16_t)count,NULL,0);
  return;
 }
#endif
 for(int i=0;i<count;i++)line_core(p,true);
}
static inline void emit_data(Page *p,Decode *d,const U *row){
 if(d->out_y>=p->height)return;
 d->out_y++;
#ifdef ESP_PLATFORM
 if(d->ring){
  ring_push(d->ring,ROW_DATA,1,row,p->stride);
  return;
 }
#endif
 memcpy(p->lines[p->y&1],row,p->stride);
 line_core(p,false);
}
// Decode a single compressed row into brightness samples (255=white, 0=black).
// Returns 0 if the entire row is pure white (d->in not written), 1 if non-blank, -1 on error.
static int read_row(Decode *d,int width,int bits,bool ink){
 int units=bits==1?(width+7)/8:width;
 if(bits==8){
  U white=ink?0:255;
  bool all_white=true;
  for(int j=0;j<units;){
   int ci=br_get(&d->br);if(ci<0)return -1;
   U c=(U)ci;
   if(c==128){
    if(all_white)return 0;
    memset(d->in+j,255,units-j);
    return 1;
   }
   int n=c>128?257-c:c+1;
   if(n>units-j)return -1;
   if(c<128){
    int vi=br_get(&d->br);if(vi<0)return -1;
    U v=(U)vi;
    if(all_white&&v==white){j+=n;continue;}
    if(all_white){memset(d->in,255,j);all_white=false;}
    memset(d->in+j,ink?(U)(255-v):v,n);
   }else{
    if(all_white){memset(d->in,255,j);all_white=false;}
    if(br_read(&d->br,d->in+j,n)!=1)return -1;
    if(ink)for(int k=0;k<n;k++)d->in[j+k]=(U)(255-d->in[j+k]);
   }
   j+=n;
  }
  return all_white?0:1;
 }
 for(int j=0;j<units;){
  int ci=br_get(&d->br);if(ci<0)return -1;
  U c=(U)ci;
  if(c==128){
   if(j==0)return 0;
   memset(d->in+j,ink?0:255,units-j);
   break;
  }
  int n=c>128?257-c:c+1,stored=c>128?n:1;
  if(n>units-j)return -1;
  if(bits==24){
   if(br_read(&d->br,d->rgb,stored*3)!=1)return -1;
   for(int k=0;k<stored;k++){
    U *v=d->rgb+3*k;
    d->in[j+k]=(U)((77*v[0]+150*v[1]+29*v[2])>>8);
   }
  }else if(br_read(&d->br,d->in+j,stored)!=1)return -1;
  if(c<128)memset(d->in+j,d->in[j],n);
  j+=n;
 }
 // Expand packed samples backwards so unread bytes survive in-place.
 if(bits==1)for(int x=width-1;x>=0;x--)
  d->in[x]=(d->in[x/8]&(128>>(x&7)))?255:0;
 if(ink)for(int x=0;x<width;x++)d->in[x]=(U)(255-d->in[x]);
 return 1;
}
static bool skip_row(Decode *d,int width,int bits){
 int units=bits==1?(width+7)/8:width;
 int bpu=bits==24?3:1;
 for(int j=0;j<units;){
  int ci=br_get(&d->br);if(ci<0)return false;
  U c=(U)ci;
  if(c==128)return true;
  int n=c>128?257-c:c+1,stored=c>128?n:1;
  if(n>units-j)return false;
  if(!br_skip(&d->br,stored*bpu))return false;
  j+=n;
 }
 return true;
}
static const U dither4[16]={0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};
// Returns true if any output dot is black; fast-paths pure white (0xFF) and pure black (0x00) octets.
static bool dither_row(U *row,const U *samples,int bytes,int stride,int scale,int phase){
 int t0=8+16*dither4[phase*4],t1=8+16*dither4[phase*4+1];
 int t2=8+16*dither4[phase*4+2],t3=8+16*dither4[phase*4+3];
 U any=0;
 if(scale==1){
  for(int i=0;i<bytes;i++){
   const U *v=samples+8*i;
   uint32_t w0,w1;
   memcpy(&w0,v,4);memcpy(&w1,v+4,4);
   if((w0&w1)==0xffffffffu){row[i]=0;continue;}
   if((w0|w1)==0u){row[i]=0xff;any=0xff;continue;}
   U b=(U)(((v[0]<t0)<<7)|((v[1]<t1)<<6)|((v[2]<t2)<<5)|((v[3]<t3)<<4)|
           ((v[4]<t0)<<3)|((v[5]<t1)<<2)|((v[6]<t2)<<1)|(v[7]<t3));
   row[i]=b;any|=b;
  }
 }else{
  for(int i=0;i<bytes;i++){
   const U *v=samples+4*i;
   uint32_t w0;
   memcpy(&w0,v,4);
   if(w0==0xffffffffu){row[i]=0;continue;}
   if(w0==0u){row[i]=0xff;any=0xff;continue;}
   U b=(U)(((v[0]<t0)<<7)|((v[0]<t1)<<6)|((v[1]<t2)<<5)|((v[1]<t3)<<4)|
           ((v[2]<t0)<<3)|((v[2]<t1)<<2)|((v[3]<t2)<<1)|(v[3]<t3));
   row[i]=b;any|=b;
  }
 }
 if(stride>bytes)memset(row+bytes,0,stride-bytes);
 return any!=0;
}
static void render(Page *p,Decode *d,const U *samples,int scale,int end){
 int bytes=p->width/8,stride=p->stride;
 if(end>p->height)end=p->height;
 if(d->out_y>=end)return;
 if(d->out_y+1==end){
  if(dither_row(d->tmp,samples,bytes,stride,scale,d->out_y&3))emit_data(p,d,d->tmp);
  else emit_blank(p,d,1);
  return;
 }
 // The 4x4 ordered dither repeats after four output rows.
 unsigned cached=0,nonzero=0;
 while(d->out_y<end){
  int phase=d->out_y&3;
  U *row=d->cold->cache[phase];
  if(!(cached&(1u<<phase))){
   if(dither_row(row,samples,bytes,stride,scale,phase))nonzero|=(1u<<phase);
   cached|=(1u<<phase);
  }
  if(nonzero&(1u<<phase))emit_data(p,d,row);
  else emit_blank(p,d,1);
 }
}
// Vertical 2-to-1 reduction for true 1200x1200 input (horizontal stays native
// 1200 dpi). Keep exact samples when paired rows match, sample a fixed top
// phase on sharp horizontal edges so stroke weight and narrow counters hold,
// and keep isolated 1-row odd hairlines or diagonals using 1-row lookahead.
static inline U reduce_vertical(int top,int bot,int below){
 if(top==bot)return (U)top;
 if(top<48&&bot>=235)return (U)top;
 if(top>=235&&bot<48)return (U)(below>=235?bot:top);
 return (U)((top+bot+1)>>1);
}
static void flush_deferred(Page *p,Decode *d,const U *next){
 if(!d->has_deferred)return;
 d->has_deferred=false;
 if(d->out_y>=p->height)return;
 int phase=d->out_y&3,bytes=p->width/8;
 int t0=8+16*dither4[phase*4],t1=8+16*dither4[phase*4+1];
 int t2=8+16*dither4[phase*4+2],t3=8+16*dither4[phase*4+3];
 U *out=d->tmp;
 const U *a=d->cold->pending,*b=d->deferred_blank?NULL:d->cold->deferred;
 U any=0;
 for(int i=0;i<bytes;i++){
  int base=8*i;
  U byte=(U)(
   ((reduce_vertical(a[base],  b?b[base]:255,  next?next[base]:255)<t0)<<7)|
   ((reduce_vertical(a[base+1],b?b[base+1]:255,next?next[base+1]:255)<t1)<<6)|
   ((reduce_vertical(a[base+2],b?b[base+2]:255,next?next[base+2]:255)<t2)<<5)|
   ((reduce_vertical(a[base+3],b?b[base+3]:255,next?next[base+3]:255)<t3)<<4)|
   ((reduce_vertical(a[base+4],b?b[base+4]:255,next?next[base+4]:255)<t0)<<3)|
   ((reduce_vertical(a[base+5],b?b[base+5]:255,next?next[base+5]:255)<t1)<<2)|
   ((reduce_vertical(a[base+6],b?b[base+6]:255,next?next[base+6]:255)<t2)<<1)|
   (reduce_vertical(a[base+7],b?b[base+7]:255,next?next[base+7]:255)<t3));
  out[i]=byte;any|=byte;
 }
 if(p->stride>bytes)memset(out+bytes,0,p->stride-bytes);
 if(any)emit_data(p,d,out);
 else emit_blank(p,d,1);
}
// Keep an unpaired input row across run boundaries and defer mismatched pairs
// by one source row so isolated odd-row hairlines survive without fattening edges.
static void reduce1200_blank(Page *p,Decode *d,int y,int end){
 if(y&1){
  if(d->pending_blank){
   emit_blank(p,d,(y+1)/2-d->out_y);
  }else{
   d->deferred_blank=true;
   d->has_deferred=true;
  }
  y++;
 }
 if(y<end){
  flush_deferred(p,d,NULL);
  if(y+2<=end)emit_blank(p,d,end/2-d->out_y);
  if(end&1)d->pending_blank=true;
 }
}
static void reduce1200(Page *p,Decode *d,const U *row,int y,int end){
 if(y&1){
  if(d->pending_blank){memset(d->cold->pending,255,HD_WIDTH);d->pending_blank=false;}
  if(!memcmp(d->cold->pending,row,HD_WIDTH)){
   render(p,d,row,1,(y+1)/2);
  }else{
   memcpy(d->cold->deferred,row,HD_WIDTH);
   d->deferred_blank=false;
   d->has_deferred=true;
  }
  y++;
 }
 if(y<end){
  flush_deferred(p,d,row);
  if(y+2<=end)render(p,d,row,1,end/2);
  if(end&1){memcpy(d->cold->pending,row,HD_WIDTH);d->pending_blank=false;}
 }
}
typedef struct {
 unsigned w,r,dpi,bits,factor;
 bool ink;
} PageGeom;
static bool parse_page_header(Page *p,bool apple,PageGeom *g){
 U *h=p->head;
 unsigned w=get(h+(apple?12:372)),r=get(h+(apple?16:376)),dpi=get(h+(apple?20:276));
 unsigned bits=apple?h[0]:get(h+388),cs=apple?h[1]:get(h+400);
 bool ink=!apple&&cs==3;
 if(dpi!=300&&dpi!=600&&dpi!=1200)return false;
 unsigned factor=dpi/300;
 // Clients round A4 in different directions. Clip excess at the far edge
 // and pad shortages with white, without resampling any interior pixels.
 if(w<2479*factor||w>(MAX_WIDTH/2)*factor||r<3506*factor||r>3509*factor)return false;
 if(bits==24){if(cs!=1&&(apple||cs!=19))return false;}
 else if((bits!=8&&bits!=1)||(cs!=0&&!ink&&(apple||cs!=18)))return false;
 if(!apple&&(get(h+280)!=dpi||get(h+396)||get(h+392)!=(w*bits+7)/8||get(h+384)!=(bits==1?1:8)))return false;
 p->in_dpi=(int)dpi;
 if(dpi==1200){
  p->width=HD_WIDTH;p->height=HD_HEIGHT;p->stride=HD_STRIDE;p->bpp=2;
 }else{
  p->width=A4_WIDTH;p->height=A4_HEIGHT;p->stride=624;p->bpp=1;
 }
 *g=(PageGeom){.w=w,.r=r,.dpi=dpi,.bits=bits,.factor=factor,.ink=ink};
 return true;
}
static bool decode_page(Page *p,Decode *d,const PageGeom *g){
 const int bot1200=HD_CLIP_Y+2*HD_HEIGHT;
 int r=(int)g->r,w=(int)g->w,bits=(int)g->bits,dpi=(int)g->dpi;
 bool ink=g->ink;
#ifdef ESP_PLATFORM
 d->last_yield_us=esp_timer_get_time();
#endif
 for(int y=0;y<r;){
#ifdef ESP_PLATFORM
  if(!(y&255)){
   int64_t now=esp_timer_get_time();
   if(now-d->last_yield_us>=50000){vTaskDelay(1);d->last_yield_us=esp_timer_get_time();}
  }
#endif
  int rep_i=br_get(&d->br);
  if(rep_i<0||y+rep_i>=r)return false;
  int end=y+rep_i+1;
  if(dpi==1200&&(end<=HD_CLIP_Y||(y>=bot1200&&!d->has_deferred))){
   if(!skip_row(d,w,bits))return false;
   y=end;continue;
  }
  int kind=read_row(d,w,bits,ink);
  if(kind<0)return false;
  if(dpi==1200){
   int lo=y<HD_CLIP_Y?HD_CLIP_Y:y,hi=end>bot1200?bot1200:end;
   if(kind==0){
    if(lo<hi)reduce1200_blank(p,d,lo-HD_CLIP_Y,hi-HD_CLIP_Y);
    if(end>bot1200&&d->has_deferred)flush_deferred(p,d,NULL);
   }else{
    const U *row=d->in+HD_CLIP_X;
    if(lo<hi)reduce1200(p,d,row,lo-HD_CLIP_Y,hi-HD_CLIP_Y);
    if(end>bot1200&&d->has_deferred)flush_deferred(p,d,row);
   }
  }else{
   int target=end*(600/dpi);
   if(kind==0){
    emit_blank(p,d,target-d->out_y);
   }else{
    unsigned width=A4_WIDTH/2*g->factor;
    if((unsigned)w<width)memset(d->in+w,255,width-w);
    render(p,d,d->in,600/dpi,target);
   }
  }
  y=end;
 }
 if(dpi==1200)flush_deferred(p,d,NULL);
 if(d->out_y<p->height)emit_blank(p,d,p->height-d->out_y);
 return true;
}
// emit takes ownership, including on USB failure.
// read returns >0 bytes read, 0 on clean EOF, or -1 on error.
int raster(void *ctx,Reader read,bool (*emit)(U*,size_t),bool hd,raster_info_t *info){
 *info=(raster_info_t){0};
 // Keep the bottleneck JBIG encoder state (Page, ~8.4 KiB) in internal SRAM
 // and keep the faster Core 0 decode scratch buffers in PSRAM for RAM headroom.
 Decode *d=LARGE_ZERO(sizeof(Decode));
 ColdBuf *cold=d?LARGE(sizeof(ColdBuf)):NULL;
 Page *p=cold?alloc_fast(sizeof(Page)):NULL;
 U *scratch=p?LARGE(CAP):NULL;
 if(!d||!cold||!p||!scratch){free(scratch);free(p);free(cold);free(d);return -2;}
 d->br.ctx=ctx;d->br.read=read;d->cold=cold;
#ifdef ESP_PLATFORM
 PipeRing *ring=alloc_fast(sizeof(PipeRing));
 U (*ring_data)[HD_STRIDE]=ring?LARGE(RING_SLOTS*HD_STRIDE):NULL;
 bool pipe_ok=false;
 if(ring&&ring_data){
  ring->page=p;ring->data=ring_data;ring->prod_task=xTaskGetCurrentTaskHandle();
  ring->start_sem=xSemaphoreCreateBinary();
  ring->done_sem=xSemaphoreCreateBinary();
  ring->exit_sem=xSemaphoreCreateBinary();
  if(ring->start_sem&&ring->done_sem&&ring->exit_sem&&
     xTaskCreatePinnedToCore(jbig_task,"jbig",4096,ring,3,&ring->cons_task,1)==pdPASS){
   pipe_ok=true;d->ring=ring;info->dual=true;
  }
 }
 if(!pipe_ok&&ring){
  if(ring->start_sem)vSemaphoreDelete(ring->start_sem);
  if(ring->done_sem)vSemaphoreDelete(ring->done_sem);
  if(ring->exit_sem)vSemaphoreDelete(ring->exit_sem);
  free(ring_data);free(ring);ring=NULL;ring_data=NULL;
 }
#endif
 int ret=-1;
 U sig[12];
 if(br_read(&d->br,sig,4)==1){
  bool apple=!memcmp(sig,"UNIR",4);
  unsigned count=0;
  bool sig_ok=apple?(br_read(&d->br,sig+4,8)==1&&!memcmp(sig,"UNIRAST\0",8)):!memcmp(sig,"RaS2",4);
  if(sig_ok){
   if(apple)count=get(sig+8);
   for(int i=0;count<=100;i++){
    int rc=br_read(&d->br,p->head,apple?32:1796);
    if(rc!=1||i>=100||(count&&(unsigned)i>=count)){
     ret=(!rc&&i&&(!count||count==(unsigned)i))?i:-1;
     break;
    }
    PageGeom geom;
    if(!parse_page_header(p,apple,&geom)||(!hd&&geom.dpi>600)){ret=-1;break;}
    if(!scratch){
     scratch=LARGE(CAP);
     if(!scratch){ret=-2;break;}
    }
    p->pos=0;p->start=0;p->y=0;p->old=false;p->nonblank_prev=false;p->dirty_mask=0;
    memset(p->lines,0,sizeof p->lines);
    p->buf=scratch;p->s.file=p;p->s.byte_out=output;
    d->out_y=0;d->has_deferred=false;d->pending_blank=false;d->deferred_blank=false;
#ifdef ESP_PLATFORM
    if(ring){
     atomic_store_explicit(&ring->head,0,memory_order_relaxed);
     atomic_store_explicit(&ring->tail,0,memory_order_relaxed);
     atomic_store_explicit(&ring->eof,false,memory_order_relaxed);
     atomic_store_explicit(&ring->abort,false,memory_order_relaxed);
     atomic_store_explicit(&ring->prod_wait,false,memory_order_relaxed);
     atomic_store_explicit(&ring->cons_wait,false,memory_order_relaxed);
     xSemaphoreGive(ring->start_sem);
    }
#endif
    bool ok=decode_page(p,d,&geom);
#ifdef ESP_PLATFORM
    if(ring){
     if(ok)atomic_store_explicit(&ring->eof,true,memory_order_seq_cst);
     else atomic_store_explicit(&ring->abort,true,memory_order_seq_cst);
     xTaskNotifyGive(ring->cons_task);
     xSemaphoreTake(ring->done_sem,portMAX_DELAY);
    }
#endif
    int n=ok&&p->y==p->height?finish(p):0;
    if(!n){ret=-1;break;}
    info->dpi=p->in_dpi;info->bpp=p->bpp;info->bytes+=n;
    // Shrink to exact page size so multiple encoded pages can queue for USB asynchronously.
    U *out=LARGE(n);
#ifdef ESP_PLATFORM
    if(!out){if(!printer_wait_idle()){ret=-2;break;}out=LARGE(n);}
#endif
    if(out){
     memcpy(out,scratch,n);
     if(!emit(out,n)){ret=-2;break;}
    }else{
     bool sent=emit(scratch,n);
     scratch=NULL;
     if(!sent){ret=-2;break;}
#ifdef ESP_PLATFORM
     if(!printer_wait_idle()){ret=-2;break;}
#endif
    }
   }
  }
 }
#ifdef ESP_PLATFORM
 if(ring){
  atomic_store_explicit(&ring->quit,true,memory_order_release);
  xSemaphoreGive(ring->start_sem);
  xSemaphoreTake(ring->exit_sem,portMAX_DELAY);
  vSemaphoreDelete(ring->start_sem);
  vSemaphoreDelete(ring->done_sem);
  vSemaphoreDelete(ring->exit_sem);
  free(ring_data);
  free(ring);
 }
#endif
 free(scratch);free(p);free(cold);free(d);
 return ret;
}
