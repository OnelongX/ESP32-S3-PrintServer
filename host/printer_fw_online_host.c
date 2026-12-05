#define PRINTER_FW_ONLINE_HOST_TEST
#include "../src/printer_fw_online.c"
#include <stdio.h>
#include <string.h>
static unsigned checks,failures;
#define CHECK(x) do {checks++;if(!(x)){failures++;fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
static int64_t now,step,headers;
static int status,read_error;
static size_t length,position,progress_calls,cancel_at,expected_total;
static bool chunked;
static bool init_fail,open_fail,complete,nvs_fail,get_fail,set_fail,commit_fail;
static unsigned closes,cleanups,nvs_closes;
static uint8_t saved,pending;
static const char *observed_url;
static void reset(void) {
 now=0;step=1;expected_total=129143;headers=129143;status=200;read_error=0;length=129143;position=0;
 progress_calls=0;cancel_at=(size_t)-1;init_fail=open_fail=nvs_fail=set_fail=commit_fail=false;
 complete=true;chunked=false;get_fail=true;closes=cleanups=nvs_closes=0;saved=pending=0;observed_url=NULL;
}
static int64_t esp_timer_get_time(void){now+=step;return now;}
static esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c){
 CHECK(c->disable_auto_redirect);CHECK(c->timeout_ms>0 && c->timeout_ms<=5000);
 CHECK(c->buffer_size<=4096);CHECK(!c->keep_alive_enable);observed_url=c->url;return init_fail?NULL:(void*)1;
}
static int esp_http_client_open(void*h,int n){CHECK(h==(void*)1);CHECK(n==0);return open_fail?ESP_FAIL:ESP_OK;}
static int64_t esp_http_client_fetch_headers(void*h){(void)h;return headers;}
static bool esp_http_client_is_chunked_response(void*h){(void)h;return chunked;}
static int esp_http_client_get_status_code(void*h){(void)h;return status;}
static int esp_http_client_read(void*h,char*b,int n){(void)h;if(read_error)return read_error;size_t r=length-position;if(r>(size_t)n)r=(size_t)n;if(r>1000)r=1000;memset(b,0x5a,r);position+=r;return (int)r;}
static bool esp_http_client_is_complete_data_received(void*h){(void)h;return complete && position==length;}
static int esp_http_client_close(void*h){CHECK(h==(void*)1);closes++;return ESP_OK;}
static int esp_http_client_cleanup(void*h){CHECK(h==(void*)1);cleanups++;return ESP_OK;}
static int nvs_open(const char*n,int mode,nvs_handle_t*h){CHECK(!strcmp(n,"printer_fw_auto"));CHECK(mode==NVS_READONLY || mode==NVS_READWRITE);*h=7;return nvs_fail?ESP_FAIL:ESP_OK;}
static int nvs_get_u8(nvs_handle_t h,const char*k,uint8_t*v){CHECK(h==7);CHECK(!strcmp(k,"enabled"));*v=saved;return get_fail?ESP_FAIL:ESP_OK;}
static int nvs_set_u8(nvs_handle_t h,const char*k,uint8_t v){CHECK(h==7);CHECK(!strcmp(k,"enabled"));pending=v;return set_fail?ESP_FAIL:ESP_OK;}
static int nvs_commit(nvs_handle_t h){CHECK(h==7);if(commit_fail)return ESP_FAIL;saved=pending;return ESP_OK;}
static void nvs_close(nvs_handle_t h){CHECK(h==7);nvs_closes++;}
static bool progress(size_t n,size_t total,void*arg){CHECK(arg==(void*)2);CHECK(n<=total);CHECK(total==expected_total);progress_calls++;return n<cancel_at;}
int main(void){
 uint8_t data[129144];const printer_fw_profile_t*p=printer_fw_profile(0x03f0,0x4117);
 reset();CHECK(!strcmp(printer_fw_source(0x03f0,0x4117),"http://oleg.wl500g.info/hplj/sihp1018.dl"));
 CHECK(strstr(printer_fw_source(0x03f0,0x2b17),"sihp1020.dl"));CHECK(!printer_fw_source(0x03f0,0x4817));CHECK(!printer_fw_source(0x04a9,0x4117));
 reset();CHECK(!printer_fw_download(p,data,progress,(void*)2));CHECK(position==p->length);CHECK(closes==1 && cleanups==1);CHECK(progress_calls>2);CHECK(data[0]==0x5a && data[p->length-1]==0x5a);
 reset();const printer_fw_profile_t *p1020=printer_fw_profile(0x03f0,0x2b17);headers=length=expected_total=p1020->length;
 CHECK(!printer_fw_download(p1020,data,progress,(void*)2));CHECK(position==p1020->length);CHECK(!strcmp(observed_url,printer_fw_source(0x03f0,0x2b17)));CHECK(cleanups==1);
 reset();printer_fw_profile_t forged=*p;CHECK(printer_fw_download(&forged,data,progress,(void*)2));CHECK(!cleanups);
 reset();headers=0;chunked=true;CHECK(!printer_fw_download(p,data,progress,(void*)2));CHECK(cleanups==1);
 for(unsigned i=0;i<14;i++){
  reset();data[p->length]=0x12;
  switch(i){case 0:init_fail=true;break;case 1:open_fail=true;break;case 2:status=302;break;case 3:status=404;break;case 4:headers--;break;case 5:length--;break;case 6:headers=0;chunked=true;length++;break;case 7:complete=false;break;case 8:read_error=-1;break;case 9:cancel_at=2000;break;case 10:step=45000000;break;case 11:headers=-2;break;case 12:cancel_at=0;break;case 13:headers=-1;chunked=true;break;}
  CHECK(printer_fw_download(p,data,progress,(void*)2)!=NULL);CHECK(data[p->length]==0x12);CHECK(cleanups==((init_fail || i==12)?0u:1u));
  if(i==2 || i==3 || i==4 || i==11 || i==13)CHECK(position==0);
 }
 reset();CHECK(printer_fw_download(NULL,data,progress,(void*)2));CHECK(!cleanups);
 reset();CHECK(!printer_fw_auto_load());CHECK(nvs_closes==1);
 reset();get_fail=false;saved=1;CHECK(printer_fw_auto_load());saved=2;CHECK(!printer_fw_auto_load());
 reset();CHECK(printer_fw_auto_save(true));CHECK(saved==1);CHECK(printer_fw_auto_save(false));CHECK(saved==0);
 for(unsigned i=0;i<3;i++){reset();if(i==0)nvs_fail=true;if(i==1)set_fail=true;if(i==2)commit_fail=true;CHECK(!printer_fw_auto_save(true));CHECK(saved==0);CHECK(nvs_closes==(i?1u:0u));}
 printf("printer_fw_online: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
