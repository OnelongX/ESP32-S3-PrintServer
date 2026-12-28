// Fixed model sources provide either an OpenPrinting plugin or a raw image.
// Storage verifies the exact size and SHA-256 before replacing either cache.
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "identity.h"
#include "tinf.h"

#define PLUGIN_MAX (256 * 1024)
#define TAR_MAX (512 * 1024)

static bool time_ok(void){ return time(NULL) > 1700000000; }

bool ensure_network_time(void){
 static atomic_flag initializing=ATOMIC_FLAG_INIT;
 if(time_ok())return true;
 if(!atomic_flag_test_and_set(&initializing)){
  if(!esp_sntp_enabled()){
  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_setservername(0,"ntp.aliyun.com");
#if CONFIG_LWIP_SNTP_MAX_SERVERS > 1
  esp_sntp_setservername(1,"time.cloudflare.com");
#endif
#if CONFIG_LWIP_SNTP_MAX_SERVERS > 2
  esp_sntp_setservername(2,"pool.ntp.org");
#endif
  esp_sntp_init();
  }
  atomic_flag_clear(&initializing);
 }
 for(int i=0;i<120&&!time_ok();i++)vTaskDelay(pdMS_TO_TICKS(100));
 return time_ok();
}

static int fetch_url(const char *url,uint8_t *buf,int cap,int *out){
 esp_http_client_config_t cfg={0};
 cfg.url=url;cfg.timeout_ms=20000;cfg.buffer_size=4096;cfg.buffer_size_tx=1024;
 cfg.crt_bundle_attach=esp_crt_bundle_attach;cfg.max_redirection_count=4;
 esp_http_client_handle_t c=esp_http_client_init(&cfg);
 if(!c)return -1;
 int err=0,n=0;
 if(esp_http_client_open(c,0)!=ESP_OK){err=-2;goto done;}
 esp_http_client_fetch_headers(c);
 if(esp_http_client_get_status_code(c)!=200){err=-3;goto done;}
 while(n<cap){
  int r=esp_http_client_read(c,(char*)buf+n,cap-n);
  if(r<0){err=-4;break;}
  if(r==0)break;
  n+=r;
 }
 if(!err&&n<1024)err=-5;
 if(!err)*out=n;
done:
 esp_http_client_close(c);esp_http_client_cleanup(c);
 return err;
}

static size_t tar_size(const uint8_t *p,int n){
 size_t v=0;
 for(int i=0;i<n;i++){
  if(p[i]==0||p[i]==' ')continue;
  if(p[i]<'0'||p[i]>'7')break;
  v=(v<<3)+(size_t)(p[i]-'0');
 }
 return v;
}

static const uint8_t *tar_find(const uint8_t *tar,size_t len,const char *name,size_t *size){
 size_t want=strlen(name),off=0;
 while(off+512<=len){
  const uint8_t *h=tar+off;
  if(!h[0])break;
  size_t sz=tar_size(h+124,12);
  if(off+512+sz>len)break;
  size_t nl=strnlen((const char*)h,100);
  if(sz&&nl>=want&&!memcmp(h+nl-want,name,want)){*size=sz;return tar+off+512;}
  off+=512+((sz+511)&~(size_t)511);
 }
 return NULL;
}

static bool fetch_driver(const driver_entry_t *e,unsigned generation,char *msg,size_t cap){
 uint8_t *plug=NULL,*tar=NULL,*fw=NULL;
 bool ok=false;
 if(!e){
  snprintf(msg,cap,"暂不支持该型号的官方驱动");
  return false;
 }
 if(!e->needs_fw){
  snprintf(msg,cap,"%s %s 无需上传驱动文件，连接后可直接打印",e->brand,e->model);
  return true;
 }
 if(hp_installed(e->id)){
  snprintf(msg,cap,"%s %s 的官方驱动已保存，无需重复获取",e->brand,e->model);
  return true;
 }
 if(!e->fw_name[0]){
  fw=heap_caps_malloc(e->fw_bytes+1,MALLOC_CAP_SPIRAM);
  if(!fw){snprintf(msg,cap,"内存不足，请稍后重试");goto out;}
  int got=0,rc=fetch_url(e->url,fw,e->fw_bytes+1,&got);
  if(rc||got!=(int)e->fw_bytes){snprintf(msg,cap,"固件下载失败，请稍后重试");goto out;}
  extern bool driver_commit(unsigned,driver_id_t,const uint8_t *,size_t);
  if(!driver_commit(generation,e->id,fw,e->fw_bytes)){snprintf(msg,cap,"固件校验未通过或写入失败，请重试");goto out;}
  ok=true;snprintf(msg,cap,"%s 启动固件已校验%s，打印需云端 CUPS 适配",e->model,hp_ram_only(e)?"并缓存至本次关机":"并保存");goto out;
 }
 if(!ensure_network_time()){
  snprintf(msg,cap,"时间同步失败，无法校验 HTTPS 证书；请稍后重试或连板子热点手动导入");
  goto out;
 }
 plug=heap_caps_malloc(PLUGIN_MAX,MALLOC_CAP_SPIRAM);
 tar=heap_caps_malloc(TAR_MAX,MALLOC_CAP_SPIRAM);
 if(!plug||!tar){
  snprintf(msg,cap,"内存不足，请稍后重试");
  goto out;
 }
 int pn=0;
 int rc=fetch_url(e->url,plug,PLUGIN_MAX,&pn);
 if(rc){
  snprintf(msg,cap,"下载失败（%d），请检查开发板网络后重试，或连板子热点手动导入",rc);
  goto out;
 }
 unsigned int tl=TAR_MAX;
 rc=tinf_gzip_uncompress(tar,&tl,plug,(unsigned int)pn);
 if(rc!=TINF_OK){
  snprintf(msg,cap,"官方驱动包解压失败（%d），请稍后重试",rc);
  goto out;
 }
 size_t fz=0;
 const uint8_t *entry=tar_find(tar,tl,e->fw_name,&fz);
 if(!entry){
  snprintf(msg,cap,"官方插件中未找到 %s %s 的驱动文件",e->brand,e->model);
  goto out;
 }
 fw=heap_caps_malloc(e->fw_bytes,MALLOC_CAP_SPIRAM);
 if(!fw){
  snprintf(msg,cap,"内存不足，请稍后重试");
  goto out;
 }
 unsigned int fl=e->fw_bytes;
 rc=tinf_gzip_uncompress(fw,&fl,entry,(unsigned int)fz);
 if(rc!=TINF_OK||fl!=e->fw_bytes){
  snprintf(msg,cap,"驱动文件解压或长度校验失败（%u）",(unsigned)fl);
  goto out;
 }
 extern bool driver_commit(unsigned,driver_id_t,const uint8_t *,size_t);
 if(!driver_commit(generation,e->id,fw,fl)){
  snprintf(msg,cap,"驱动校验未通过或写入失败，请重试");
  goto out;
 }
 ok=true;
 snprintf(msg,cap,"%s %s 启动固件已校验并保存，连接对应型号冷启动时自动发送。",e->brand,e->model);
out:
 if(plug)heap_caps_free(plug);
 if(tar)heap_caps_free(tar);
 if(fw)heap_caps_free(fw);
 return ok;
}

// Fetch and store the official driver for the selected model. Only one fetch
// may run at a time (manual button vs. background auto-fetch).
bool driver_fetch(driver_id_t id,unsigned generation,char *msg,size_t cap){
 static atomic_flag busy=ATOMIC_FLAG_INIT;
 if(atomic_flag_test_and_set(&busy)){
  snprintf(msg,cap,"正在获取其他打印机官方驱动，请稍后重试");
  return false;
 }
 bool ok=fetch_driver(driver_lookup(id),generation,msg,cap);
 atomic_flag_clear(&busy);
 return ok;
}
