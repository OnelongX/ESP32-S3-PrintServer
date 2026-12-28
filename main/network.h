#include "cups.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "esp_ota_ops.h"
static volatile bool online,trying,linked;
bool station_online(void){return online;}
static volatile unsigned lost,dhcp_retries;
static volatile unsigned reason,start_sec;
static SemaphoreHandle_t config_lock;
static unsigned seconds(void){return esp_timer_get_time()/1000000;}
// Rebuild the queue from the connected printer on every boot. A saved
// model preference from older firmware must never trigger a download.
static char auto_key[12]="",auto_msg[160]="";
static uint8_t auto_state;
static unsigned auto_generation,auto_fails,auto_usb;
static bool auto_worker,prefetch;
extern bool driver_fetch(driver_id_t,unsigned,char*,size_t);
static const driver_entry_t *cold_printer(void){
 usb_report_t p;get_report(&p);
 const driver_entry_t *e=driver_lookup(driver_for(p.vendor,p.product));
 return e&&e->needs_fw&&!hp_installed(e->id)&&firmware_target(e->id)?e:NULL;
}
// config_lock serializes automatic scheduling, manual retry and cancellation.
static bool auto_set(const char *key){
 const driver_entry_t *e=driver_from_key(key);
 unsigned usb=e?firmware_target(e->id):0;
 if(key&&*key&&(!e||!e->needs_fw||!usb||hp_installed(e->id)||!auto_worker))return false;
 if(e&&!prefetch&&auto_usb==usb&&(auto_state==1||auto_state==2))return true;
 prefetch=false;
 auto_generation++;auto_fails=0;auto_msg[0]=0;
 if(e)auto_usb=usb;
 auto_state=e?1:0;
 snprintf(auto_key,sizeof auto_key,"%s",e?e->key:"");
 return true;
}
// Explicit preloads use the download worker and validated storage only.
// No USB transfer is requested here. prepare() owns cold-start delivery.
static bool preload_set(const driver_entry_t *e,const char *expected){
 if(!auto_worker||!e||!e->needs_fw||hp_installed(e->id)||cold_printer()||
    auto_state==1||auto_state==2)return false;
 const char *current=hp_ram_only(e)?hp_ram_key():hp_installed_key();
 if(strcmp(expected,*current?current:"empty"))return false;
 auto_set(NULL);
 prefetch=true;auto_state=1;
 snprintf(auto_key,sizeof auto_key,"%s",e->key);
 return true;
}
static void auto_sync(void){
 const driver_entry_t *e=cold_printer();
 if(prefetch){
  if(!e)return;
  if((auto_state==1||auto_state==2)&&!strcmp(e->key,auto_key))return;
  auto_set(NULL);
 }
 if(e){
  if(auto_usb!=firmware_target(e->id))auto_set(e->key);
 }else if(auto_state&&auto_state!=3)auto_set(NULL);
}
bool driver_commit(unsigned generation,driver_id_t id,const uint8_t *buf,size_t n){
 xSemaphoreTake(config_lock,portMAX_DELAY);
 const driver_entry_t *requested=driver_from_key(auto_key);
 bool ok=auto_generation==generation&&auto_state==2&&requested&&requested->id==id;
 if(ok&&prefetch){
  const driver_entry_t *cold=cold_printer();
  ok=!cold||cold==requested;
 }else if(ok)ok=auto_usb&&auto_usb==firmware_target(id);
 if(ok)ok=hp_store(id,buf,n);
 xSemaphoreGive(config_lock);
 return ok;
}
static void auto_loop(void *arg){
 for(;;){
  const driver_entry_t *e=NULL;
  xSemaphoreTake(config_lock,portMAX_DELAY);
  auto_sync();
  unsigned gen=auto_generation;
  if(online&&auto_state==1&&(e=driver_from_key(auto_key))&&(prefetch||firmware_target(e->id)==auto_usb))auto_state=2;
  else e=NULL;
  xSemaphoreGive(config_lock);
  if(e){
   char msg[160]={0};
   bool ok=driver_fetch(e->id,gen,msg,sizeof msg),retry=false;
   xSemaphoreTake(config_lock,portMAX_DELAY);
   if(gen==auto_generation){
    snprintf(auto_msg,sizeof auto_msg,"%s",msg);
    if(ok||(online&&++auto_fails>=3))auto_state=ok?3:4;
    else{auto_state=1;retry=true;}
   }
   xSemaphoreGive(config_lock);
   if(retry)vTaskDelay(pdMS_TO_TICKS(4000));
  }
  vTaskDelay(pdMS_TO_TICKS(1000));
 }
}
static void auto_report(cJSON *diag){
 xSemaphoreTake(config_lock,portMAX_DELAY);
 const char *st=auto_state==1?"pending":auto_state==2?"fetching":auto_state==3?"done":auto_state==4?"error":"";
 cJSON_AddStringToObject(diag,"autoDriver",st);
 cJSON_AddStringToObject(diag,"autoKey",auto_state?auto_key:"");
 cJSON_AddStringToObject(diag,"autoMsg",auto_state?auto_msg:"");
 cJSON_AddNumberToObject(diag,"autoGeneration",auto_generation);
 cJSON_AddBoolToObject(diag,"prefetch",prefetch);
 xSemaphoreGive(config_lock);
}
static void event(void *ctx,esp_event_base_t base,int32_t id,void *p){
 if(base==IP_EVENT && id==IP_EVENT_STA_GOT_IP){
  online=linked=true;reason=0;
  ip_event_got_ip_t *got=p;
  ESP_LOGI("LAN","Home IP " IPSTR,IP2STR(&got->ip_info.ip));
 }else if(base==IP_EVENT){online=false;linked=false;}
 else if(id==WIFI_EVENT_STA_CONNECTED){linked=true;reason=0;start_sec=seconds();}
 else if(id==WIFI_EVENT_STA_DISCONNECTED){
  if(online)lost++;
  online=linked=false;
  unsigned why=((wifi_event_sta_disconnected_t*)p)->reason;
  if(why!=WIFI_REASON_ASSOC_LEAVE&&why!=WIFI_REASON_AUTH_LEAVE)reason=why;
 }
}
// A failed change from a working LAN must not strand the device.
// Keep a fallback only until the replacement obtains a DHCP lease.
static wifi_config_t fallback;
static bool trial;
static volatile bool wifi_recovered;
static volatile unsigned trial_started;
static bool save_fallback(bool save){
 nvs_handle_t h;
 if(nvs_open("printbridge",NVS_READWRITE,&h)!=ESP_OK)return false;
 esp_err_t err=save?nvs_set_blob(h,"last_sta",&fallback,sizeof fallback):nvs_erase_key(h,"last_sta");
 if(err==ESP_ERR_NVS_NOT_FOUND&&!save)err=ESP_OK;
 if(err==ESP_OK)err=nvs_commit(h);
 nvs_close(h);return err==ESP_OK;
}
static bool restore_wifi(void){
 if(esp_wifi_set_config(WIFI_IF_STA,&fallback)!=ESP_OK)return false;
 trial=false;wifi_recovered=true;
 if(!save_fallback(false))ESP_LOGW("LAN","cannot clear Wi-Fi fallback");
 memset(&fallback,0,sizeof fallback);
 return true;
}
static void recover_wifi_on_boot(void){
 nvs_handle_t h;size_t n=sizeof fallback;
 if(nvs_open("printbridge",NVS_READONLY,&h)!=ESP_OK)return;
 bool found=nvs_get_blob(h,"last_sta",&fallback,&n)==ESP_OK&&n==sizeof fallback;
 nvs_close(h);
 if(found&&!restore_wifi())ESP_LOGW("LAN","cannot restore Wi-Fi fallback");
}
static bool change_wifi(wifi_config_t *c){
 if(!trial&&online){
  if(esp_wifi_get_config(WIFI_IF_STA,&fallback)!=ESP_OK||!save_fallback(true))return false;
  trial=true;
 }
 trial_started=seconds();wifi_recovered=false;
 trying=false;online=linked=false;esp_wifi_disconnect();
 bool ok=esp_wifi_set_config(WIFI_IF_STA,c)==ESP_OK;
 if(!ok&&trial)restore_wifi();
 reason=0;start_sec=seconds();trying=ok||wifi_recovered;
 if(trying)esp_wifi_connect();
 return ok;
}
static void connect_loop(void *p){
 for(;;){
  if(xSemaphoreTake(config_lock,pdMS_TO_TICKS(1000))){
   if(trial&&online&&save_fallback(false)){
    trial=false;memset(&fallback,0,sizeof fallback);
   }
   if(trial&&!online&&seconds()-trial_started>=65){
    esp_wifi_disconnect();linked=false;
    if(restore_wifi()){reason=0;start_sec=seconds();trying=true;esp_wifi_connect();}
   }
   if(trying&&!online&&linked&&seconds()-start_sec>=30){
    dhcp_retries++;start_sec=seconds();
    esp_wifi_disconnect();linked=false;
   }
   if(trying&&!online&&!linked && (!start_sec||seconds()-start_sec>=12)){
    start_sec=seconds();esp_wifi_connect();
   }
   xSemaphoreGive(config_lock);
  }
  vTaskDelay(pdMS_TO_TICKS(1000));
 }
}
static esp_err_t json_reply(httpd_req_t *r,cJSON *obj){
 char *body=cJSON_PrintUnformatted(obj);cJSON_Delete(obj);
 if(!body)return httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"memory");
 httpd_resp_set_type(r,"application/json");
 httpd_resp_set_hdr(r,"Cache-Control","no-store");
 esp_err_t ret=httpd_resp_sendstr(r,body);free(body);return ret;
}
static cJSON *scan_networks(void){
 if(!xSemaphoreTake(config_lock,pdMS_TO_TICKS(500)))return NULL;
 wifi_scan_config_t opts={.scan_type=WIFI_SCAN_TYPE_ACTIVE,.scan_time.active={.min=40,.max=110}};
 esp_err_t e=esp_wifi_scan_start(&opts,true);
 uint16_t n=24;
 wifi_ap_record_t *rows=calloc(n,sizeof(*rows));
 if(e==ESP_OK){
  if(rows)e=esp_wifi_scan_get_ap_records(&n,rows);
  else {esp_wifi_clear_ap_list();e=ESP_ERR_NO_MEM;}
 }
 xSemaphoreGive(config_lock);
 if(e!=ESP_OK){free(rows);return NULL;}
 cJSON *res=cJSON_CreateArray();
 for(int i=0;i<n;i++){
  const char *name=(char*)rows[i].ssid;
  if(!name[0]||!strcmp(name,apname))continue;
  bool dup=false;
  for(int j=0;j<i;j++)if(!strcmp(name,(char*)rows[j].ssid)){dup=true;break;}
  if(dup)continue;
  cJSON *row=cJSON_CreateObject();
  cJSON_AddStringToObject(row,"ssid",name);
  cJSON_AddNumberToObject(row,"rssi",rows[i].rssi);
  int a=rows[i].authmode;
  cJSON_AddBoolToObject(row,"secure",a!=WIFI_AUTH_OPEN);
  cJSON_AddBoolToObject(row,"supported",a==WIFI_AUTH_OPEN||a==WIFI_AUTH_WPA2_PSK||a==WIFI_AUTH_WPA_WPA2_PSK||a==WIFI_AUTH_WPA2_WPA3_PSK||a==WIFI_AUTH_WPA3_PSK);
  cJSON_AddItemToArray(res,row);
 }
 free(rows);return res;
}
static esp_err_t list_networks(httpd_req_t *r){
 cJSON *list=scan_networks();return list?json_reply(r,list):httpd_resp_sendstr(r,"null");
}
static esp_err_t report(httpd_req_t *r,bool hotspot){
 esp_netif_ip_info_t ip={0};
 if(online)esp_netif_get_ip_info(sta,&ip);
 wifi_config_t c={0};esp_wifi_get_config(WIFI_IF_STA,&c);
 char addr[24],ssid[33]={0};
 memcpy(ssid,c.sta.ssid,32);
 snprintf(addr,sizeof addr,IPSTR,IP2STR(&ip.ip));
 cJSON *res=cJSON_CreateObject();
 cJSON_AddNumberToObject(res,"state",status());cJSON_AddNumberToObject(res,"jobs",jobs());
 extern int web_result(unsigned);
 cJSON *recent=cJSON_AddArrayToObject(res,"webResults");
 for(unsigned i=0;i<8;i++){
  int result=web_result(i);
  if(result)cJSON_AddItemToArray(recent,cJSON_CreateNumber(result));
 }
 native_metrics_t t;
 cJSON_AddBoolToObject(res,"native_busy",metrics(&t));
 cJSON_AddNumberToObject(res,"usbGeneration",printer_generation());
 cJSON_AddBoolToObject(res,"hdCapable",printer_hd());
 cJSON_AddNumberToObject(res,"net_ms",t.net_ms);
 cJSON_AddNumberToObject(res,"convert_ms",t.convert_ms);
 cJSON_AddNumberToObject(res,"usb_ms",t.usb_ms);
 if(t.pages){
  cJSON *job=cJSON_AddObjectToObject(res,"lastJob");
  cJSON_AddNumberToObject(job,"pages",t.pages);
  cJSON_AddNumberToObject(job,"totalMs",t.total_ms);
  cJSON_AddNumberToObject(job,"lastDpi",t.raster.dpi);
  cJSON_AddNumberToObject(job,"lastBpp",t.raster.bpp);
  cJSON_AddNumberToObject(job,"bytes",t.raster.bytes);
  cJSON_AddBoolToObject(job,"dual",t.raster.dual);
 }
 cJSON_AddBoolToObject(res,"ap",hotspot);
 cJSON_AddBoolToObject(res,"wifiRecovered",wifi_recovered);
 cJSON_AddStringToObject(res,"ip",addr);
 cJSON_AddStringToObject(res,"ssid",ssid);
 cJSON_AddStringToObject(res,"apname",apname);
 const char *phase=ip.ip.addr?"online":!trying?"idle":linked?"dhcp":reason?"retry":"joining";
 cJSON_AddStringToObject(res,"phase",phase);
 cJSON *drivers=cJSON_AddArrayToObject(res,"drivers");
 for(unsigned i=0;i<DRIVER_COUNT;i++){
  const driver_entry_t *d=&driver_table[i];
  cJSON *row=cJSON_CreateObject();
  cJSON_AddStringToObject(row,"key",d->key);
  cJSON_AddStringToObject(row,"brand",d->brand);
  cJSON_AddStringToObject(row,"model",d->model);
  cJSON_AddStringToObject(row,"usb",d->usb);
  cJSON_AddBoolToObject(row,"download",d->needs_fw);
  cJSON_AddBoolToObject(row,"localPrint",d->local_print);
  if(d->needs_fw){
   cJSON_AddStringToObject(row,"file",d->fw_name);
   cJSON_AddNumberToObject(row,"bytes",d->fw_bytes);
   if(hp_ram_only(d))cJSON_AddBoolToObject(row,"ramOnly",true);
  }
  cJSON_AddItemToArray(drivers,row);
 }
 cups_status(res);
 diagnostics(res,phase,reason);
 cJSON *diag=cJSON_GetObjectItem(res,"diagnostics");
 if(diag){
  cJSON_AddNumberToObject(diag,"wifiLosses",lost);
  cJSON_AddNumberToObject(diag,"dhcpRetries",dhcp_retries);
  cJSON_AddStringToObject(diag,"partition",esp_ota_get_running_partition()->label);
  esp_ota_img_states_t boot_state;
  bool confirmed=esp_ota_get_state_partition(esp_ota_get_running_partition(),&boot_state)==ESP_OK&&boot_state==ESP_OTA_IMG_VALID;
  cJSON_AddBoolToObject(diag,"bootConfirmed",confirmed);
  extern void ota_report(cJSON *);
  ota_report(diag);
  auto_report(diag);
  cJSON_AddBoolToObject(diag,"portalDns",portal_dns_ok);
 }
 cJSON_AddNumberToObject(res,"elapsed",seconds()-start_sec);
 cJSON_AddNumberToObject(res,"reason",reason);
 return json_reply(r,res);
}
