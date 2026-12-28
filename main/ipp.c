// GPL-2.0-or-later. Small driverless IPP endpoint for a trusted LAN.
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "drivers/hp1020/raster.h"
#ifdef ESP_PLATFORM
#include "lwip/sockets.h"
#include "mdns.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
static SemaphoreHandle_t accept_lock;
extern int status(void),jobs(void);
extern bool submit_ipp(uint8_t*,size_t,unsigned);
extern unsigned ipp_target(bool hd);
extern unsigned ipp_page_usb_ms(void);
static int now(void){return esp_timer_get_time()/1000000;}
#define PORT 631
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <signal.h>
#include <time.h>
#define PORT 18632
static int status(void){return 2;}
static int now(void){return time(NULL)%1000000;}
static unsigned ipp_target(bool hd){(void)hd;return 1;}
#endif
#ifdef ESP_PLATFORM
extern const char *printer_name(void);
#define NAME printer_name()
#else
#define NAME "OnePrintHP USB Printer"
#endif
#define A4 "iso_a4_210x297mm"
#define IPP_STANDARD "/ipp/print"
#define IPP_HD "/ipp/hd"
#define HD_NAME "HP LaserJet 1020 Plus HD"
#define HD_MARGIN 407
typedef uint8_t U;
static char uuid[48]="urn:uuid:6ed33d32-03bb-4a43-84ac-000000000000";
static char hd_uuid[48]="urn:uuid:6ed33d32-03bb-4a43-84ad-000000000000";
static atomic_int jid,js,created,done;
static unsigned job_target;
static bool job_hd;
static atomic_bool busy;
#ifdef ESP_PLATFORM
static atomic_int last_net,last_cpu,last_usb;
static int64_t usb_stall_us,send_started;
static unsigned usb_ms;
static int previous_jobs;
static bool page_pending;
void metrics(int *out){
 out[0]=last_net;out[1]=last_cpu;out[2]=last_usb;out[3]=busy;
}
#endif
static atomic_flag lock=ATOMIC_FLAG_INIT;
#ifdef ESP_PLATFORM
bool maintenance_begin(void){
 if(atomic_flag_test_and_set(&lock))return false;
 if(js==3&&now()-created>120){js=8;done=now();busy=false;}
 int mode=status();
 if(busy||mode==3||mode==1){atomic_flag_clear(&lock);return false;}
 return true;
}
void maintenance_end(void){atomic_flag_clear(&lock);}
#endif
static bool ready(void){int s=status();return s==2||s==6;}
unsigned web_submit(U *p,size_t n){
 if(atomic_flag_test_and_set(&lock))return false;
 unsigned ok=0;
#ifdef ESP_PLATFORM
 extern unsigned submit_web_page(U *,size_t);
 if(!busy)ok=submit_web_page(p,n);
#endif
 atomic_flag_clear(&lock);return ok;
}
#ifdef ESP_PLATFORM
static bool drain_page(void){
 if(!page_pending)return true;
 int64_t start=esp_timer_get_time();
 bool ok=false;
 do{
  if(ipp_target(job_hd)!=job_target||status()==4||js!=5)break;
  if(jobs()!=previous_jobs&&ready()){usb_ms+=ipp_page_usb_ms();ok=true;break;}
  vTaskDelay(pdMS_TO_TICKS(5));
 }while(esp_timer_get_time()-send_started<30000000);
 usb_stall_us+=esp_timer_get_time()-start;
 page_pending=false;
 return ok;
}
#endif
static bool emit(U *p,size_t n){
#ifdef ESP_PLATFORM
 if(!drain_page()||js!=5){free(p);return false;}
 previous_jobs=jobs();
 send_started=esp_timer_get_time();
 if(!submit_ipp(p,n,job_target)){free(p);return false;}
 page_pending=true;
 return job_hd||drain_page();
#else
 static int seq;
 char file[64];snprintf(file,sizeof file,"tests/job-%d.zjs",++seq);
 FILE *f=fopen(file,"wb");if(!f){free(p);return false;}
 bool ok=fwrite(p,1,n,f)==n;free(p);fclose(f);return ok;
#endif
}
typedef struct {
 int fd,at,end,len,used;
 int64_t wait_us;
 bool chunk,first,eof,reuse,hd;
 U in[16384],out[6144];
 int pos,op,id,copies;
 char uri[96],web[80],fmt[80],media[80],sides[64],compression[32];
} Conn;
static bool sendall(int fd,const void *buf,int n){
 const U *p=buf;while(n>0){int k=send(fd,p,n,0);if(k<1)return false;p+=k;n-=k;}return true;
}
static bool take(Conn *c,void *buf,int n){
 U *p=buf;
 while(n>0){
  if(c->at==c->end){
#ifdef ESP_PLATFORM
   int64_t t=esp_timer_get_time();
#endif
   c->at=0;c->end=recv(c->fd,c->in,sizeof c->in,0);
#ifdef ESP_PLATFORM
   c->wait_us+=esp_timer_get_time()-t;
#endif
   if(c->end<=0)return false;
  }
  int k=c->end-c->at;if(k>n)k=n;
  memcpy(p,c->in+c->at,k);p+=k;c->at+=k;n-=k;
 }
 return true;
}
static bool getline_http(Conn *c,char *s,int cap){
 for(int i=0;i<cap-1;i++){
  if(!take(c,s+i,1)||!s[i])return false;
  if(s[i]=='\n'){s[i>0&&s[i-1]=='\r'?i-1:i]=0;return true;}
 }
 return false;
}
static unsigned request_limit(const Conn *c){return (c->hd?512u:128u)*1024u*1024u;}

// Read within one HTTP framing unit. The raster decoder buffers regular reads,
// while the IPP attribute parser still gets exact reads.
static int body_some(void *arg,U *p,int n){
 Conn *c=arg;int left=n;
 if(!c->len&&c->chunk&&!c->eof){
   char line[128],*end;
   if(!c->first&&(!getline_http(c,line,sizeof line)||*line))return -1;
   c->first=false;
   if(!getline_http(c,line,sizeof line))return -1;
   unsigned long z=strtoul(line,&end,16);
   if(end==line||(*end&&*end!=';')||z>request_limit(c)-(unsigned)c->used)return -1;
   c->len=z;
   if(!z){c->eof=true;if(!getline_http(c,line,sizeof line)||*line)return -1;}
 }
 if(!c->len||!left)return 0;
 int count=c->len<left?c->len:left;
 if(!take(c,p,count))return -1;
 c->used+=count;
 c->len-=count;
 return count;
}
static int body(void *arg,U *p,int n){
 int left=n;
 while(left){
  int got=body_some(arg,p,left);
  if(got<=0)return !got&&left==n?0:-1;
  left-=got;p+=got;
 }
 return 1;
}
static int raster_body(void *arg,U *p,int n){
 return js==5&&ipp_target(job_hd)==job_target?body_some(arg,p,n):-1;
}
static int number(U *p){return (int)((uint32_t)p[0]<<24|p[1]<<16|p[2]<<8|p[3]);}
static bool parse(Conn *c){
 char key[256];U val[1025],b[2];int group=0;
 while(c->used<65536){
  if(body(c,b,1)!=1)return false;
  int tag=b[0];if(tag==3)return group!=0;
  if(tag<16){group=tag;continue;}
  if(body(c,b,2)!=1)return false;
  int n=b[0]*256+b[1];if(n>255||body(c,(U*)key,n)!=1)return false;
  key[n]=0;
  if(body(c,b,2)!=1)return false;
  n=b[0]*256+b[1];if(n>1024||body(c,val,n)!=1)return false;
  val[n]=0;
  if(!strcmp(key,"job-id")&&n==4)c->id=number(val);
  if(!strcmp(key,"job-uri")){char *s=strrchr((char*)val,'/');if(s)c->id=atoi(s+1);}
  if(!strcmp(key,"copies")&&n==4)c->copies=number(val);
#define FIELD(k,f) if(!strcmp(key,k)){if(n>=sizeof(c->f))return false;memcpy(c->f,val,n+1);}
  FIELD("document-format",fmt)
  FIELD("sides",sides)
  FIELD("compression",compression)
  FIELD("media",media)
 }
 return false;
}
static void add(Conn *c,int tag,const char *name,const void *data,int n){
 int l=strlen(name);if(c->pos+6+l+n>sizeof c->out){c->pos=sizeof c->out;return;}
 U *p=c->out+c->pos;*p++=tag;*p++=l>>8;*p++=l;memcpy(p,name,l);p+=l;
 *p++=n>>8;*p++=n;memcpy(p,data,n);c->pos+=5+l+n;
}
static void num(Conn *c,int t,const char *k,int v){U b[]={v>>24,v>>16,v>>8,v};add(c,t,k,b,4);}
static void str(Conn *c,int t,const char *k,const char *s){add(c,t,k,s,strlen(s));}
#define S(t,k,v) str(c,t,k,v)
#define K(k,v) S(0x44,k,v)
#define I(k,v) num(c,0x21,k,v)
#define E(k,v) num(c,0x23,k,v)
#define B(k,v) add(c,0x22,k,(U[]){!!(v)},1)
#define MEMBER(v) S(0x4a,"",v)
static void sizecol(Conn *c,const char *k,bool full){
 S(0x34,k,"");
 if(full){MEMBER("media-size");S(0x34,"","");}
 MEMBER("x-dimension");I("",21000);MEMBER("y-dimension");I("",29700);S(0x37,"","");
 if(full){
  int margin=c->hd?HD_MARGIN:500;
  MEMBER("media-bottom-margin");I("",margin);MEMBER("media-left-margin");I("",margin);
  MEMBER("media-right-margin");I("",margin);MEMBER("media-top-margin");I("",margin);
  S(0x37,"","");
 }
}
static void resolution(Conn *c,const char *key,unsigned dpi){
 U value[]={0,0,dpi>>8,dpi,0,0,dpi>>8,dpi,3};
 add(c,0x32,key,value,sizeof value);
}
static void resolutions(Conn *c,const char *key){
 resolution(c,key,300);
 if(c->hd){resolution(c,"",600);resolution(c,"",1200);}
}
static void attrs(Conn *c){
 c->out[c->pos++]=4;
 S(0x45,"printer-uri-supported",c->uri);S(0x45,"printer-more-info",c->web);
 S(0x45,"printer-uuid",c->hd?hd_uuid:uuid);K("uri-authentication-supported","none");K("uri-security-supported","none");
 const char *name=c->hd?HD_NAME:NAME;
 S(0x42,"printer-name",name);S(0x41,"printer-info",name);S(0x41,"printer-make-and-model",name);
 S(0x41,"printer-location","OnePrintHP LAN");K("ipp-versions-supported","1.1");K("","2.0");
 int ops[]={2,4,5,6,8,9,10,11};
 for(int i=0;i<8;i++)E(i?"":"operations-supported",ops[i]);
 S(0x47,"charset-configured","utf-8");S(0x47,"charset-supported","utf-8");
 S(0x48,"natural-language-configured","en");S(0x48,"generated-natural-language-supported","en");
 bool active=busy||status()==3;
 E("printer-state",active?4:ready()?3:5);
 K("printer-state-reasons",active||ready()?"none":"offline-report");
 B("printer-is-accepting-jobs",ready()||active);
 I("printer-up-time",now());I("printer-config-change-time",1);I("printer-state-change-time",done);
 I("queued-job-count",active);B("color-supported",0);B("multiple-document-jobs-supported",0);
 I("multiple-operation-time-out",120);K("multiple-operation-time-out-action","abort-job");
 S(0x49,"document-format-default","application/octet-stream");
 S(0x49,"document-format-supported","image/urf");S(0x49,"","image/pwg-raster");S(0x49,"","application/octet-stream");
 K("compression-supported","none");K("urf-supported","W8");K("",c->hd?"RS1200":"RS300");K("","DM1");K("","IS1");K("","OB9");
 K("pwg-raster-document-type-supported","sgray_8");K("","black_1");
 K("pwg-raster-document-sheet-back","normal");
 resolutions(c,"pwg-raster-document-resolution-supported");
 resolutions(c,"printer-resolution-supported");
 resolution(c,"printer-resolution-default",c->hd?1200:300);
 K("sides-supported","one-sided");K("sides-default","one-sided");
 K("print-color-mode-supported","monochrome");K("print-color-mode-default","monochrome");
 E("print-quality-supported",4);E("print-quality-default",4);
 I("copies-default",1);add(c,0x33,"copies-supported","\0\0\0\1\0\0\0\1",8);
 E("finishings-default",3);E("finishings-supported",3);
 E("orientation-requested-supported",3);E("orientation-requested-default",3);
 K("media-supported",A4);K("media-ready",A4);K("media-default",A4);
 K("media-col-supported","media-size");K("","media-left-margin");K("","media-top-margin");K("","media-right-margin");K("","media-bottom-margin");
 int margin=c->hd?HD_MARGIN:500;
 I("media-left-margin-supported",margin);I("media-top-margin-supported",margin);
 I("media-right-margin-supported",margin);I("media-bottom-margin-supported",margin);
 sizecol(c,"media-size-supported",false);sizecol(c,"media-col-default",true);
 sizecol(c,"media-col-ready",true);sizecol(c,"media-col-database",true);
 K("job-creation-attributes-supported","job-name");K("","media");K("","media-col");K("","print-color-mode");
 K("","copies");K("","sides");K("","printer-resolution");K("","print-quality");
 K("job-sheets-default","none");K("job-sheets-supported","none");
 K("which-jobs-supported","not-completed");K("","completed");K("","all");
}
static void job(Conn *c){
 char uri[128];snprintf(uri,sizeof uri,"%s/%d",c->uri,(int)jid);
 c->out[c->pos++]=2;
 S(0x45,"job-uri",uri);I("job-id",jid);E("job-state",js);
 K("job-state-reasons",js==9?"job-completed-successfully":js==8?"aborted-by-system":js==7?"job-canceled-by-user":js==3?"job-data-insufficient":"job-printing");
 S(0x45,"job-printer-uri",c->uri);S(0x42,"job-name","LAN print");
 S(0x42,"job-originating-user-name","guest");I("time-at-creation",created);
 I("job-printer-up-time",now());if(js>=7)I("time-at-completed",done);
}
static int handle(Conn *c){
 int op=c->op;
 unsigned target=ipp_target(c->hd);
 if(js==3&&now()-created>120){js=8;done=now();busy=false;}
 if(c->hd&&!target)return 0x507;
 if(op==11){attrs(c);return 0;}
 if(op==10){if(busy&&job_hd==c->hd)job(c);return 0;}
 if(op==8||op==9||op==6){
  if(!jid||c->id!=jid||job_hd!=c->hd)return 0x406;
  if(op==9){job(c);return 0;}
  if(op==8){if(js>5)return 0x404;if(js==3)busy=false;js=7;done=now();return 0;}
  if(js!=3)return 0x404;
 }else if(op!=2&&op!=4&&op!=5)return 0x501;
 if(*c->fmt&&strcmp(c->fmt,"application/octet-stream")&&strcmp(c->fmt,"image/urf")&&strcmp(c->fmt,"image/pwg-raster"))return 0x40a;
 if(*c->compression&&strcmp(c->compression,"none"))return 0x40f;
 if(c->copies!=1||(*c->sides&&strcmp(c->sides,"one-sided"))||(*c->media&&strcasecmp(c->media,"A4")&&strcmp(c->media,A4)))return 0x40b;
 if(op==4)return 0;
 if((busy&&op!=6)||!ready()||!target)return 0x507;
 if(op!=6){jid++;created=now();busy=true;job_target=target;job_hd=c->hd;}
 else if(target!=job_target){js=8;done=now();busy=false;return 0x507;}
 if(op==5){js=3;job(c);return 0;}
 js=5;
 atomic_flag_clear(&lock);
#ifdef ESP_PLATFORM
 int64_t start=esp_timer_get_time();
 c->wait_us=usb_stall_us=0;
 usb_ms=0;
 page_pending=false;
 bool (*drain)(void)=c->hd?drain_page:NULL;
 int result=raster(c,raster_body,emit,drain,c->hd);
 if(!drain_page()&&result>0)result=-2;
 if(result>0){
  last_net=c->wait_us/1000;last_usb=usb_ms;
  int64_t convert=esp_timer_get_time()-start-c->wait_us-usb_stall_us;
  last_cpu=convert>0?convert/1000:0;
 }
#else
 int result=raster(c,raster_body,emit,NULL,c->hd);
#endif
 while(atomic_flag_test_and_set(&lock)){
#ifdef ESP_PLATFORM
 vTaskDelay(1);
#endif
 }
 if(js!=7)js=result>0?9:8;
 done=now();busy=false;job(c);
 return js==7?0x508:result<0?(result==-1?0x411:0x504):0;
}
static void serve(Conn *c,bool again){
 char s[1024];
 if(!getline_http(c,s,sizeof s))return;
 c->hd=!strncmp(s,"POST " IPP_HD " ",sizeof("POST " IPP_HD " ")-1);
 if(!c->hd&&strncmp(s,"POST " IPP_STANDARD " ",sizeof("POST " IPP_STANDARD " ")-1)&&strncmp(s,"POST / ",7))return;
 if(!strstr(s," HTTP/1.1"))again=false;
 bool expect=false,ipp=false;c->first=true;c->copies=1;
 for(int i=0;;i++){
  if(i>80||!getline_http(c,s,sizeof s))return;
  if(!*s)break;
  char *v=strchr(s,':');if(!v)return;*v++=0;while(*v==' '||*v=='\t')v++;
  if(!strcasecmp(s,"Connection")&&strcasecmp(v,"keep-alive"))again=false;
  if(!strcasecmp(s,"Content-Length")){
   char *end;
   unsigned long l=strtoul(v,&end,10);
   if(v==end||*end||l>request_limit(c))return;
   c->len=(int)l;
  }
  if(!strcasecmp(s,"Transfer-Encoding")&&!strcasecmp(v,"chunked"))c->chunk=true;
  if(!strcasecmp(s,"Expect")&&!strcasecmp(v,"100-continue"))expect=true;
  if(!strcasecmp(s,"Content-Type")&&!strncasecmp(v,"application/ipp",15))ipp=true;
 }
 if(!ipp||(c->chunk&&c->len))return;
 if(expect&&!sendall(c->fd,"HTTP/1.1 100 Continue\r\n\r\n",25))return;
 if(body(c,c->out,8)!=1)return;
 c->op=256*c->out[2]+c->out[3];c->pos=8;c->out[c->pos++]=1;
 S(0x47,"attributes-charset","utf-8");S(0x48,"attributes-natural-language","en");
 struct sockaddr_in sa={0};socklen_t len=sizeof sa;
 getsockname(c->fd,(struct sockaddr*)&sa,&len);
 char ip[32];inet_ntop(AF_INET,&sa.sin_addr,ip,sizeof ip);
 snprintf(c->uri,sizeof c->uri,"ipp://%s:%d%s",ip,PORT,c->hd?IPP_HD:IPP_STANDARD);
 snprintf(c->web,sizeof c->web,"http://%s/",ip);
 int rc=0x400;
 if(parse(c)){
  if(atomic_flag_test_and_set(&lock))rc=0x507;
  else {rc=handle(c);atomic_flag_clear(&lock);}
 }
 if(c->pos>=sizeof c->out)return;
 c->out[2]=rc>>8;c->out[3]=rc;c->out[c->pos++]=3;
 // Clients may issue Get-Job-Attributes on the same TCP connection.
 if(!rc&&again&&c->chunk&&!c->eof&&!c->len){
  U extra;if(body(c,&extra,1)!=0)again=false;
 }
 c->reuse=again&&!rc&&!c->len&&(!c->chunk||c->eof)&&c->at==c->end&&
          (c->op==2||c->op==5||c->op==6);
 int n=snprintf(s,sizeof s,"HTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\nContent-Length: %d\r\nConnection: %s\r\n\r\n",c->pos,c->reuse?"keep-alive":"close");
 if(!sendall(c->fd,s,n)||!sendall(c->fd,c->out,c->pos)){c->reuse=false;return;}
 if(rc&&(c->len||(c->chunk&&!c->eof))){
  shutdown(c->fd,SHUT_WR);
  struct timeval tv={.tv_usec=200000};
  setsockopt(c->fd,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv);
  for(int i=0;i<32&&recv(c->fd,c->in,sizeof c->in,0)>0;i++){}
 }
}
static void worker(void *arg){
 int fd=(int)(intptr_t)arg;
 for(;;){
  #ifdef ESP_PLATFORM
  xSemaphoreTake(accept_lock,portMAX_DELAY);
#endif
  int sock=accept(fd,NULL,NULL);
#ifdef ESP_PLATFORM
  xSemaphoreGive(accept_lock);
  if(sock<0)vTaskDelay(50);
#endif
  if(sock<0)continue;
  struct timeval tv={.tv_sec=45};
  setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv);
  setsockopt(sock,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof tv);
#ifdef ESP_PLATFORM
  Conn *c=heap_caps_malloc(sizeof *c,MALLOC_CAP_SPIRAM);
#else
  Conn *c=malloc(sizeof *c);
#endif
  if(c){
   for(int requests=0;requests<4;requests++){
    memset(c,0,sizeof *c);c->fd=sock;
    serve(c,requests<3);
    if(!c->reuse)break;
    fd_set ready_set;FD_ZERO(&ready_set);FD_SET(sock,&ready_set);
    struct timeval wait={.tv_sec=2};
    if(select(sock+1,&ready_set,NULL,NULL,&wait)<=0)break;
   }
   free(c);
  }
  close(sock);
 }
}
static int listen_ipp(void){
 int fd=socket(AF_INET,SOCK_STREAM,0),one=1;
 struct sockaddr_in sa={.sin_family=AF_INET,.sin_port=htons(PORT)};
#ifndef ESP_PLATFORM
 sa.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
#endif
 if(fd<0)return -1;
 setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof one);
 if(bind(fd,(struct sockaddr*)&sa,sizeof sa)||listen(fd,4)){close(fd);return -1;}
 return fd;
}
#ifdef ESP_PLATFORM
bool start_ipp(void){
 U mac[6];esp_read_mac(mac,ESP_MAC_WIFI_STA);
 snprintf(uuid+33,sizeof(uuid)-33,"%02x%02x%02x%02x%02x%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
 memcpy(hd_uuid+33,uuid+33,sizeof(hd_uuid)-33);
 int fd=listen_ipp();if(fd<0){ESP_LOGE("IPP","listen failed");return false;}
 accept_lock=xSemaphoreCreateMutex();if(!accept_lock){close(fd);return false;}
 int workers=0;
 for(int i=0;i<2;i++)
  if(xTaskCreatePinnedToCore(worker,"ipp",8192,(void*)(intptr_t)fd,3,NULL,1)==pdPASS)workers++;
 if(!workers||mdns_init()!=ESP_OK)return false;
 mdns_hostname_set("oneprinthp-s3");mdns_instance_name_set(NAME);
 return true;
}
void advertise(bool enabled){
 static const char *visible;
 bool hd=ipp_target(true)!=0;
 const char *name=hd?HD_NAME:NAME;
 if(visible&&enabled&&!strcmp(visible,name))return;
 if(visible){
  if(mdns_service_remove("_ipp","_tcp")!=ESP_OK)return;
  visible=NULL;
 }
 if(!enabled)return;
 char product[64];snprintf(product,sizeof product,"(%s)",name);
 mdns_instance_name_set(name);
 // The bundled mDNS component prepends TXT entries, so supply txtvers last.
 mdns_txt_item_t txt[]={
  {"note","OnePrintHP LAN"},{"UUID",(hd?hd_uuid:uuid)+9},{"Duplex","F"},{"Color","F"},
  {"URF",hd?"W8,RS1200,DM1,IS1,OB9":"W8,RS300,DM1,IS1,OB9"},
  {"pdl","image/urf,image/pwg-raster"},{"product",product},{"ty",name},
  {"rp",hd?"ipp/hd":"ipp/print"},{"qtotal","1"},{"txtvers","1"}
 };
 if(mdns_service_add(name,"_ipp","_tcp",631,txt,sizeof txt/sizeof *txt)!=ESP_OK)return;
 visible=name;
 ESP_ERROR_CHECK_WITHOUT_ABORT(mdns_service_subtype_add_for_host(name,"_ipp","_tcp",NULL,"_universal"));
 ESP_ERROR_CHECK_WITHOUT_ABORT(mdns_service_subtype_add_for_host(name,"_ipp","_tcp",NULL,"_print"));
}
#else
int main(void){signal(SIGPIPE,SIG_IGN);int fd=listen_ipp();if(fd<0)return 1;worker((void*)(intptr_t)fd);}
#endif
