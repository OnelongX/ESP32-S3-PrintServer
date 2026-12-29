#define PRINTER_FW_ONLINE_HOST_TEST
#include "../src/printer_fw_online.c"
#include <openssl/sha.h>
#include <openssl/evp.h>
static unsigned checks,failures;
#define CHECK(x) do {checks++;if(!(x)){failures++;fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
static int64_t now,headers;
static const char *bytes;
static size_t length,position;
static bool network_complete,chunked,conditional;
static int status,reads,closed,manifest_status=200;
static uint8_t saved;
static bool sequence, unchanged;
static unsigned manifests, artifacts, auth_headers, mirrors;
static bool mirror_request;
static char wire[PFW_WIRE_LIMIT];
static char firmware[129143];
static revision_t revisions[2];
static uint8_t secret[32], random_byte=0x5a;
static bool has_secret;
static esp_http_client_config_t config;
static int64_t esp_timer_get_time(void){return ++now;}
static int esp_crt_bundle_attach(void *unused){(void)unused;return ESP_OK;}
static esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c){
 CHECK(c->disable_auto_redirect && c->crt_bundle_attach==esp_crt_bundle_attach);
 config=*c;
 // The existing unauthenticated HP fallback is a separate transport.
 // Simulate an unavailable mirror so the original API error is preserved.
 mirror_request=sequence && !strcmp(c->url,"http://oleg.wl500g.info/hplj/sihp1018.dl");
 if(mirror_request) {
  mirrors++;status=404;position=length=headers=0;return (void *)1;
 }
 CHECK(!strncmp(c->url,"https://api.oneprint.cloud/",sizeof("https://api.oneprint.cloud/")-1));
 if(sequence) {
  position=0;
  if(strstr(c->url,"/adapters/")) {
   CHECK(!strcmp(c->url,PFW_ADAPTER_ROOT "/api/v1/device/adapters/03f0-4117.json"));
   manifests++;bytes=wire;length=strlen(wire);status=unchanged?304:manifest_status;
  } else {
   CHECK(!strcmp(c->url,PFW_ADAPTER_ROOT "/api/v1/device/firmware/v1/5aeaca1afb6c9e0baa8f20b70b8b5c49701b6b5a97f1014ad750227d71548cf6.dl"));
   artifacts++;bytes=firmware;length=sizeof firmware;status=200;
  }
  headers=(int64_t)length;
 }
 return (void *)1;
}
static esp_err_t esp_http_client_set_header(esp_http_client_handle_t h,const char*k,const char*v){(void)h;CHECK(!mirror_request);if(!strcmp(k,"Authorization")) {
  CHECK(!strcmp(v,"Bearer 5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a"));auth_headers++;
 } else { CHECK(!strcmp(k,"If-None-Match")&&!strcmp(v,"\"abc\""));conditional=true; }return ESP_OK;}
static int esp_http_client_open(esp_http_client_handle_t h,int n){CHECK(h==(void*)1 && n==0);return ESP_OK;}
static int64_t esp_http_client_fetch_headers(esp_http_client_handle_t h){(void)h;esp_http_client_event_t e={HTTP_EVENT_ON_HEADER,"ETag","\"abc\"",config.user_data};config.event_handler(&e);return headers;}
static bool esp_http_client_is_chunked_response(esp_http_client_handle_t h){(void)h;return chunked;}
static int esp_http_client_get_status_code(esp_http_client_handle_t h){(void)h;return status;}
static int esp_http_client_read(esp_http_client_handle_t h,char *b,int n){(void)h;reads++;size_t k=length-position;if(k>(size_t)n)k=n;memcpy(b,bytes+position,k);position+=k;return (int)k;}
static bool esp_http_client_is_complete_data_received(esp_http_client_handle_t h){(void)h;return network_complete;}
static int esp_http_client_close(esp_http_client_handle_t h){CHECK(h==(void*)1);closed++;return ESP_OK;}
static int esp_http_client_cleanup(esp_http_client_handle_t h){CHECK(h==(void*)1);return ESP_OK;}
static int nvs_open(const char*n,int mode,nvs_handle_t*h){CHECK((!strcmp(n,AUTO_NS)||!strcmp(n,AUTH_NS)) && (mode==NVS_READONLY || mode==NVS_READWRITE));*h=!strcmp(n,AUTH_NS)?2:1;return ESP_OK;}
static int nvs_get_u8(nvs_handle_t h,const char*k,uint8_t*v){CHECK(h==1 && !strcmp(k,"opt_in_v1"));*v=saved;return ESP_OK;}
static int nvs_set_u8(nvs_handle_t h,const char*k,uint8_t v){CHECK(h==1 && !strcmp(k,"opt_in_v1"));saved=v;return ESP_OK;}
static revision_t *record(const char *k){CHECK(!strcmp(k,"r4117") || !strcmp(k,"r2b17"));return &revisions[!strcmp(k,"r2b17")];}
static int nvs_get_blob(nvs_handle_t h,const char*k,void*v,size_t*n){if(h==2){CHECK(!strcmp(k,AUTH_KEY) && *n==32);if(!has_secret)return ESP_ERR_NVS_NOT_FOUND;memcpy(v,secret,32);return ESP_OK;}CHECK(h==1 && *n==sizeof(revision_t));if(!record(k)->revision)return ESP_ERR_NVS_NOT_FOUND;memcpy(v,record(k),*n);return ESP_OK;}
static int nvs_set_blob(nvs_handle_t h,const char*k,const void*v,size_t n){if(h==2){CHECK(!strcmp(k,AUTH_KEY) && n==32);memcpy(secret,v,32);has_secret=true;return ESP_OK;}CHECK(h==1 && n==sizeof(revision_t));memcpy(record(k),v,n);return ESP_OK;}
static int nvs_commit(nvs_handle_t h){CHECK(h==1 || h==2);return ESP_OK;}
static void nvs_close(nvs_handle_t h){CHECK(h==1 || h==2);}
static void esp_fill_random(void *p,size_t n){memset(p,random_byte++,n);}
static bool enrollment_hash(const char *token,uint8_t hash[32]){return SHA256((const unsigned char *)token,64,hash)!=NULL;}
// Real P-256 envelope verification is tested by the issuer and the live API tests.
static bool verify_envelope(const printer_fw_envelope_t *e,uint8_t hash[32]){return e->signature[0]==0 && SHA256(e->data,e->length,hash)!=NULL;}
static bool progress(size_t n,size_t total,void*arg){(void)arg;CHECK(!total||n<=total);return true;}
static void reset(void){now=0;headers=length=4;bytes="test";position=0;network_complete=true;chunked=conditional=false;status=200;reads=closed=0;}
static const char *get(uint8_t *data,size_t cap,size_t exact,const char *etag,size_t *got){
 headers_t h={0};bool unchanged;const char *ret=receive(PFW_ADAPTER_ROOT "/test",etag,NULL,&h,data,cap,exact,got,&unchanged,5000,progress,NULL);
 CHECK(!strcmp(h.etag,"\"abc\""));CHECK(closed==1);CHECK(unchanged==(status==304 && etag!=NULL));return ret;
}
static void make_wire(const char *pid,unsigned revision,bool with_artifact,bool wrong_signature){
 char payload[512], b64[1024], sig64[96]; uint8_t sig[64]={0}; sig[0]=wrong_signature;
 const char *artifact=with_artifact ?
  "{\"url\":\"" PFW_ADAPTER_ROOT "/api/v1/device/firmware/v1/5aeaca1afb6c9e0baa8f20b70b8b5c49701b6b5a97f1014ad750227d71548cf6.dl\",\"size\":129143,\"sha256\":\"5aeaca1afb6c9e0baa8f20b70b8b5c49701b6b5a97f1014ad750227d71548cf6\"}" : "null";
 int n=snprintf(payload,sizeof payload,"{\"schema\":1,\"revision\":%u,\"not_before\":1735689600,\"expires_at\":4102444800,\"vid\":\"03f0\",\"pid\":\"%s\",\"artifact\":%s}",revision,pid,artifact);
 CHECK(n>0 && (size_t)n<sizeof payload);
 EVP_EncodeBlock((unsigned char *)b64,(unsigned char *)payload,n);
 EVP_EncodeBlock((unsigned char *)sig64,sig,sizeof sig);
 snprintf(wire,sizeof wire,"{\"key_id\":\"oneprint-v1\",\"payload\":\"%s\",\"signature\":\"%s\"}",b64,sig64);
}
static void sequence_tests(const printer_fw_profile_t *p){
 static uint8_t data[sizeof firmware];
 reset();sequence=true;memset(firmware,0x5a,sizeof firmware);
 make_wire("4117",8,false,false);
 const char *missing=printer_fw_download(p,data,progress,NULL);
 CHECK(missing && strstr(missing,"device not enrolled") && manifests==0);
 char enrollment[65], second[65];
 CHECK(printer_fw_auth_id(enrollment,false));
 CHECK(printer_fw_auth_id(second,false) && !strcmp(enrollment,second));
 CHECK(!strcmp(enrollment,"0e53aae2eabd575555371f862cb885ff20472caced1f5e8fc80291b2f03dcab6"));
 const char *err=printer_fw_download(p,data,progress,NULL);
 CHECK(err && strstr(err,"no approved"));CHECK(manifests==1 && !artifacts);
 unchanged=true;err=printer_fw_download(p,data,progress,NULL);CHECK(err && strstr(err,"no approved"));CHECK(manifests==2 && !artifacts && conditional);
 unchanged=false;make_wire("2b17",9,false,false);
 err=printer_fw_download(p,data,progress,NULL);CHECK(err && strstr(err,"signature, model"));
 make_wire("4117",9,true,true);err=printer_fw_download(p,data,progress,NULL);CHECK(err && strstr(err,"signature, model"));CHECK(!artifacts);
 make_wire("4117",8,true,false);err=printer_fw_download(p,data,progress,NULL);CHECK(err && strstr(err,"revision rejected"));CHECK(!artifacts);
 make_wire("4117",9,true,false);CHECK(!printer_fw_download(p,data,progress,NULL));CHECK(artifacts==1 && !memcmp(data,firmware,sizeof firmware));
 CHECK(auth_headers==manifests+artifacts);
 unsigned requests=manifests;
 manifest_status=404;
 err=printer_fw_download(p,data,progress,NULL);
 CHECK(err && strstr(err,"not authorized") && manifests==requests+1 && artifacts==1);
 CHECK(mirrors==6 && auth_headers==manifests+artifacts);
 CHECK(printer_fw_auth_id(second,true) && strcmp(enrollment,second));
 CHECK(printer_fw_auth_id(enrollment,false) && !strcmp(enrollment,second));
}
int main(void){
 uint8_t data[8];size_t got;
 reset();CHECK(!get(data,4,0,NULL,&got));CHECK(got==4 && reads>=1 && !memcmp(data,"test",4));
 reset();CHECK(!get(data,sizeof data,4,NULL,&got));CHECK(got==4);
 reset();length=3;CHECK(get(data,4,4,NULL,&got));
 reset();network_complete=false;CHECK(get(data,4,4,NULL,&got));
 reset();headers=0;chunked=true;CHECK(get(data,3,0,NULL,&got));
 reset();headers=0;chunked=true;CHECK(!get(data,4,4,NULL,&got));CHECK(got==4);
 reset();status=302;CHECK(get(data,4,4,NULL,&got));CHECK(!reads);
 reset();status=304;headers=0;CHECK(!get(data,4,0,"\"abc\"",&got));CHECK(!reads && conditional);
 const printer_fw_profile_t *p=printer_fw_profile(0x03f0,0x4117);printer_fw_profile_t copy=*p;
 CHECK(printer_fw_download(&copy,data,progress,NULL));
 uint8_t a[32]={1},b[32]={2};
 CHECK(revision_accept(0x4117,4,a));CHECK(revision_accept(0x4117,4,a));CHECK(!revision_accept(0x4117,4,b));
 CHECK(!revision_accept(0x4117,3,a));CHECK(revision_accept(0x2b17,3,b));CHECK(revision_accept(0x4117,5,b));
 CHECK(!printer_fw_auto_load());CHECK(printer_fw_auto_save(true));CHECK(printer_fw_auto_load());CHECK(printer_fw_auto_save(false));CHECK(!printer_fw_auto_load());
 sequence_tests(p);
 printf("printer_fw_online: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
