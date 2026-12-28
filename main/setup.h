#pragma once
#include "setup_serial.h"

#include "origin.h"
static bool apply_wifi(const char *s,const char *p){
 if(!s||!p||strlen(s)>32||strlen(p)>64)return false;
 wifi_setup_credentials_t cfg={0};
 strcpy(cfg.ssid,s);strcpy(cfg.password,p);
 bool valid=wifi_setup_valid(&cfg);
 wifi_setup_clear(&cfg,sizeof cfg);
 if(!valid)return false;
 wifi_config_t c={0};
 memcpy(c.sta.ssid,s,strlen(s));memcpy(c.sta.password,p,strlen(p));
 c.sta.threshold.authmode=*p?WIFI_AUTH_WPA2_PSK:WIFI_AUTH_OPEN;
 xSemaphoreTake(config_lock,portMAX_DELAY);
 bool ok=change_wifi(&c);
 xSemaphoreGive(config_lock);
 wifi_setup_clear(&c,sizeof c);
 return ok;
}
int setup_connect(const wifi_setup_credentials_t *cfg){
 return apply_wifi(cfg->ssid,cfg->password)?303:503;
}
static SemaphoreHandle_t scan_lock;
static char *scan_reply;
static unsigned next_scan;
static bool scanning;
static void scan_task(void *arg){
 cJSON *networks=scan_networks(),*o=cJSON_CreateObject();
 cJSON_AddStringToObject(o,"state",networks?"ready":"error");
 cJSON_AddItemToObject(o,"networks",networks?networks:cJSON_CreateArray());
 char *reply=cJSON_PrintUnformatted(o);
 cJSON_Delete(o);
 xSemaphoreTake(scan_lock,portMAX_DELAY);
 free(scan_reply);scan_reply=reply;scanning=false;
 xSemaphoreGive(scan_lock);
 vTaskDelete(NULL);
}
int setup_scan(void){
 int code=202;
 xSemaphoreTake(scan_lock,portMAX_DELAY);
 if(!scanning){
  if(seconds()<next_scan)code=429;
  else if(xTaskCreate(scan_task,"wifi_scan",5120,NULL,2,NULL)!=pdPASS)code=503;
  else {scanning=true;next_scan=seconds()+5;}
 }
 xSemaphoreGive(scan_lock);
 return code;
}
bool setup_scan_status(char *json,size_t size){
 xSemaphoreTake(scan_lock,portMAX_DELAY);
 int n=snprintf(json,size,"%s",scanning?"{\"state\":\"busy\",\"networks\":[]}":scan_reply?scan_reply:"{\"state\":\"error\",\"networks\":[]}");
 xSemaphoreGive(scan_lock);
 return n>0&&(size_t)n<size;
}
int setup_result(char *json,size_t size){
 esp_netif_ip_info_t ip={0};
 if(online)esp_netif_get_ip_info(sta,&ip);
 bool pending=trying&&!ip.ip.addr&&(!reason||seconds()-trial_started<20)&&!wifi_recovered;
 const char *state=wifi_recovered?"recovered":ip.ip.addr?"online":pending?"pending":trying?"error":"idle";
 snprintf(json,size,"{\"state\":\"%s\",\"ip\":\"" IPSTR "\",\"reason\":%u,\"setup\":true}",state,IP2STR(&ip.ip),reason);
 return pending?202:200;
}
extern const char setup_page[] asm("_binary_setup_html_start");
static esp_err_t setup_http(httpd_req_t *r){
 if(r->method==HTTP_POST&&!same_origin(r))return httpd_resp_send_err(r,HTTPD_403_FORBIDDEN,"origin");
 httpd_resp_set_hdr(r,"Cache-Control","no-store");
 httpd_resp_set_type(r,"application/json");
 if(!strcmp(r->uri,"/setup")){
  httpd_resp_set_type(r,"text/html; charset=utf-8");
  httpd_resp_set_hdr(r,"Cache-Control","no-store");
  return httpd_resp_sendstr(r,setup_page);
 }
 if(!strcmp(r->uri,"/setup/connect")){
  char form[512],type[96];
  if(!r->content_len||r->content_len>=sizeof form||
     httpd_req_get_hdr_value_str(r,"Content-Type",type,sizeof type)!=ESP_OK||
     strncasecmp(type,"application/x-www-form-urlencoded",33)||(type[33]&&type[33]!=';'))
   return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"form");
  size_t n=0;
  while(n<r->content_len){
   int got=httpd_req_recv(r,form+n,r->content_len-n);
   if(got<=0){wifi_setup_clear(form,sizeof form);return ESP_FAIL;}
   n+=got;
  }
  wifi_setup_credentials_t cfg={0};
  int code=setup_form(form,n,&cfg)?setup_connect(&cfg):400;
  wifi_setup_clear(form,sizeof form);wifi_setup_clear(&cfg,sizeof cfg);
  if(code==303){
   httpd_resp_set_status(r,"303 See Other");httpd_resp_set_hdr(r,"Location","/setup/result");
  }else httpd_resp_set_status(r,code==400?"400 Bad Request":"503 Service Unavailable");
  return httpd_resp_send(r,NULL,0);
 }
 if(!strncmp(r->uri,"/setup/result",13)){
  char json[160];
  int code=setup_result(json,sizeof json);
  if(code==202)httpd_resp_set_status(r,"202 Accepted");
  if(r->method==HTTP_HEAD)return httpd_resp_send(r,NULL,0);
  char accept[80];
  if(httpd_req_get_hdr_value_str(r,"Accept",accept,sizeof accept)==ESP_OK&&strstr(accept,"application/json"))
   return httpd_resp_sendstr(r,json);
  httpd_resp_set_type(r,"text/html; charset=utf-8");
  char page[512];
  snprintf(page,sizeof page,"<!doctype html><meta charset=utf-8>%s<h2>OnePrintHP · 配网结果</h2><pre>%s</pre><a href='/#/settings/network'>查看网络设置</a>",code==202?"<meta http-equiv=refresh content=2>":"",json);
  return httpd_resp_sendstr(r,page);
 }
 if(!from_ap(r)&&!httpd_req_get_hdr_value_len(r,"X-OnePrint-Setup"))return httpd_resp_send_err(r,HTTPD_403_FORBIDDEN,"use setup page");
 if(r->method==HTTP_POST){
  int code=setup_scan();
  httpd_resp_set_status(r,code==202?"202 Accepted":code==429?"429 Too Many Requests":"503 Service Unavailable");
  return httpd_resp_sendstr(r,code==202?"{\"state\":\"pending\"}":"{\"state\":\"error\"}");
 }
 char *body=malloc(SETUP_JSON_SIZE);
 esp_err_t err=body&&setup_scan_status(body,SETUP_JSON_SIZE)?httpd_resp_sendstr(r,body):httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"scan");
 free(body);return err;
}
static void start_setup(httpd_handle_t server){
 scan_lock=xSemaphoreCreateMutex();
 ESP_ERROR_CHECK(scan_lock?ESP_OK:ESP_ERR_NO_MEM);
 const char *paths[]={"/setup","/setup/scan-status","/setup/result","/setup/result","/setup/scan","/setup/connect"};
 for(int i=0;i<6;i++){
  httpd_uri_t route={.uri=paths[i],.method=i<3?HTTP_GET:i==3?HTTP_HEAD:HTTP_POST,.handler=setup_http};
  ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
 }
 setup_serial_start();
}
