// OnePrint cloud OTA using the ESPSIGN1 signed package format.
// The downloaded ESPSIGN1 file is verified with the firmware's embedded public
// key before the boot partition is switched; failures keep the running image.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <strings.h>
#include <time.h>
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "cJSON.h"
#include "ota_verify.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define OTA_DEFAULT_URL "https://oneprint.cloud/api/v1/ota/esp32-oneprinthp-n16r8/stable.json"
#define OTA_URL_MAX 256
#define OTA_LOC_MAX 1024
#define OTA_JSON_MAX (128 * 1024)

extern bool maintenance_begin(void);
extern void maintenance_end(void);

typedef struct {
 volatile bool busy;
 volatile int stage;      // 0 idle, 1 checking, 2 downloading, 3 verifying, 4 rebooting, 5 failed, 6 up to date
 volatile unsigned done,total;
 char version[24];
 char tag[32];
 char msg[160];
} ota_state_t;
static ota_state_t st;
static char source[OTA_URL_MAX];

static void set_stage(int stage,const char *msg){
 if(msg)snprintf(st.msg,sizeof st.msg,"%s",msg);
 st.stage=stage;
}

void ota_report(cJSON *diag){
 cJSON *o=cJSON_CreateObject();
 if(!o)return;
 cJSON_AddBoolToObject(o,"busy",st.busy);
 cJSON_AddNumberToObject(o,"stage",st.stage);
 cJSON_AddNumberToObject(o,"done",(double)st.done);
 cJSON_AddNumberToObject(o,"total",(double)st.total);
 cJSON_AddStringToObject(o,"version",st.version);
 cJSON_AddStringToObject(o,"tag",st.tag);
 cJSON_AddStringToObject(o,"msg",st.msg);
 cJSON_AddStringToObject(o,"source",OTA_DEFAULT_URL);
 cJSON_AddItemToObject(diag,"ota",o);
}

extern bool ensure_network_time(void);

typedef struct { char location[OTA_LOC_MAX]; } redir_t;
static esp_err_t on_http_event(esp_http_client_event_t *e){
 redir_t *r=(redir_t*)e->user_data;
 if(e->event_id==HTTP_EVENT_ON_HEADER&&r&&e->header_key&&e->header_value&&
    !strcasecmp(e->header_key,"Location"))
  snprintf(r->location,sizeof r->location,"%s",e->header_value);
 return ESP_OK;
}

// Open a GET request and follow up to 5 redirects manually (OnePrint cloud
// assets redirect to objects.githubusercontent.com). Returns NULL on failure.
static esp_http_client_handle_t http_open(const char *url,int *status,int *err){
 char cur[OTA_LOC_MAX];
 if(strlen(url)>=sizeof cur){*err=-1;return NULL;}
 strcpy(cur,url);
 for(int hop=0;hop<6;hop++){
  redir_t ctx={0};
  esp_http_client_config_t cfg={0};
  cfg.url=cur;
  cfg.timeout_ms=20000;
  cfg.buffer_size=4096;
  cfg.buffer_size_tx=1024;
  cfg.crt_bundle_attach=esp_crt_bundle_attach;
  cfg.event_handler=on_http_event;
  cfg.user_data=&ctx;
  esp_http_client_handle_t c=esp_http_client_init(&cfg);
  if(!c){*err=-2;return NULL;}
  esp_http_client_set_header(c,"User-Agent","OnePrintHP");
  esp_http_client_set_header(c,"Accept","*/*");
  if(esp_http_client_open(c,0)!=ESP_OK){
   esp_http_client_cleanup(c);*err=-3;return NULL;
  }
  esp_http_client_fetch_headers(c);
  int code=esp_http_client_get_status_code(c);
  if(code==301||code==302||code==303||code==307||code==308){
   if(!ctx.location[0]||strlen(ctx.location)>=OTA_LOC_MAX){
    esp_http_client_close(c);esp_http_client_cleanup(c);*err=-4;return NULL;
   }
   strcpy(cur,ctx.location);
   esp_http_client_close(c);esp_http_client_cleanup(c);
   continue;
  }
  if(code<=0){
   esp_http_client_close(c);esp_http_client_cleanup(c);*err=-5;return NULL;
  }
  *status=code;*err=0;return c;
 }
 *err=-4;return NULL;
}

static int fetch_text(const char *url,char *buf,int cap,int *status){
 int err=0;
 *status=0;
 esp_http_client_handle_t c=http_open(url,status,&err);
 if(!c)return err;
 if(*status!=200){
  esp_http_client_close(c);esp_http_client_cleanup(c);
  return -6;
 }
 int n=0,ret=0;
 while(n<cap-1){
  int r=esp_http_client_read(c,buf+n,cap-1-n);
  if(r<0){ret=-7;break;}
  if(r==0)break;
  n+=r;
 }
 esp_http_client_close(c);esp_http_client_cleanup(c);
 if(ret)return ret;
 if(n>=cap-1)return -8;
 buf[n]=0;
 return n;
}

static bool read_exact(esp_http_client_handle_t c,uint8_t *p,size_t n,int64_t deadline){
 while(n){
  if(esp_timer_get_time()>deadline)return false;
  int r=esp_http_client_read(c,(char*)p,n);
  if(r<=0)return false;
  p+=r;n-=r;
 }
 return true;
}

static bool ends_with_ota(const char *s){
 const char *q=strchr(s,'?');
 size_t n=q?(size_t)(q-s):strlen(s);
 return n>7&&(!strncasecmp(s+n-7,".espota",7)||!strncasecmp(s+n-4,".ota",4));
}

static bool parse_ver(const char *s,unsigned *a,unsigned *b,unsigned *c){
 if(!s)return false;
 if(*s=='v'||*s=='V')s++;
 if(!isdigit((unsigned char)*s)||strspn(s,"0123456789.")!=strlen(s))return false;
 unsigned x,y,z;char extra;
 if(sscanf(s,"%u.%u.%u%c",&x,&y,&z,&extra)!=3)return false;
 *a=x;*b=y;*c=z;return true;
}

static void ota_task(void *arg){
 (void)arg;
 bool locked=false,keep=false;
 uint8_t header[OTA_SIGNED_PREFIX],first[1024];
 uint8_t *buf=NULL;
 char *json=NULL;
 char *url=NULL,msg[180];
 esp_http_client_handle_t c=NULL;
 esp_ota_handle_t handle=0;
 psa_hash_operation_t hctx=PSA_HASH_OPERATION_INIT;
 msg[0]=0;

 if(!maintenance_begin()){set_stage(5,"打印或启动任务尚未完成，请稍后再试");goto finish;}
 locked=true;
 set_stage(1,"正在检查更新源…");
 if(!ensure_network_time()){set_stage(5,"时间同步失败，无法校验 HTTPS 证书，请检查网络后重试");goto finish;}
 url=heap_caps_malloc(OTA_LOC_MAX,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
 if(!url){set_stage(5,"内存不足，请稍后重试");goto finish;}
 const char *src=source[0]?source:OTA_DEFAULT_URL;
 if(strlen(src)>=OTA_LOC_MAX){set_stage(5,"更新源地址过长");goto finish;}
 strcpy(url,src);

 if(!ends_with_ota(src)){
  json=heap_caps_malloc(OTA_JSON_MAX,MALLOC_CAP_SPIRAM);
  if(!json){set_stage(5,"内存不足，请稍后重试");goto finish;}
  int status=0;
  int n=fetch_text(src,json,OTA_JSON_MAX,&status);
  if(n<0){
   if(n==-6){
    if(status==403||status==429)
     snprintf(msg,sizeof msg,"更新源返回 HTTP %d（OnePrint 云端暂时不可用，请稍后重试或改用 .espota 直链）",status);
    else
     snprintf(msg,sizeof msg,"更新源返回 HTTP %d，请检查地址或稍后重试",status);
   }else if(n==-8)snprintf(msg,sizeof msg,"更新源返回内容过大，无法解析");
   else snprintf(msg,sizeof msg,"无法访问更新源（错误 %d），请检查网络后重试",n);
   set_stage(5,msg);goto finish;
  }
  cJSON *root=cJSON_Parse(json);
  heap_caps_free(json);json=NULL;
  if(!root){set_stage(5,"更新源返回内容无法解析，请填写 OnePrint stable.json 地址或 .espota 直链");goto finish;}
  const char *asset=NULL;
  // OnePrint cloud returns one immutable release object, keyed by its hash.
  const char *target=cJSON_GetStringValue(cJSON_GetObjectItem(root,"target"));
  const char *channel=cJSON_GetStringValue(cJSON_GetObjectItem(root,"channel"));
  cJSON *release=cJSON_GetObjectItem(root,"release");
  const char *tag=cJSON_GetStringValue(release?cJSON_GetObjectItem(release,"version"):NULL);
  const char *u=cJSON_GetStringValue(release?cJSON_GetObjectItem(release,"url"):NULL);
  unsigned x,y,z,best_major=0,best_minor=0,best_patch=0;
  if(!parse_ver(esp_app_get_description()->version,&x,&y,&z)){
   cJSON_Delete(root);set_stage(5,"当前版本格式错误");goto finish;
  }
  if(target&&channel&&!strcmp(target,"esp32-oneprinthp-n16r8")&&!strcmp(channel,"stable")&&tag&&u){
   unsigned a,d,e;
   if(parse_ver(tag,&a,&d,&e)&&strlen(tag)<sizeof st.tag){
    asset=u;best_major=a;best_minor=d;best_patch=e;snprintf(st.tag,sizeof st.tag,"%s",tag);
   }
  }
  if(!asset){
   cJSON_Delete(root);set_stage(5,"未找到与本机兼容的稳定版 OnePrintHP OTA 文件");goto finish;
  }
  if(best_major<x||(best_major==x&&(best_minor<y||(best_minor==y&&best_patch<=z)))){
   snprintf(msg,sizeof msg,"当前已是最新版本 V%s（更新源 %s）",esp_app_get_description()->version,st.tag);
   cJSON_Delete(root);set_stage(6,msg);goto finish;
  }
  if(strlen(asset)>=OTA_LOC_MAX){cJSON_Delete(root);set_stage(5,"固件下载地址过长");goto finish;}
  strcpy(url,asset);
  cJSON_Delete(root);
 }

 set_stage(2,"正在连接固件下载地址…");
 int status=0,err=0;
 c=http_open(url,&status,&err);
 if(!c){
  snprintf(msg,sizeof msg,"无法连接固件下载地址（错误 %d），请检查网络或更新源",err);
  set_stage(5,msg);goto finish;
 }
 if(status!=200){
  snprintf(msg,sizeof msg,"固件下载失败（HTTP %d），请稍后重试",status);
  set_stage(5,msg);goto finish;
 }
 const esp_partition_t *slot=esp_ota_get_next_update_partition(NULL);
 int64_t deadline=esp_timer_get_time()+180000000;
 if(!read_exact(c,header,sizeof header,deadline)){set_stage(5,"下载中断，已保留当前版本，请重试");goto finish;}
 uint32_t len=0;memcpy(&len,header+40,4);
 if(!slot||len<1024||len>slot->size||!authorized(header,len)){
  set_stage(5,"固件签名或格式校验未通过，已保留当前版本");goto finish;
 }
 int64_t clen=esp_http_client_get_content_length(c);
 if(clen>0&&(uint64_t)clen!=(uint64_t)len+OTA_SIGNED_PREFIX){
  set_stage(5,"固件大小与签名信息不符，已保留当前版本");goto finish;
 }
 if(!read_exact(c,first,sizeof first,deadline)){set_stage(5,"下载中断，已保留当前版本，请重试");goto finish;}
 char ver[24]={0};
 if(!image_target_ex(first,header,false,ver,sizeof ver)){
  set_stage(5,"目标固件版本未高于当前版本或机型不匹配，已保留当前版本");goto finish;
 }
 if(st.tag[0]){
  const char *tag=st.tag+(st.tag[0]=='v'||st.tag[0]=='V');
  if(strcmp(tag,ver)){set_stage(5,"发布标签与固件版本不一致，已停止升级");goto finish;}
 }
 if(ver[0])snprintf(st.version,sizeof st.version,"%s",ver);
 st.total=len;st.done=0;
 set_stage(2,"正在下载并写入固件…");
 buf=heap_caps_malloc(4096,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
 if(!buf){set_stage(5,"内存不足，请稍后重试");goto finish;}
 if(psa_hash_setup(&hctx,PSA_ALG_SHA_256)!=PSA_SUCCESS||esp_ota_begin(slot,OTA_WITH_SEQUENTIAL_WRITES,&handle)!=ESP_OK){
  set_stage(5,"写入备用分区失败，已保留当前版本");goto finish;
 }
 if(!ota_chunk(&hctx,first,sizeof first,len,header)||esp_ota_write(handle,first,sizeof first)!=ESP_OK){
  set_stage(5,"写入备用分区失败，已保留当前版本");goto finish;
 }
 size_t got=sizeof first;st.done=(unsigned)got;
 while(got<len){
  size_t want=(len-got)>4096?4096:(len-got);
  if(!read_exact(c,buf,want,deadline)){set_stage(5,"下载中断，已保留当前版本，请重试");goto finish;}
  if(!ota_chunk(&hctx,buf,want,len-got,header)||esp_ota_write(handle,buf,want)!=ESP_OK){
   set_stage(5,"写入备用分区失败，已保留当前版本");goto finish;
  }
  got+=want;st.done=(unsigned)got;
 }
 set_stage(3,"正在校验签名并完成写入…");
 if(!ota_digest_ok(&hctx,header)){
  set_stage(5,"固件完整性校验失败，已保留当前版本");goto finish;
 }
 esp_err_t oe=esp_ota_end(handle);handle=0;
 if(oe!=ESP_OK||!ota_slot_ok(slot,len,header)||esp_ota_set_boot_partition(slot)!=ESP_OK){
  set_stage(5,"切换启动分区失败，已保留当前版本");goto finish;
 }
 st.done=st.total;
 snprintf(msg,sizeof msg,"固件 V%s 校验通过，正在重启…",st.version[0]?st.version:"?");
 set_stage(4,msg);
 keep=true;

finish:
 if(c){esp_http_client_close(c);esp_http_client_cleanup(c);}
 if(handle)esp_ota_abort(handle);
 if(buf)heap_caps_free(buf);
 if(json)heap_caps_free(json);
 if(url)heap_caps_free(url);
 psa_hash_abort(&hctx);
 if(locked&&!keep)maintenance_end();
 if(keep){
  vTaskDelay(pdMS_TO_TICKS(1200));
  esp_restart();
 }
 st.busy=false;
 vTaskDelete(NULL);
}

bool ota_start(const char *override,char *msg,size_t cap){
 if(st.busy){snprintf(msg,cap,"已有升级任务正在进行，请稍候");return false;}
 if(override&&override[0]){
  size_t n=strlen(override);
  if(n>=OTA_URL_MAX){snprintf(msg,cap,"更新源地址过长");return false;}
  if(strncasecmp(override,"http://",7)&&strncasecmp(override,"https://",8)){
   snprintf(msg,cap,"更新源地址需以 http:// 或 https:// 开头");return false;
  }
  strcpy(source,override);
 }else source[0]=0;
 memset(st.version,0,sizeof st.version);
 memset(st.tag,0,sizeof st.tag);
 st.msg[0]=0;st.done=st.total=0;
 st.busy=true;st.stage=1;
 if(xTaskCreate(ota_task,"ota_online",16384,NULL,5,NULL)!=pdPASS){
  st.busy=false;st.stage=0;snprintf(msg,cap,"内存不足，无法启动升级任务");return false;
 }
 snprintf(msg,cap,"已开始检查更新");
 return true;
}
