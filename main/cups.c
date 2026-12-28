// OnePrint device protocol: signed matching, CUPS and opt-in remote printing.
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>
#include "esp_app_desc.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "esp_ota_ops.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "psa/crypto.h"
#include "identity.h"
#include "cups.h"
#include "origin.h"
#include "drivers/remote/target.h"
#include "drivers/remote/remote_print.h"

#include "lwip/netdb.h"
#include "lwip/inet.h"
#include "cloud_routes.h"
#define CLOUD_HOST "oneprint.cloud"
#define NS "hp_cloud"
typedef struct {uint8_t bearer[32];} cloud_config_t;
static cloud_config_t config;
static char boot_id[33];
extern bool ensure_network_time(void),maintenance_begin(void),station_online(void);
extern void maintenance_end(void);
extern unsigned submit_cloud(uint8_t*,size_t,unsigned,unsigned,bool),cloud_generation(void);
extern int web_result(unsigned);
static void erase(void *p,size_t n) {
    volatile uint8_t *b=p;
    while(n--)*b++=0;
}
static bool digest(const void *data,size_t n,uint8_t out[32]) {
    size_t k=0;
    return psa_crypto_init()==PSA_SUCCESS&&psa_hash_compute(PSA_ALG_SHA_256,data,n,out,32,&k)==PSA_SUCCESS&&k==32;
}
static void hex(char *out,const uint8_t *in,size_t n) {
    static const char h[]="0123456789abcdef";
    for(size_t i=0;i<n;i++) {
        out[2*i]=h[in[i]>>4];
        out[2*i+1]=h[in[i]&15];
    }
    out[n*2]=0;
}
static bool unhex(const char *s,uint8_t *out,size_t n) {
    if(strlen(s)!=2*n)return false;
    for(size_t i=0;i<n;i++) {
        unsigned v=0;
        for(int j=0;j<2;j++) {
            char c=s[i*2+j];
            if(c>='0'&&c<='9')v=v*16+c-'0';
            else if(c>='a'&&c<='f')v=v*16+c-'a'+10;
            else return false;
        }
        out[i]=v;
    }
    return true;
}
static bool save(const char *key,const void *v,size_t n) {
    nvs_handle_t h;
    if(nvs_open(NS,NVS_READWRITE,&h)!=ESP_OK)return false;
    bool ok=nvs_set_blob(h,key,v,n)==ESP_OK&&nvs_commit(h)==ESP_OK;
    nvs_close(h);
    return ok;
}
static bool load(const char *key,void *v,size_t n) {
    nvs_handle_t h;
    if(nvs_open(NS,NVS_READONLY,&h)!=ESP_OK)return false;
    size_t len=n;
    bool ok=nvs_get_blob(h,key,v,&len)==ESP_OK&&len==n;
    nvs_close(h);
    return ok;
}
static bool has_bearer(const cloud_config_t *c) {
    const uint8_t zero[32]={0};
    return memcmp(c->bearer,zero,sizeof zero)!=0;
}
#include "cloud_identity.h"
static bool uuid(const char *s) {
    if(strlen(s)!=36)return false;
    for(int i=0;i<36;i++) {
        char c=s[i];
        if(i==8||i==13||i==18||i==23) {
            if(c!='-')return false;
        }
        else if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;
    }
    return true;
}
static bool registration_reply(const char *data,size_t len,char id[65],int64_t *epoch){
    const char prefix[]="{\"deviceId\":\"",suffix[]="\",\"serverTime\":";
    if(strncmp(data,prefix,sizeof prefix-1))return false;
    const char *start=data+sizeof prefix-1;
    size_t count=strspn(start,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-");
    if(count<1||count>64||strncmp(start+count,suffix,sizeof suffix-1))return false;
    const char *digits=start+count+sizeof suffix-1;
    if((size_t)(digits-data)+11!=len||strspn(digits,"0123456789")!=10||digits[10]!='}')return false;
    *epoch=strtoll(digits,NULL,10);
    if(*epoch<1735689600LL)return false;
    memcpy(id,start,count);
    id[count]=0;
    return true;
}

typedef struct {char id[37],digest[65];} cups_job_t;
static esp_err_t cups_header(esp_http_client_event_t *e)
{
    if(e->event_id!=HTTP_EVENT_ON_HEADER)return ESP_OK;
    cups_job_t *j=e->user_data;
    if(!strcasecmp(e->header_key,"X-Job-ID")&&strlen(e->header_value)==36) memcpy(j->id,e->header_value,37);
    if(!strcasecmp(e->header_key,"X-Output-SHA256")&&strlen(e->header_value)==64) memcpy(j->digest,e->header_value,65);
    return ESP_OK;
}


#include "cups_report.h"

static bool init_identity(void){
    if(boot_id[0])return true;
    if(!factory_identity())return false;
    nvs_handle_t h;
    if(nvs_open(NS,NVS_READWRITE,&h)!=ESP_OK)return false;
    size_t size=sizeof config;
    esp_err_t err=nvs_get_blob(h,"identity",&config,&size);
    nvs_close(h);
    if(err==ESP_ERR_NVS_NOT_FOUND){
        esp_fill_random(&config,sizeof config);
        if(!save("identity",&config,sizeof config))return false;
    }else if(err!=ESP_OK||size!=sizeof config||!has_bearer(&config))return false;
    uint8_t nonce[16];esp_fill_random(nonce,sizeof nonce);hex(boot_id,nonce,sizeof nonce);
    return true;
}

// Old versions saved only the fingerprint. Save the server-assigned ID
// alongside it, never a timestamp that becomes stale across power cycles.
typedef struct {uint8_t mark[32];char id[65];} binding_t;
static binding_t active_binding;
static bool cached_id,legacy_checked;
static const char *legacy_status="unchecked";

static bool valid_device_id(const char id[65]){
    if(!memchr(id,0,65)||!id[0])return false;
    const char chars[]="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    return strchr(chars,id[0])&&strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")==strlen(id);
}
static bool default_device_id(char out[65]){
    char seed[40];uint8_t h[32];
    int n=snprintf(seed,sizeof seed,"OnePrint MAC v1:%s",factory_mac);
    if(n<=0||(size_t)n>=sizeof seed||!digest(seed,n,h))return false;
    memcpy(out,"op-",3);hex(out+3,h,12);
    return true;
}
static bool restore_id(void){
    binding_t saved;
    cached_id=load("binding_v1",&saved,sizeof saved)&&
        !memcmp(saved.mark,active_binding.mark,32)&&valid_device_id(saved.id);
    if(cached_id)strcpy(bound_id,saved.id);
    else if(!default_device_id(bound_id))return false;
    server_offset=(int64_t)time(NULL)-esp_timer_get_time()/1000000;
    return true;
}
static bool remember_id(void){
    if(cached_id)return true;
    if(!valid_device_id(bound_id))return false;
    strcpy(active_binding.id,bound_id);
    cached_id=save("binding_v1",&active_binding,sizeof active_binding);
    return cached_id;
}

// OnePrint's documented NVS location is reserved between the HP partition
// table and factory image. Only mount it read-only on that exact layout.
static bool previous_binding(void){
    if(legacy_checked)return oneprint_signer;
    legacy_checked=true;
    legacy_status="unavailable";
#if !defined(CONFIG_NVS_BDL_STACK) && !defined(CONFIG_NVS_ENCRYPTION) && CONFIG_PARTITION_TABLE_OFFSET == 0x8000
    const esp_partition_t *factory=esp_partition_find_first(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_FACTORY,"factory");
    const esp_partition_t *hp=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_NVS,"nvs");
    if(!factory||factory->address!=0x10000||!hp||hp->address!=0x500000||hp->encrypted)return false;
    for(esp_partition_iterator_t it=esp_partition_find(ESP_PARTITION_TYPE_ANY,ESP_PARTITION_SUBTYPE_ANY,NULL);
        it;it=esp_partition_next(it)){
        const esp_partition_t *p=esp_partition_get(it);
        if(p->address<0xf000&&p->address+p->size>0x9000){esp_partition_iterator_release(it);return false;}
    }
    static esp_partition_t old={.type=ESP_PARTITION_TYPE_DATA,.subtype=ESP_PARTITION_SUBTYPE_DATA_NVS,
        .address=0x9000,.size=0x6000,.label=OP_PART,.readonly=true};
    old.flash_chip=hp->flash_chip;old.erase_size=hp->erase_size;
    if(nvs_flash_init_partition_ptr(&old)!=ESP_OK)return false;
    nvs_handle_t h;
    legacy_status="missing";
    if(nvs_open_from_partition(OP_PART,"cloud_v1",NVS_READONLY,&h)==ESP_OK){
        struct {uint32_t mode;cloud_config_t identity;} prior={0};
        uint8_t mark[32],actual[32];
        size_t n=sizeof prior,m=sizeof mark;
        bool found=nvs_get_blob(h,"sign_bound",mark,&m)==ESP_OK&&m==sizeof mark&&
            nvs_get_blob(h,"config",&prior,&n)==ESP_OK&&n==sizeof prior;
        nvs_close(h);
        if(found)legacy_status="disabled";
        bool enabled=found&&(prior.mode&1)&&!(prior.mode&~23u)&&has_bearer(&prior.identity);
        oneprint_signer=enabled&&digest(prior.identity.bearer,32,oneprint_owner);
        erase(&prior,sizeof prior);
        if(oneprint_signer){
            char body[192];
            if(registration_body(body,false)&&digest(body,strlen(body),actual)&&!memcmp(mark,actual,32)){
                memcpy(active_binding.mark,mark,32);
                legacy_status="verified";
                return true;
            }
            legacy_status="mismatch";
            oneprint_signer=false;
            erase(oneprint_owner,sizeof oneprint_owner);
        }
    }
    nvs_flash_deinit_partition(OP_PART);
#endif
    return false;
}

// Only the worker touches the client, signer and live DNS cursor. COM and
// HTTP read the same completed snapshot, even while the next check runs.
typedef struct {
    const char *message,*phase,*error,*legacy;
    unsigned addresses,attempts;
    int code,registration;
    bool known;
    uint32_t ip;
} cloud_status_t;
static cloud_status_t published={.message="正在自动匹配云端驱动",.phase="idle",.error=""};
static portMUX_TYPE status_lock=portMUX_INITIALIZER_UNLOCKED;
static atomic_bool checking;
static cloud_status_t snapshot(void){
    portENTER_CRITICAL(&status_lock);
    cloud_status_t d=published;
    portEXIT_CRITICAL(&status_lock);
    return d;
}
static void publish(cloud_status_t d){
    d.legacy=legacy_status;
    portENTER_CRITICAL(&status_lock);
    published=d;
    portEXIT_CRITICAL(&status_lock);
}

int cups_registration_status(char *json,size_t capacity){
    uint8_t mac[6];
    char unit[13],address[INET_ADDRSTRLEN]="";
    if(!json||esp_efuse_mac_get_default(mac)!=ESP_OK)return 503;
    cloud_status_t d=snapshot();
    hex(unit,mac,sizeof mac);
    if(d.ip)inet_ntop(AF_INET,&d.ip,address,sizeof address);
    int n=snprintf(json,capacity,
        "{\"mac\":\"%s\",\"previousBinding\":\"%s\",\"locallyRegistered\":%s,\"phase\":\"%s\",\"error\":\"%s\","
        "\"httpStatus\":%d,\"registerStatus\":%d,\"checking\":%s,"
        "\"dnsAddresses\":%u,\"attempts\":%u,\"lastAddress\":\"%s\"}",
        unit,d.legacy?d.legacy:"unchecked",d.known?"true":"false",d.phase,d.error,d.code,d.registration,
        checking?"true":"false",d.addresses,d.attempts,address);
    return n>0&&(size_t)n<capacity?200:503;
}

static cloud_cursor_t cursor;
static uint32_t alternate;
static int64_t refresh_at;
// Isolated, credential-free resolver. The printer service still has to
// present a valid certificate for CLOUD_HOST, regardless of DNS source.
static uint32_t alternate_ip(void){
    int64_t now=esp_timer_get_time();
    if(now<refresh_at)return alternate;
    alternate=0;
    refresh_at=now+30000000;
    esp_http_client_config_t opt={
        .url="https://doh.pub/dns-query?name=" CLOUD_HOST "&type=A",
        .timeout_ms=4500,.disable_auto_redirect=true,.crt_bundle_attach=esp_crt_bundle_attach};
    esp_http_client_handle_t c=esp_http_client_init(&opt);
    if(!c)return 0;
    char buf[1536];
    if(esp_http_client_set_header(c,"Accept","application/dns-json")==ESP_OK&&
       esp_http_client_open(c,0)==ESP_OK&&esp_http_client_fetch_headers(c)>=0&&
       esp_http_client_get_status_code(c)==200){
        int n=esp_http_client_read_response(c,buf,sizeof buf-1);
        if(n>0&&esp_http_client_is_complete_data_received(c)){
            buf[n]=0;
            cJSON *root=cJSON_Parse(buf),*a;
            if(cJSON_GetNumberValue(cJSON_GetObjectItem(root,"Status"))==0){
                cJSON_ArrayForEach(a,cJSON_GetObjectItem(root,"Answer")){
                    const char *data=cJSON_GetStringValue(cJSON_GetObjectItem(a,"data"));
                    double ttl=cJSON_GetNumberValue(cJSON_GetObjectItem(a,"TTL"));
                    if(data&&ttl>=1&&cJSON_GetNumberValue(cJSON_GetObjectItem(a,"type"))==1&&
                       inet_pton(AF_INET,data,&alternate)==1&&alternate){
                        refresh_at=now+(int64_t)(ttl>300?300:ttl)*1000000;
                        break;
                    }
                }
            }
            cJSON_Delete(root);
        }
    }
    esp_http_client_cleanup(c);
    return alternate;
}
static cloud_routes_t resolve_routes(void){
    cloud_routes_t routes={0};
    struct addrinfo hints={.ai_family=AF_INET,.ai_socktype=SOCK_STREAM},*list=NULL;
    // A working HTTPS edge can outlive one DNS rotation. Drop it on the
    // first failed connect. TLS verifies CLOUD_HOST on every connection.
    route_add(&routes,cursor.preferred);
    if(getaddrinfo(CLOUD_HOST,NULL,&hints,&list))list=NULL;
    for(struct addrinfo *p=list;p;p=p->ai_next)
        if(p->ai_family==AF_INET&&p->ai_addr&&p->ai_addrlen>=sizeof(struct sockaddr_in))
            route_add(&routes,((struct sockaddr_in*)p->ai_addr)->sin_addr.s_addr);
    if(list)freeaddrinfo(list);
    if(!routes.count)route_add(&routes,alternate_ip());
    if(!routes.count)route_add(&routes,inet_addr("163.181.78.207"));
    route_start(&routes,&cursor);
    return routes;
}
static esp_http_client_handle_t cloud_client(const char *path,cups_job_t *job,uint32_t ip){
    char address[INET_ADDRSTRLEN],url[128];
    if(!ip||!inet_ntop(AF_INET,&ip,address,sizeof address))return NULL;
    snprintf(url,sizeof url,"https://%s/api/v1/control/%s",address,path);
    esp_http_client_config_t options={.url=url,.common_name=CLOUD_HOST,.timeout_ms=job?10000:5000,
        .buffer_size=2048,.buffer_size_tx=1024,.disable_auto_redirect=true,.crt_bundle_attach=esp_crt_bundle_attach,
        .event_handler=job?cups_header:NULL,.user_data=job};
    esp_http_client_handle_t c=esp_http_client_init(&options);
    if(c&&esp_http_client_set_header(c,"Host",CLOUD_HOST)!=ESP_OK){esp_http_client_cleanup(c);return NULL;}
    return c;
}
static int exchange(const char *path,const char *body,const char *auth,char *response,size_t cap,cloud_status_t *d){
    cloud_routes_t routes=resolve_routes();
    d->phase=path;d->attempts=0;d->addresses=routes.count;d->ip=0;d->code=0;
    d->error=routes.count?"connect":"dns";
    int n=strlen(body);
    for(unsigned i=0;station_online();i++){
        if(i==1){
            // The local resolver and DoH can return the same unreachable
            // CDN pool. Reserve slots for independent, previously live edges.
            route_fallback(&routes,i,inet_addr("163.181.214.156"));
            route_fallback(&routes,i,inet_addr("163.181.78.207"));
            route_fallback(&routes,i,alternate_ip());
            d->addresses=routes.count;
        }
        uint32_t ip=route_next(&routes,&cursor,i);
        if(!ip)break;
        d->attempts++;d->ip=ip;
        esp_http_client_handle_t c=cloud_client(path,NULL,ip);
        if(!c){d->error="client";break;}
        bool ok=esp_http_client_set_method(c,HTTP_METHOD_POST)==ESP_OK&&
            (!strcmp(path,"register")?
            (esp_http_client_set_header(c,"Content-Type","application/json")==ESP_OK&&
             (!auth||esp_http_client_set_header(c,"Authorization",auth)==ESP_OK)):signed_json(c,path,body,n));
        if(!ok){d->error="request";esp_http_client_cleanup(c);break;}
        esp_err_t opened=esp_http_client_open(c,n);
        if(opened!=ESP_OK){
            int tls_error=0,flags=0;
            esp_http_client_get_and_clear_last_tls_error(c,&tls_error,&flags);
            d->error=flags?"certificate":tls_error?"tls":opened==ESP_ERR_HTTP_CONNECT?"connect":"headers";
            esp_http_client_cleanup(c);
            if(opened==ESP_ERR_HTTP_CONNECT)continue;
            break;
        }
        // No retries after opening, including a short write or lost reply.
        esp_http_client_set_timeout_ms(c,10000);
        d->error="write";
        if(esp_http_client_write(c,body,n)==n){
            d->error="response";
            int64_t len=esp_http_client_fetch_headers(c);
            int status=len>=0?esp_http_client_get_status_code(c):0;
            if(status>=100&&status<=599){
                d->code=status;d->error="";cursor.preferred=ip;
            }
            if(d->code==200&&response){
                if(len<=0||(size_t)len>=cap||(!strcmp(path,"remote")&&(size_t)len!=cap-1)||
                    esp_http_client_is_chunked_response(c)||
                    esp_http_client_read_response(c,response,len)!=len||
                    !esp_http_client_is_complete_data_received(c))d->error="invalid_response";
                else {
                    response[len]=0;
                    if(strcmp(path,"remote")&&memchr(response,0,len))d->error="invalid_response";
                }
            }
        }
        esp_http_client_cleanup(c);
        break;
    }
    return *d->error?0:d->code;
}
static int enroll(cloud_status_t *d){
    d->phase="register";d->error="identity";
    char request[192],reply[160],auth[80]="Bearer ",id[65];
    uint8_t prior[32];
    binding_t saved;
    if(!init_identity())return 0;
    bool legacy=previous_binding();
    bool marked=load("bound",prior,sizeof prior);
    bool existing=registration_body(request,false);
    if(existing&&!digest(request,strlen(request),active_binding.mark))return 0;
    bool known=existing&&((marked&&!memcmp(prior,active_binding.mark,32))||
        (load("binding_v1",&saved,sizeof saved)&&!memcmp(saved.mark,active_binding.mark,32)&&valid_device_id(saved.id)));
    if(known||legacy){
        if(!restore_id())return 0;
        d->known=true;d->error="";
        return 200;
    }
    if(marked)return 0;
    if(!existing&&(!registration_body(request,true)||!digest(request,strlen(request),active_binding.mark)))return 0;
    hex(auth+7,config.bearer,32);
    int code=exchange("register",request,auth,reply,sizeof reply,d);
    erase(auth,sizeof auth);
    if(d->code)d->registration=d->code;
    // A conflict does not grant permissions. Only a successful signed poll
    // can confirm the default ID on a board without a local success marker.
    if(code==409&&restore_id())return 200;
    if(code!=200)return code;
    int64_t epoch;
    if(!registration_reply(reply,strlen(reply),id,&epoch)){d->error="invalid_response";return 0;}
    strcpy(bound_id,id);
    server_offset=epoch-esp_timer_get_time()/1000000;
    if(!remember_id()){bound_id[0]=0;d->error="identity";return 0;}
    d->known=true;
    return 200;
}
// The original firmware persisted a public-key fingerprint but not the
// server's ID. Only recover that mapping if a signed poll with the default
// ID failed. Same verified public key, no bearer and no key rotation.
static int recover_device_id(cloud_status_t *d){
    char request[192],reply[160],id[65];
    uint8_t mark[32];
    int64_t epoch;
    if(!registration_body(request,false)||!digest(request,strlen(request),mark)||
        memcmp(mark,active_binding.mark,sizeof mark)){d->error="identity";return 0;}
    int code=exchange("register",request,NULL,reply,sizeof reply,d);
    if(d->code)d->registration=d->code;
    if(code!=200)return code;
    if(!registration_reply(reply,strlen(reply),id,&epoch)){d->error="invalid_response";return 0;}
    strcpy(bound_id,id);
    server_offset=epoch-esp_timer_get_time()/1000000;
    return 200;
}
static bool printer_hash(const usb_report_t *p,char hash[65]){
    if(local_encoder(p)||!p->out||!p->vendor||!p->product||strlen(p->id.commands)>95||
       strpbrk(p->id.make,"\"\\")||strpbrk(p->id.model,"\"\\")||strpbrk(p->id.commands,"\"\\"))return false;
    char data[320];uint8_t h[32];
    int n=snprintf(data,sizeof data,"%04x:%04x\n%s\n%s\n%s",p->vendor,p->product,p->id.make,p->id.model,p->id.commands);
    if(n<=0||n>=sizeof data||!digest(data,n,h))return false;
    hex(hash,h,32);return true;
}
static atomic_uint approved,expires,revision;
static atomic_bool enabled,working;
static atomic_bool remote_enabled;
static atomic_uint remote_gen,remote_until;
bool remote_allowed(unsigned rev){
    return rev&&rev==revision&&enabled&&remote_enabled;
}
static char printer[65];
static unsigned now_s(void){return esp_timer_get_time()/1000000;}
static bool eligible(unsigned gen){
    return gen&&enabled&&station_online()&&gen==cloud_generation();
}
static bool ready(unsigned gen){
    return eligible(gen)&&gen==approved&&now_s()<expires;
}
static bool remote_online(unsigned gen){
    return eligible(gen)&&remote_enabled&&gen==remote_gen&&now_s()<remote_until;
}
static void remote_job(char *command,unsigned gen,unsigned rev,bool mono);
static const char *failure(const cloud_status_t *d){
    if(!strcmp(d->error,"identity")||!strcmp(d->error,"request"))return "设备签名或存储异常，请检查设备";
    if(!strcmp(d->error,"invalid_response"))return "云端响应格式异常";
    if(!strcmp(d->error,"certificate"))return "云端证书校验失败，请核对设备时间";
    if(!strcmp(d->error,"tls"))return "云端 TLS 握手失败，正在重试";
    if(!strcmp(d->error,"dns"))return "云端域名解析失败，正在重试";
    if(!strcmp(d->error,"response"))return "等待云端响应失败，正在重试";
    if(!strcmp(d->error,"write")||!strcmp(d->error,"headers"))return "发送云端请求失败，正在重试";
    if(!strcmp(d->error,"client"))return "云端连接初始化失败";
    if(d->registration==409)return "云端连接失败，上次登记冲突（409）仍待核对";
    return d->attempts>1?"多个云端节点连接失败，正在重试":"无法连接云端节点，正在重试";
}
static const char *match(unsigned gen,unsigned rev,cloud_status_t *d){
    if(!ensure_network_time()||!eligible(gen)||rev!=revision)return "请检查网络和设备时间";
    if(!bound_id[0]){
        int code=enroll(d);
        if(!code)return failure(d);
        if(code==202)return "设备注册等待云端批准";
        if(code==409)return "云端登记冲突（409），请核对原设备绑定";
        if(code==410)return "云端设备已吊销，请联系管理员恢复";
        if(code==401||code==403)return "云端设备登记凭据无效，请联系管理员";
        if(code!=200)return "云端注册失败，稍后重试";
    }
    usb_report_t p;get_report(&p);
    if(!printer_hash(&p,printer))return "打印机标识不完整，无法安全匹配";
    wifi_ap_record_t ap={0};esp_wifi_sta_get_ap_info(&ap);
    esp_ota_img_states_t st;
    bool valid=esp_ota_get_state_partition(esp_ota_get_running_partition(),&st)==ESP_OK&&st==ESP_OTA_IMG_VALID;
    char body[1536],response[512];
    bool remote=remote_allowed(rev);
    int n=poll_body(body,sizeof body,&p,gen,printer,boot_id,esp_app_get_description()->version,
        now_s(),esp_get_free_heap_size(),ap.rssi,valid,remote);
    if(n<=0||n>=sizeof body||!eligible(gen)||rev!=revision)return "打印机连接已变化";
    int code=exchange("poll",body,NULL,response,sizeof response,d);
    if(code==401&&d->known&&!cached_id&&eligible(gen)&&rev==revision){
        int recovered=recover_device_id(d);
        if(!recovered)return failure(d);
        if(recovered==410)return "云端设备已吊销，请联系管理员恢复";
        if(recovered!=200)return "无法确认原设备绑定，请核对云端记录";
        if(!eligible(gen)||rev!=revision)return "打印机连接已变化";
        code=exchange("poll",body,NULL,response,sizeof response,d);
    }
    if(code==401||code==403){
        d->error="bound_key";
        return "云端未接受本机签名，请核对原绑定身份";
    }
    if(!code)return failure(d);
    if(code==400&&remote)return "云端未接受远程打印配置，请检查服务版本";
    if(code!=200)return "云端连接失败，稍后重试";
    if(!remember_id())return "无法保存设备绑定，请检查存储";
    d->known=true;
    if(rev!=revision||!eligible(gen))return "正在检查云端适配";
    if(remote&&remote_allowed(rev)){
        remote_until=now_s()+65;remote_gen=gen;
        if(!strncmp(response,"rprint ",7))remote_job(response+7,gen,rev,remote_mono(&p));
        if(remote_mono(&p))return "已匹配 Brother 扫码打印驱动，网页文件打印需另行适配";
    }
    if(strcmp(response,"cups-ready"))return remote_mono(&p)?
        "云端已连接，可开启扫码远程打印":"已上报机型，等待云端适配";
    expires=now_s()+65;approved=gen;
    return "已匹配云端 CUPS 驱动";
}

static void receipt(const char *id,bool sent){
    if(!uuid(id))return;
    char body[96];
    snprintf(body,sizeof body,"{\"id\":\"%s\",\"sent\":%s}",id,sent?"true":"false");
    cloud_status_t receipt_status={0};
    exchange("cups/receipt",body,NULL,NULL,0,&receipt_status);
}
static bool wait_usb(unsigned ticket){
    unsigned until=now_s()+100;
    while(now_s()<until){
        for(int i=0;i<8;i++){
            int result=web_result(i);
            if(result==(int)ticket)return true;
            if(result==-(int)ticket)return false;
        }
        vTaskDelay(pdMS_TO_TICKS(80));
    }
    return false;
}
static const char *convert(httpd_req_t *r,unsigned generation){
    cups_job_t job={0};
    char gen[12];snprintf(gen,sizeof gen,"%u",generation);
    const char *error="conversion_failed";
    request_stamp_t stamp;
    uint8_t body_sha[32],signature[64],want[32],actual[32];
    int n=r->content_len;
    uint8_t *pdf=heap_caps_malloc(n,MALLOC_CAP_SPIRAM),*spool=NULL;
    esp_http_client_handle_t c=NULL;
    if(!pdf)return "usb_busy";
    for(int at=0;at<n;){
        int got=httpd_req_recv(r,(char*)pdf+at,n-at);
        if(got<=0)goto cleanup;
        at+=got;
    }
    if(memcmp(pdf,"%PDF-",5)){error="invalid_pdf";goto cleanup;}
    if(!ready(generation)){error="no_reviewed_driver";goto cleanup;}
    cloud_routes_t routes=resolve_routes();
    uint32_t ip=route_next(&routes,&cursor,0);
    c=cloud_client("cups",&job,ip);
    if(!c||esp_http_client_set_method(c,HTTP_METHOD_POST)!=ESP_OK||
       !device_headers(c,&stamp,SIGNED_PDF)||!digest(pdf,n,body_sha)||
       !sign_request(&stamp,"cups",body_sha,printer,gen,signature)||
       esp_http_client_set_header(c,"X-Device-Signature","suffix-v1")!=ESP_OK||
       esp_http_client_set_header(c,"X-Printer-Identity",printer)!=ESP_OK||
       esp_http_client_set_header(c,"X-USB-Generation",gen)!=ESP_OK||
       esp_http_client_set_header(c,"X-Device-Boot",boot_id)!=ESP_OK||
       esp_http_client_open(c,n+64)!=ESP_OK||!ready(generation))goto cleanup;
    cursor.preferred=ip;
    for(int at=0;at<n;){
        int k=n-at>4096?4096:n-at;
        if(!eligible(generation)||esp_http_client_write(c,(char*)pdf+at,k)!=k)goto cleanup;
        at+=k;
    }
    erase(pdf,n);free(pdf);pdf=NULL;
    if(!eligible(generation)||esp_http_client_write(c,(char*)signature,64)!=64)goto cleanup;
    esp_http_client_set_timeout_ms(c,55000);
    int64_t len=esp_http_client_fetch_headers(c);
    if(esp_http_client_get_status_code(c)==503){error="converter_busy";goto cleanup;}
    if(len<100||len>4194304||esp_http_client_is_chunked_response(c)||esp_http_client_get_status_code(c)!=200||
       !uuid(job.id)||!unhex(job.digest,want,32)||!eligible(generation))goto cleanup;
    spool=heap_caps_malloc(len,MALLOC_CAP_SPIRAM);
    if(!spool)goto cleanup;
    esp_http_client_set_timeout_ms(c,8000);
    unsigned until=now_s()+35;
    for(int at=0;at<len;){
        if(now_s()>until||!eligible(generation))goto cleanup;
        int got=esp_http_client_read(c,(char*)spool+at,len-at>4096?4096:len-at);
        if(got<=0)goto cleanup;
        at+=got;
    }
    if(!esp_http_client_is_complete_data_received(c)||!digest(spool,len,actual)||memcmp(want,actual,32))goto cleanup;
    esp_http_client_cleanup(c);c=NULL;
    error="usb_busy";
    if(!eligible(generation))goto cleanup;
    unsigned ticket=submit_cloud(spool,len,generation,0,false);
    if(ticket){spool=NULL;error=wait_usb(ticket)?NULL:"usb_unconfirmed";}
cleanup:
    if(pdf){erase(pdf,n);free(pdf);}
    if(c)esp_http_client_cleanup(c);
    free(spool);
    receipt(job.id,!error);
    return error;
}

#include "remote_jobs.h"
typedef struct {httpd_req_t *r;unsigned generation,rev;bool invite;} request_t;
static QueueHandle_t queue;
static esp_err_t result(httpd_req_t *r,const char *error){
    char json[128];
    httpd_resp_set_type(r,"application/json");
    if(error){
        httpd_resp_set_status(r,"409 Conflict");
        snprintf(json,sizeof json,"{\"sent\":false,\"error\":\"%s\"}",error);
    }else strcpy(json,"{\"sent\":true}");
    return httpd_resp_sendstr(r,json);
}
static void worker(void *arg){
    unsigned previous=0,next=0,rev=0;
    for(;;){
        request_t req;
        if(xQueueReceive(queue,&req,pdMS_TO_TICKS(500))){
            const char *error="usb_busy";
            if(req.invite){
                remote_invite(req.r,req.generation,req.rev);
            }else if(maintenance_begin()){
                error=convert(req.r,req.generation);
                maintenance_end();
            }
            if(!req.invite)result(req.r,error);
            httpd_req_async_handler_complete(req.r);
            working=false;next=0;
        }
        unsigned gen=cloud_generation();
        if(!eligible(gen)){approved=0;remote_gen=0;previous=0;continue;}
        if(previous!=gen||rev!=revision||now_s()>=next){
            rev=revision;
            cloud_status_t last=snapshot();
            cloud_status_t d={.phase="prepare",.error="",.registration=last.registration,
                              .known=last.known,.message="正在检查云端适配"};
            if(previous!=gen){approved=0;publish(d);}
            previous=gen;
            checking=true;
            d.message=match(gen,rev,&d);
            if(rev==revision&&eligible(gen)){
                publish(d);
                if(strcmp(d.message,"已匹配云端 CUPS 驱动"))approved=0;
            }else approved=0;
            checking=false;
            next=now_s()+(!d.code?8:d.code==409||d.code==410||d.code==401||d.code==403?120:
                          remote_enabled&&d.code==200?10:30);
        }
    }
}
void cups_status(cJSON *o){
    unsigned gen=cloud_generation();
    cJSON *v=cJSON_AddObjectToObject(o,"cups");
    cJSON_AddNumberToObject(v,"generation",gen);
    cJSON_AddBoolToObject(v,"enabled",enabled);
    usb_report_t p;get_report(&p);
    cJSON_AddBoolToObject(v,"remotePrint",remote_enabled);
    cJSON_AddBoolToObject(v,"remoteOnline",remote_online(gen));
    cJSON_AddStringToObject(v,"remoteRoute",!gen?"":remote_mono(&p)?"mono":"cups");
    cloud_status_t d=snapshot();
    cJSON_AddNumberToObject(v,"httpStatus",d.code);
    cJSON_AddNumberToObject(v,"registerStatus",d.registration);
    cJSON_AddStringToObject(v,"phase",d.phase);
    cJSON_AddStringToObject(v,"error",d.error);
    cJSON_AddBoolToObject(v,"checking",checking);
    cJSON_AddBoolToObject(v,"busy",working);
    cJSON_AddBoolToObject(v,"ready",ready(gen)&&!working);
    cJSON_AddStringToObject(v,"message",!queue?"云服务任务未启动":working?"正在处理云端请求":
        !enabled?"尚未开启云端匹配":!station_online()?"请先连接可上网的 Wi-Fi":d.message);
}
// HTTP handlers run on one server task. Consume the offer before queuing.
static char offer[33];
static unsigned offered_gen,offer_expiry;
static esp_err_t cups_http(httpd_req_t *r){
    if(!same_origin(r))return httpd_resp_send_err(r,HTTPD_403_FORBIDDEN,"origin");
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    httpd_resp_set_type(r,"application/json");
    unsigned gen=cloud_generation();
    if(r->method==HTTP_GET){
        if(!ready(gen)||working)return httpd_resp_sendstr(r,"{\"ready\":false}");
        uint8_t nonce[16];esp_fill_random(nonce,16);hex(offer,nonce,16);
        offered_gen=gen;offer_expiry=now_s()+60;
        char json[128];snprintf(json,sizeof json,"{\"ready\":true,\"ticket\":\"%s\",\"generation\":%u}",offer,gen);
        return httpd_resp_sendstr(r,json);
    }
    char type[64],ticket[40];
    if(!strcmp(r->uri,"/api/settings/cloud")){
        char cmd[32]={0};
        if(!queue||!r->content_len||r->content_len>=sizeof cmd||
           httpd_req_get_hdr_value_str(r,"Content-Type",type,sizeof type)!=ESP_OK||
           strcmp(type,"application/x-espprint-settings"))return result(r,"denied");
        for(size_t at=0;at<r->content_len;){
            int got=httpd_req_recv(r,cmd+at,r->content_len-at);
            if(got<=0)return ESP_FAIL;
            at+=got;
        }
        if(strlen(cmd)!=r->content_len)return result(r,"denied");
        if(!strcmp(cmd,"print-on")||!strcmp(cmd,"print-off")){
            uint8_t on=!strcmp(cmd,"print-on");
            if(on&&(!gen||working))return result(r,"not_ready");
            if(!save("remote_print",&on,sizeof on))return result(r,"storage");
            if(on)enabled=true;
            remote_enabled=on;
            revision++;remote_gen=0;approved=0;offer[0]=0;
            return httpd_resp_sendstr(r,"{\"ok\":true}");
        }
        if(strcmp(cmd,"support:invite")||!remote_online(gen))return result(r,"not_ready");
        request_t req={.generation=gen,.rev=revision,.invite=true};
        if(atomic_exchange(&working,true))return result(r,"usb_busy");
        if(httpd_req_async_handler_begin(r,&req.r)!=ESP_OK){working=false;return result(r,"usb_busy");}
        if(xQueueSend(queue,&req,0)!=pdTRUE){
            working=false;result(req.r,"usb_busy");httpd_req_async_handler_complete(req.r);
        }
        return ESP_OK;
    }
    if(!strcmp(r->uri,"/api/cups-match")){
        if(working||!queue||httpd_req_get_hdr_value_str(r,"X-OnePrint-Match",type,sizeof type)!=ESP_OK||
           (strcmp(type,"on")&&strcmp(type,"off")))return result(r,"denied");
        if(remote_enabled&&!strcmp(type,"off"))return result(r,"remote_enabled");
        offer[0]=0;approved=0;enabled=!strcmp(type,"on");revision++;
        return httpd_resp_sendstr(r,"{\"ok\":true}");
    }
    if(!queue||!ready(gen)||working||gen!=offered_gen||now_s()>=offer_expiry||!offer[0]||
       httpd_req_get_hdr_value_str(r,"X-OnePrint-Cups-Ticket",ticket,sizeof ticket)!=ESP_OK||
       strcmp(ticket,offer))return result(r,"no_reviewed_driver");
    offer[0]=0;
    if(r->content_len<8||r->content_len>2097152||
       httpd_req_get_hdr_value_str(r,"Content-Type",type,sizeof type)!=ESP_OK||
       strcmp(type,"application/x-oneprint-cups-pdf"))return result(r,"invalid_pdf");
    request_t req={.generation=gen};
    if(atomic_exchange(&working,true))return result(r,"usb_busy");
    if(httpd_req_async_handler_begin(r,&req.r)!=ESP_OK){working=false;return result(r,"usb_busy");}
    if(xQueueSend(queue,&req,0)!=pdTRUE){
        working=false;result(req.r,"usb_busy");httpd_req_async_handler_complete(req.r);
    }
    return ESP_OK;
}
void cups_start(httpd_handle_t server){
    // Cloud matching is the default fallback for an unmatched USB printer.
    enabled=true;
    uint8_t on=0;
    remote_enabled=load("remote_print",&on,sizeof on)&&on==1;
    revision=1;
    queue=xQueueCreate(1,sizeof(request_t));
    if(queue&&xTaskCreate(worker,"cups",18432,NULL,2,NULL)!=pdPASS){vQueueDelete(queue);queue=NULL;}
    for(int i=0;i<4;i++){
        httpd_uri_t route={.uri=i==3?"/api/settings/cloud":i==2?"/api/cups-match":"/api/cups-print",.method=i?HTTP_POST:HTTP_GET,.handler=cups_http};
        ESP_ERROR_CHECK(httpd_register_uri_handler(server,&route));
    }
}
