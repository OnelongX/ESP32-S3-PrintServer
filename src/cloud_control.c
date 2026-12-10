#include "cloud_control.h"
#include "web_ota.h"
#include "ota_signature.h"
#include "usb_diag.h"
#include "print_job.h"
#include "airprint_esp.h"
#include "scan_service.h"
#include "shared_buf.h"
#include "printer_target.h"
#include "management.h"
#include "access_control.h"
#include "wifi.h"
#include "local_config.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <inttypes.h>
#include <time.h>
#ifndef LAN_TOKEN
#define LAN_TOKEN ""
#endif
#define NS "cloud_v1"
#if defined(PRINTSERVER_QEMU_CLOUD_TEST) && !defined(PRINTSERVER_QEMU_SELFTEST)
#error Cloud fixture must never be enabled in a hardware build
#endif
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
// Slirp maps its virtual gateway to the harness's host loopback listener.
#define HOST "http://192.168.4.2:18767"
#else
#define HOST "https://oneprint.cloud"
#endif
#define PROFILE_SIZE 108
#define CAP 16384
// 0 = off; 8 = waiting for cloud approval; 1/3/5/7 = granted scopes.
// The AUTO bit marks cloud-approved scopes, editable locally without a signer.
// The persisted record keeps the bearer and permission state atomic on rotation.
#define CLOUD_READY 8u
#define GRANT_ROTATE 8u
#define CLOUD_AUTO 16u
enum { REG_NONE, REG_PENDING, REG_REVOKED };
static atomic_uint registration;
enum { LINK_WAITING, LINK_OK, LINK_UNREACHABLE, LINK_REJECTED, LINK_LOCAL_ERROR };
// Protected by settings_lock. Monotonic time, never persisted or sent to the cloud.
static unsigned cloud_link;
static int64_t cloud_last_success_us;
static atomic_bool attempted;
static void cloud_contact(unsigned link) {
    cloud_link=link;
    if(link!=LINK_WAITING)atomic_store(&attempted,true);
    if(link==LINK_OK)cloud_last_success_us=esp_timer_get_time();
}
static void cloud_reset_contact(void) {
    cloud_link=LINK_WAITING;
    cloud_last_success_us=0;
    atomic_store(&attempted,false);
}
static unsigned http_link(int status) {
    return !status||status>=500?LINK_UNREACHABLE:LINK_REJECTED;
}
typedef struct { uint32_t mode; uint8_t bearer[32]; } cloud_config_t;
static cloud_config_t config;
static atomic_uint mode;
static bool polling; // Protected by settings_lock.
static atomic_bool started;
static atomic_bool online;
static atomic_bool cups_busy;
// A readiness lease belongs to one attachment and the exact local driver
// reported for it (NULL means the legacy unmatched path). settings_lock owns it.
static unsigned cups_generation, cups_ready_until;
static const printer_driver_t *cups_local_driver;
static uint8_t cups_identity[32];
static char cups_ticket[33];
#define CUPS_UPLOAD_MAX (2 * 1024 * 1024)
#define CUPS_RESULT_MAX (4 * 1024 * 1024)
static TaskHandle_t worker_handle;
static SemaphoreHandle_t settings_lock;
// RAM only, protected by settings_lock. Not a password: the release signer
// authorizes one exact permission set on the device that generated this nonce.
static uint8_t grant_nonce[32];
static int64_t grant_until;
#define GRANT_LIFETIME_US (600LL * 1000000)
static bool (*is_busy)(void), (*enter_gate)(void);
static void (*leave_gate)(void);
static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
static uint8_t profile[PROFILE_SIZE];
static char result_id[37], result_state[16];
static char boot_id[33];
static void hex(char *out,const uint8_t *in,size_t n);
static struct { uint8_t identity[32]; const printer_driver_t *driver; char hash[65]; unsigned bytes; } probe_cache;

typedef struct { psa_hash_operation_t hash; unsigned bytes; } probe_sink_t;
static int probe_write(void *ctx, const uint8_t *data, size_t len) {
    probe_sink_t *s=ctx;
    if(len>2*1024*1024-s->bytes||psa_hash_update(&s->hash,data,len)!=PSA_SUCCESS)return -1;
    s->bytes+=len;
    return 0;
}
static void probe_progress(void *ctx,int y,int h) { (void)ctx;(void)y;(void)h;vTaskDelay(1); }
static void check_driver(const printer_driver_t *driver, const uint8_t id[32]) {
    if(!driver||!driver->probe||(probe_cache.driver==driver&&!memcmp(id,probe_cache.identity,32)))return;
    if(!enter_gate())return;
    if(!is_busy()) {
        probe_sink_t sink={.hash=PSA_HASH_OPERATION_INIT};
        printer_io_t io={.write=probe_write,.ctx=&sink,.progress=probe_progress};
        uint8_t digest[32];size_t n=0;
        if(psa_hash_setup(&sink.hash,PSA_ALG_SHA_256)==PSA_SUCCESS&&driver->probe(driver,&io)==0&&
            psa_hash_finish(&sink.hash,digest,sizeof digest,&n)==PSA_SUCCESS&&n==sizeof digest&&sink.bytes) {
            hex(probe_cache.hash,digest,sizeof digest);
            probe_cache.bytes=sink.bytes;
            memcpy(probe_cache.identity,id,32);
            probe_cache.driver=driver;
        }
        psa_hash_abort(&sink.hash);
    }
    leave_gate();
}
typedef struct { char id[37], state[16]; } receipt_t;
// Keep the original receipt layout readable across firmware upgrades.
typedef struct {
    char id[37], reason[32];
    uint32_t received, total;
} ota_failure_t;
static ota_failure_t ota_failure;
static bool uuid(const char *s);
static const char *const safe_states[]= {
    "idle","pending","held","processing","completed","canceled","aborted","waiting","scanning","done","failed"
};
static const char *state(const char *s) {
    for(size_t i=0;s&&i<sizeof safe_states/sizeof *safe_states;i++)if(!strcmp(s,safe_states[i]))return safe_states[i];
    return "";
}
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
static bool valid_mode(unsigned m) {
    return m==0||m==CLOUD_READY||((m&~(CLOUD_AUTO|7u))==0&&(m&1));
}
static void load_config(void) {
    config=(cloud_config_t){.mode=CLOUD_READY};
    if(load("config",&config,sizeof config)) {
        if(!valid_mode(config.mode)||((config.mode&1)&&!has_bearer(&config)))config.mode=0;
        return;
    }
    // An absent legacy key means factory default, but an explicit legacy off
    // must remain off after OTA. Keep any existing device identity.
    unsigned f;
    cloud_config_t legacy={.mode=CLOUD_READY};
    load("token",legacy.bearer,sizeof legacy.bearer);
    if(load("flags",&f,sizeof f))legacy.mode=f<=7&&valid_mode(f)&&(!(f&1)||has_bearer(&legacy))?f:0;
    config=legacy;
}
static bool token(char out[65]) {
    // Bearer changes require settings_lock and no active poll or CUPS job.
    if(!has_bearer(&config))return false;
    hex(out,config.bearer,sizeof config.bearer);
    return true;
}
// Only MFG/MDL/CMD; exclude serial, UUID, location and arbitrary vendor fields.
static void field(const char *id,const char *key,const char *alt,char out[96]) {
    out[0]=0;
    size_t k=strlen(key),a=strlen(alt);
    bool seen=false;
    for(const char *p=id;*p;) {
        const char *end=strchr(p,';');
        if(!end)end=p+strlen(p);
        const char *v=NULL;
        if((size_t)(end-p)>=k&&!strncasecmp(p,key,k))v=p+k;
        else if((size_t)(end-p)>=a&&!strncasecmp(p,alt,a))v=p+a;
        if(v) {
            if(seen) {
                out[0]=0;
                return;
            }
            seen=true;
            size_t n=end-v;
            if(n>95) {
                out[0]=0;
                return;
            }
            for(size_t i=0;i<n;i++) {
                unsigned char c=v[i];
                if(c<32||c>126||c=='"'||c=='\\') {
                    out[0]=0;
                    return;
                }
            }
            memcpy(out,v,n);
            out[n]=0;
        }
        p=*end?end+1:end;
    }
}
static bool identity(const usb_printer_info_t *i,char m[96],char d[96],char c[96],uint8_t hash[32]) {
    field(i->device_id,"MFG:","MANUFACTURER:",m);
    field(i->device_id,"MDL:","MODEL:",d);
    field(i->device_id,"CMD:","COMMAND SET:",c);
    char b[320];
    int n=snprintf(b,sizeof b,"%04x:%04x\n%s\n%s\n%s",i->vid,i->pid,m,d,c);
    return n>0&&n<sizeof b&&digest(b,n,hash);
}
static uint32_t le(const uint8_t *p) {
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static bool verify_profile(const uint8_t *p) {
    static const uint8_t pub[]= {
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
#include "qemu_signing_key.inc"
#else
#include "adapter_public_key.inc"
#endif
    };
    if(memcmp(p,"OPP1",4)||!le(p+4)||le(p+8)>2||psa_crypto_init()!=PSA_SUCCESS)return false;
    psa_key_attributes_t a=PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a,PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&a,256);
    psa_set_key_usage_flags(&a,PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&a,PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_key_id_t key=0;
    psa_status_t rc=psa_import_key(&a,pub,sizeof pub,&key);
    psa_reset_key_attributes(&a);
    if(rc!=PSA_SUCCESS)return false;
    uint8_t h[32];
    bool ok=digest(p,44,h)&&psa_verify_hash(key,PSA_ALG_ECDSA(PSA_ALG_SHA_256),h,32,p+44,64)==PSA_SUCCESS;
    psa_destroy_key(key);
    return ok;
}
// "Missing CMD" is distinct from an invalid, duplicate or empty CMD field.
static bool has_command_field(const char *id)
{
    for(const char *f=id;*f;) {
        while(*f==' '||*f=='\t')++f;
        if(!strncasecmp(f,"CMD:",4)||!strncasecmp(f,"COMMAND SET:",12))return true;
        const char *sep=strchr(f,';');
        if(!sep)break;
        f=sep+1;
    }
    return false;
}
static bool profile_target(const usb_printer_info_t *i,const printer_driver_t *base,const uint8_t *p)
{
    if(i->ipp_usb)return false;
    char m[96],d[96],c[96];
    uint8_t h[32];
    if(!identity(i,m,d,c,h)||!m[0]||!d[0]||memcmp(h,p+12,32))return false;
    const uint32_t selector=le(p+8);
    if(i->vid==0x04e8&&i->pid==0x3297&&base&&!strcmp(base->id,"generic-spl2"))return selector<=1&&c[0];
    // Only the reviewed, previously unmatched G3010 family with missing CMD.
    // Never override a selected driver or an explicitly conflicting protocol.
    if(i->vid!=CANON_VID||i->pid!=0x183b||base||(selector!=0&&selector!=2)||c[0])return false;
    if(has_command_field(i->device_id))return false;
    return printer_usb_scan_model(NULL,i->vid,i->pid,i->device_id,i->product)!=NULL;
}
const printer_driver_t *cloud_profile_driver(const usb_printer_info_t *i,const printer_driver_t *base) {
    if(!i)return base;
    uint8_t p[PROFILE_SIZE];
    portENTER_CRITICAL(&lock);
    memcpy(p,profile,sizeof p);
    portEXIT_CRITICAL(&lock);
    const uint32_t selector=le(p+8);
    if(!le(p+4)||!selector||!profile_target(i,base,p))return base;
    const printer_driver_t *drv=printer_driver_find(selector==2?"canon-g3010-ivec":"samsung-ml191x-252x");
    return drv?drv:base;
}
static bool enabled(unsigned bit) {
    return (atomic_load(&mode)&(1|bit))==(1|bit);
}
// The reference shown to operators is not the bearer or the enrollment hash.
static bool registration_id(char out[28]) {
    char secret[65], seed[100];
    uint8_t first[32], second[32];
    if(!token(secret))return false;
    bool ok=digest(secret,64,first);
    erase(secret,sizeof secret);
    if(!ok)return false;
    const char prefix[]="OnePrint registration v1:";
    memcpy(seed,prefix,sizeof prefix-1);
    hex(seed+sizeof prefix-1,first,sizeof first);
    if(!digest(seed,sizeof prefix-1+64,second))return false;
    memcpy(out,"op-",3);
    hex(out+3,second,12);
    return true;
}
static void result(const char *id,const char *s) {
    snprintf(result_id,sizeof result_id,"%s",id);
    snprintf(result_state,sizeof result_state,"%s",s);
    receipt_t receipt={0};
    memcpy(receipt.id,result_id,sizeof receipt.id);
    memcpy(receipt.state,result_state,sizeof receipt.state);
    // Pending OTA separately records the intended boot before slot selection.
    // Profile and download-failure receipts also survive a power interruption.
    if(!save("receipt",&receipt,sizeof receipt))ESP_LOGW("cloud", "receipt persistence failed");
}
static void ota_failed(const char *id, const char *reason, size_t received, size_t total) {
    memset(&ota_failure,0,sizeof ota_failure);
    snprintf(ota_failure.id,sizeof ota_failure.id,"%s",id);
    snprintf(ota_failure.reason,sizeof ota_failure.reason,"%s",reason);
    ota_failure.received=received;
    ota_failure.total=total;
    if(!save("ota_failure",&ota_failure,sizeof ota_failure))ESP_LOGW("cloud", "OTA diagnostic persistence failed");
    result(id,"failed");
}
static esp_http_client_handle_t client(const char *url) {
    esp_http_client_config_t cfg= {
        // A TLS handshake plus a 16 KiB diagnostic POST can exceed 4 s on a
        // congested 2.4 GHz link even though the server's proxy allows 15 s.
        // Keep the poll bounded but do not label a healthy link unreachable.
        .url=url,.timeout_ms=15000,.buffer_size=1024,.buffer_size_tx=1024,.disable_auto_redirect=true,
        .crt_bundle_attach=esp_crt_bundle_attach
    };
    return esp_http_client_init(&cfg);
}
// Send no printer/host metadata until an administrator approves this credential.
static bool register_cloud(unsigned start_mode) {
    char secret[65],auth[80];
    if(!token(secret))return false;
    snprintf(auth,sizeof auth,"Bearer %s",secret);
    erase(secret,sizeof secret);
    esp_http_client_handle_t c=client(HOST "/api/v1/control/register");
    int status=0;
    if(c) {
        esp_http_client_set_method(c,HTTP_METHOD_POST);
        if(esp_http_client_set_header(c,"Authorization",auth)==ESP_OK&&
           esp_http_client_set_header(c,"Content-Type","application/json")==ESP_OK&&
           atomic_load(&mode)==start_mode&&esp_http_client_open(c,2)==ESP_OK&&
           atomic_load(&mode)==start_mode&&esp_http_client_write(c,"{}",2)==2&&
           esp_http_client_fetch_headers(c)>=0)status=esp_http_client_get_status_code(c);
        esp_http_client_cleanup(c);
    }
    erase(auth,sizeof auth);
    xSemaphoreTake(settings_lock,portMAX_DELAY);
    bool ok=atomic_load(&mode)==start_mode&&status==200;
    if(atomic_load(&mode)==start_mode) {
        if(status==200||status==202||status==410) {
            atomic_store(&registration,status==202?REG_PENDING:status==410?REG_REVOKED:REG_NONE);
            cloud_contact(LINK_OK);
        } else cloud_contact(http_link(status));
        if(ok&&start_mode==CLOUD_READY) {
            cloud_config_t next=config;
            next.mode=CLOUD_AUTO|1;
            ok=save("config",&next,sizeof next);
            if(ok) {
                config.mode=next.mode;
                atomic_store(&mode,next.mode);
                grant_until=0;
            } else cloud_contact(LINK_LOCAL_ERROR);
            erase(&next,sizeof next);
        }
    }
    xSemaphoreGive(settings_lock);
    return ok;
}
static bool exact(esp_http_client_handle_t h,void *buf,size_t n,int64_t deadline,unsigned bit) {
    size_t at=0;
    while(at<n&&enabled(bit)&&esp_timer_get_time()<deadline) {
        int k=esp_http_client_read(h,(char*)buf+at,n-at);
        if(k<=0)return false;
        at+=k;
    }
    return at==n&&enabled(bit);
}
typedef struct {
    esp_http_client_handle_t h;
    psa_hash_operation_t hash;
    uint8_t expected[32];
    char id[37],version[32];
    size_t received;
    bool consent_held;
    const char *failure;
} transfer_t;
static bool ota_read(void *v,void *b,size_t n,int64_t deadline) {
    transfer_t *t=v;
    bool first=!t->received;
    size_t at=0;
    while(at<n) {
        if(!enabled(2)){t->failure="permission";return false;}
        if(esp_timer_get_time()>=deadline){t->failure="deadline";return false;}
        int k=esp_http_client_read(t->h,(char *)b+at,n-at);
        if(k<=0){t->failure="download";return false;}
        at+=k;
        t->received+=k;
    }
    if(first&&(n!=OTA_SIGNED_PREFIX||memcmp((uint8_t *)b+8,t->version,32))) {
        t->failure="signature_or_version";
        return false;
    }
    if(psa_hash_update(&t->hash,b,n)!=PSA_SUCCESS){t->failure="package_digest";return false;}
    return true;
}
typedef struct {
    char id[37],version[32];
} pending_t;
static bool ota_finish(void *v) {
    transfer_t *t=v;
    uint8_t h[32];
    size_t n=0;
    pending_t p= {
        0
    };
    memcpy(p.id,t->id,sizeof p.id);
    memcpy(p.version,t->version,sizeof p.version);
    t->failure="package_digest";
    if(!esp_http_client_is_complete_data_received(t->h)||psa_hash_finish(&t->hash,h,32,&n)!=PSA_SUCCESS||n!=32||memcmp(h,t->expected,32))return false;
    // Serialize the final consent check and boot-slot commit with local disable.
    t->failure="settings_busy";
    if(xSemaphoreTake(settings_lock,0)!=pdTRUE)return false;
    t->consent_held=true;
    if(!enabled(2)){t->failure="permission";return false;}
    t->failure="persistence";
    if(!save("pending",&p,sizeof p))return false;
    t->failure=NULL;
    return true;
}
static void ota(const char *id,const char *hash,unsigned n,const char *ver) {
    if(!enabled(2)||is_busy()||n<OTA_SIGNED_PREFIX+4096||n>OTA_SIGNED_PREFIX+4*1024*1024)return;
    transfer_t t= {
        .hash=PSA_HASH_OPERATION_INIT
    };
    if(!unhex(hash,t.expected,32)){ota_failed(id,"package_digest",0,n);return;}
    memcpy(t.id,id,37);
    snprintf(t.version,sizeof t.version,"%s",ver);
    char url[180];
    snprintf(url,sizeof url,HOST "/ota/v1/esp32s3-n16r8/%s.espota",hash);
    t.h=client(url);
    if(!t.h){ota_failed(id,"memory",0,n);return;}
    // Cloud transfers can cross slow links. Bound an idle read separately from
    // the total install deadline enforced by web_ota_signed_stream. 15 s was
    // too tight for a 2.2 MB package on a weak Wi-Fi/link; keep the total
    // ten-minute deadline as the real upper bound.
    esp_http_client_set_timeout_ms(t.h,45000);
    const char *err="download", *failure="download";
    if(esp_http_client_open(t.h,0)==ESP_OK&&esp_http_client_fetch_headers(t.h)==n&&!esp_http_client_is_chunked_response(t.h)&&esp_http_client_get_status_code(t.h)==200&&psa_crypto_init()==PSA_SUCCESS&&psa_hash_setup(&t.hash,PSA_ALG_SHA_256)==PSA_SUCCESS)err=web_ota_signed_stream(n,ota_read,ota_finish,&t,&failure);
    psa_hash_abort(&t.hash);
    esp_http_client_cleanup(t.h);
    if(!err) {
        esp_restart();
    }
    else if(strcmp(err,"busy")&&strcmp(err,"not_ready")) {
        ESP_LOGW("cloud", "OTA failed: %s, received %u of %u bytes", err, (unsigned)t.received, n);
        pending_t empty= {
            0
        };
        save("pending",&empty,sizeof empty);
        ota_failed(id,t.failure?t.failure:failure,t.received,n);
    }
    if(t.consent_held)xSemaphoreGive(settings_lock);
}
static void apply(const char *id,const char *wire) {
    uint8_t p[PROFILE_SIZE];
    if(!enabled(4)||is_busy())return;
    if(!unhex(wire,p,sizeof p)||!verify_profile(p)) {
        result(id,"failed");
        return;
    }
    if(!enter_gate())return;
    if(is_busy()||xSemaphoreTake(settings_lock,0)!=pdTRUE){leave_gate();return;}
    usb_printer_info_t i;
    bool ok=enabled(4)&&usb_printer_get_info(&i)&&profile_target(&i,printer_driver_match_usb(i.vid,i.pid,i.device_id,i.product),p);
    if(ok) {
        uint8_t old[PROFILE_SIZE];
        portENTER_CRITICAL(&lock);
        memcpy(old,profile,sizeof old);
        portEXIT_CRITICAL(&lock);
        ok=!memcmp(old,p,sizeof p)||(le(p+4)>le(old+4)&&save("profile",p,sizeof p));
        if(ok) {
            portENTER_CRITICAL(&lock);
            memcpy(profile,p,sizeof p);
            portEXIT_CRITICAL(&lock);
            usb_printer_info_t current;
            if(usb_printer_get_info(&current))print_job_set_printer(&current);
            airprint_esp_driver_changed();
        }
    }
    result(id,ok?"applied":"failed");
    xSemaphoreGive(settings_lock);
    leave_gate();
}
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
static void command(char *s) {
    char *ctx=NULL,*type=strtok_r(s," ",&ctx),*id=strtok_r(NULL," ",&ctx),*arg=strtok_r(NULL," ",&ctx);
    if(!type||!id||!arg||!uuid(id)||!strcmp(id,result_id))return;
    if(!strcmp(type,"profile")&&!strtok_r(NULL," ",&ctx))apply(id,arg);
    else if(!strcmp(type,"ota")) {
        char *size=strtok_r(NULL," ",&ctx),*ver=strtok_r(NULL," ",&ctx);
        if(!size||!ver||strlen(ver)>=32||strtok_r(NULL," ",&ctx)||strlen(size)>7||strspn(size,"0123456789")!=strlen(size))return;
        ota(id,arg,strtoul(size,NULL,10),ver);
    }
}
static void cloud_poll(void) {
    // Do not clear the online flag at the start of every poll: that makes a
    // single slow poll look like an outage until the request finishes.
    char secret[65],auth[80];
    unsigned start_mode=atomic_load(&mode), link=LINK_LOCAL_ERROR;
    if(!(start_mode&1))return;
    if(!token(secret))goto contact;
    snprintf(auth,sizeof auth,"Bearer %s",secret);
    erase(secret,sizeof secret);
    char *diag=usb_diag_json(), *body=heap_caps_malloc(CAP,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!body)body=malloc(CAP);
    if(!diag||!body) {
        free(diag);
        free(body);
        erase(auth,sizeof auth);
        goto contact;
    }
    usb_printer_info_t i= {
        0
    };
    const uint32_t usb_generation = usb_printer_generation();
    usb_printer_get_info(&i);
    char m[96],d[96],c[96],hx[65];
    uint8_t h[32]= {
        0
    };
    if(!identity(&i,m,d,c,h)) {
        goto done;
    }
    hex(hx,h,32);
    if(!c[0]&&has_command_field(i.device_id))strcpy(c,"?invalid");
    const printer_driver_t *drv = i.vid ? print_job_usb_driver() : NULL;
    check_driver(drv,h);
    char probe[100]="null";
    if(drv&&probe_cache.driver==drv&&!memcmp(h,probe_cache.identity,32))
        snprintf(probe,sizeof probe,"{\"bytes\":%u,\"hash\":\"%s\"}",probe_cache.bytes,probe_cache.hash);
    airprint_activity_t a;
    airprint_get_activity(&a);
    scan_info_t scan;
    scan_service_get_info(&scan);
    esp_ota_img_states_t st;
    bool valid=esp_ota_get_state_partition(esp_ota_get_running_partition(),&st)==ESP_OK&&st==ESP_OTA_IMG_VALID;
    pending_t p;
    if(!result_id[0]&&valid&&load("pending",&p,sizeof p)&&p.id[36]==0&&uuid(p.id)&&memchr(p.version,0,sizeof p.version)) {
        result(p.id,!strcmp(p.version,esp_app_get_description()->version)?"installed":"rolled_back");
    } else if(!result_id[0]) {
        receipt_t receipt;
        if(load("receipt",&receipt,sizeof receipt)&&receipt.id[36]==0&&uuid(receipt.id)&&memchr(receipt.state,0,sizeof receipt.state)&&
           (!strcmp(receipt.state,"failed")||!strcmp(receipt.state,"applied")||!strcmp(receipt.state,"installed")||!strcmp(receipt.state,"rolled_back"))) {
            memcpy(result_id,receipt.id,sizeof result_id);
            memcpy(result_state,receipt.state,sizeof result_state);
        }
    }
    if(result_id[0]&&!strcmp(result_state,"failed")&&!ota_failure.id[0])
        load("ota_failure",&ota_failure,sizeof ota_failure);
    char failure_header[96]="";
    if(result_id[0]&&!strcmp(result_state,"failed")&&
       !memcmp(ota_failure.id,result_id,sizeof result_id)&&
       memchr(ota_failure.reason,0,sizeof ota_failure.reason)&&ota_failure.reason[0]&&
       ota_failure.received<=ota_failure.total)
        snprintf(failure_header,sizeof failure_header,"v1 %s %u %u",ota_failure.reason,
                 (unsigned)ota_failure.received,(unsigned)ota_failure.total);
    char r[100]="null";
    if(result_id[0])snprintf(r,sizeof r,"{\"id\":\"%s\",\"state\":\"%s\"}",result_id,result_state);
    bool cups_fallback=i.raw_stream;
#ifdef FORCE_CLOUD_UNKNOWN
    cups_fallback=true;
#endif
    int n=snprintf(body,CAP,"{\"cupsFallback\":%s,\"version\":\"%s\",\"uptime\":%u,\"heap\":%u,\"rssi\":%d,\"otaValid\":%s,\"allowOta\":%s,\"allowProfile\":%s,\"printer\":{\"vid\":%u,\"pid\":%u,\"mfg\":\"%s\",\"mdl\":\"%s\",\"cmd\":\"%s\",\"driver\":\"%s\",\"identity\":\"%s\"},\"print\":\"%s\",\"scan\":\"%s\",\"diagnostics\":%s,\"result\":%s,\"scanner\":%s,\"boot\":\"%s\",\"usbGeneration\":%u,\"probe\":%s}",cups_fallback?"true":"false",
        esp_app_get_description()->version,(unsigned)(esp_timer_get_time()/1000000),(unsigned)esp_get_free_heap_size(),wifi_rssi(),valid?"true":"false",enabled(2)?"true":"false",enabled(4)?"true":"false",i.vid,i.pid,m,d,c,drv?drv->id:"",hx,state(a.job.state),state(scan.state),diag,r,print_job_usb_scan_model()?"true":"false",boot_id,(unsigned)usb_generation,probe);
    free(diag);
    diag=NULL;
    if(n<=0||n>=CAP||!enabled(0)||usb_generation!=usb_printer_generation())goto done;
    esp_http_client_handle_t cli=client(HOST "/api/v1/control/poll");
    if(cli) {
        char response[400];
        bool ok=false;
        link=LINK_UNREACHABLE;
        esp_http_client_set_method(cli,HTTP_METHOD_POST);
        if(failure_header[0])esp_http_client_set_header(cli,"X-OnePrint-OTA-Failure",failure_header);
        if(esp_http_client_set_header(cli,"Authorization",auth)==ESP_OK&&esp_http_client_set_header(cli,"Content-Type","application/json")==ESP_OK&&
           esp_http_client_set_header(cli,"X-OnePrint-CUPS-Capability","mismatch-v1")==ESP_OK&&esp_http_client_open(cli,n)==ESP_OK&&enabled(0)&&esp_http_client_write(cli,body,n)==n) {
            int64_t len=esp_http_client_fetch_headers(cli);
            int status=len>=0?esp_http_client_get_status_code(cli):0;
            if(status!=200)link=http_link(status);
            if(len>0&&len<sizeof response&&!esp_http_client_is_chunked_response(cli)&&status==200&&exact(cli,response,len,esp_timer_get_time()+5000000,0)&&esp_http_client_is_complete_data_received(cli)) {
                response[len]=0;
                ok=true;
            }
        }
        esp_http_client_cleanup(cli);
        xSemaphoreTake(settings_lock,portMAX_DELAY);
        ok=ok&&atomic_load(&mode)==start_mode;
        if(ok) {
            cloud_contact(LINK_OK);
            atomic_store(&online,true);
            unsigned now=(unsigned)(esp_timer_get_time()/1000000);
            if((drv ? !strcmp(response,"cups-ready-mismatch") : !strcmp(response,"cups-ready")) &&
               i.raw_stream&&!i.ipp_usb&&usb_generation==usb_printer_generation()) {
                if(cups_ready_until<=now||cups_generation!=usb_generation||cups_local_driver!=drv||memcmp(cups_identity,h,sizeof h)) {
                    uint8_t nonce[16];
                    esp_fill_random(nonce,sizeof nonce);
                    hex(cups_ticket,nonce,sizeof nonce);
                    memcpy(cups_identity,h,sizeof h);
                }
                cups_generation=usb_generation;
                cups_local_driver=drv;
                cups_ready_until=now+65;
            } else cups_ready_until=0;
        }
        xSemaphoreGive(settings_lock);
        if(ok)link=LINK_OK;
        if(ok&&enabled(0)) {
            // The previous report was acknowledged. Clear persisted completion only now.
            if(result_id[0]) {
                // Do not accept another maintenance task until the old receipt
                // is safely cleared; duplicate receipts are harmless on server.
                if(load("pending",&p,sizeof p)&&!memcmp(p.id,result_id,37)) {
                    pending_t empty={0};
                    if(!save("pending",&empty,sizeof empty))goto done;
                }
                receipt_t empty={0};
                if(!save("receipt",&empty,sizeof empty))goto done;
                result_id[0]=0;
                result_state[0]=0;
                memset(&ota_failure,0,sizeof ota_failure);
            }
            free(diag);
            diag=NULL;
            free(body);
            body=NULL;
            erase(auth,sizeof auth);
            command(response);
        }
    }
done:
    free(diag);
    free(body);
    erase(auth,sizeof auth);
contact:
    if(link!=LINK_OK) {
        xSemaphoreTake(settings_lock,portMAX_DELAY);
        if(atomic_load(&mode)==start_mode) {
            // A single poll timeout must not flap a link that succeeded less
            // than 90 s ago; keep the control session online and let the next
            // poll repair it. Persistent failure still goes offline.
            const int64_t now=esp_timer_get_time();
            const bool recent=cloud_last_success_us&&now-cloud_last_success_us<90LL*1000000LL;
            if(!recent)atomic_store(&online,false);
            cups_ready_until=0;
            cloud_contact(link);
        }
        xSemaphoreGive(settings_lock);
    }
}
#if !defined(PRINTSERVER_QEMU_SELFTEST) || defined(PRINTSERVER_QEMU_CLOUD_TEST)
static void poll_if_enabled(void) {
    if(xSemaphoreTake(settings_lock,0)!=pdTRUE)return;
    unsigned m=atomic_load(&mode);
    bool run=m&&!is_busy()&&!atomic_load(&cups_busy);
    if(run&&m==CLOUD_READY&&!has_bearer(&config)) {
        cloud_config_t next=config;
        esp_fill_random(next.bearer,sizeof next.bearer);
        run=has_bearer(&next)&&save("config",&next,sizeof next);
        if(run)config=next;
        else cloud_contact(LINK_LOCAL_ERROR);
        erase(&next,sizeof next);
    }
    polling=run;
    xSemaphoreGive(settings_lock);
    if(run) {
        if((m!=CLOUD_READY&&(!(m&CLOUD_AUTO)||atomic_load(&online)))||register_cloud(m))cloud_poll();
        xSemaphoreTake(settings_lock,portMAX_DELAY);
        polling=false;
        xSemaphoreGive(settings_lock);
    }
}
#endif
static void worker(void *arg) {
    (void)arg;
    for(;;) {
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
        if(!atomic_load(&mode))atomic_store(&online,false);
        else poll_if_enabled();
        vTaskDelay(pdMS_TO_TICKS(4000));  // Keep the server's real poll rate limit.
#else
        if(!atomic_load(&mode)||!wifi_connected())atomic_store(&online,false);
#ifndef PRINTSERVER_QEMU_SELFTEST
        else if(time(NULL)>1735689600)poll_if_enabled();
#else
        // Tests exercise local consent only; never contact the production service.
        (void)cloud_poll;
#endif
        vTaskDelay(pdMS_TO_TICKS(30000));
#endif
    }
}
void cloud_start(bool (*busy)(void),bool (*enter)(void),void (*leave)(void)) {
    uint8_t boot_nonce[16];
    esp_fill_random(boot_nonce,sizeof boot_nonce);
    hex(boot_id,boot_nonce,sizeof boot_nonce);
    is_busy=busy;
    enter_gate=enter;
    leave_gate=leave;
    settings_lock=xSemaphoreCreateMutex();
    if(!settings_lock)return;
    load_config();
    atomic_store(&mode,config.mode);
    uint8_t p[PROFILE_SIZE];
    if(load("profile",p,sizeof p)&&verify_profile(p)) {
        portENTER_CRITICAL(&lock);
        memcpy(profile,p,sizeof p);
        portEXIT_CRITICAL(&lock);
        usb_printer_info_t i;
        if(enter_gate()) {
            if(usb_printer_get_info(&i)) {
                print_job_set_printer(&i);
                airprint_esp_driver_changed();
            }
            leave_gate();
        }
    }
    esp_log_level_set("HTTP_CLIENT",ESP_LOG_WARN);
    atomic_store(&started,true);
    if(config.mode)xTaskCreate(worker,"cloud",12288,NULL,2,&worker_handle);
}
static void reply(airprint_http_t *h,const char *status,const char *s) {
    airprint_http_send_ex(h,status,"application/json","Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n",s,strlen(s));
}
static bool cloud_settings(airprint_http_t *h,const char *method,const char *csrf) {
    if(!strcmp(method,"GET")) {
        char s[352], ref[28]="";
        unsigned m=atomic_load(&mode), r=atomic_load(&registration);
        if(m)registration_id(ref);
        const char *link=!m?"off":cloud_link==LINK_OK?"ok":cloud_link==LINK_UNREACHABLE?"unreachable":
            cloud_link==LINK_REJECTED?"rejected":cloud_link==LINK_LOCAL_ERROR?"local_error":"waiting";
#if !defined(PRINTSERVER_QEMU_SELFTEST)
        if(m&&!wifi_connected())link="wifi_offline";
        else if(m&&time(NULL)<=1735689600)link="waiting_time";
#endif
        const char *cstatus=cloud_status()==CLOUD_ONLINE?"online":
            cloud_status()==CLOUD_UNREACHABLE?"unreachable":"unknown";
        const long long age=m&&cloud_last_success_us?(esp_timer_get_time()-cloud_last_success_us)/1000000:-1;
        snprintf(s,sizeof s,"{\"enabled\":%s,\"flags\":%u,\"online\":%s,\"autoRegistration\":true,\"autoManaged\":%s,\"registration\":\"%s\",\"deviceRef\":\"%s\",\"cloudLink\":\"%s\",\"cloudStatus\":\"%s\",\"lastCloudSuccessAgo\":%lld}",
                 m?"true":"false",m&7,(m&1)&&atomic_load(&online)?"true":"false",m&CLOUD_AUTO?"true":"false",
                 !m?"off":r==REG_REVOKED?"revoked":r==REG_PENDING?"pending":(m&1)?"approved":"waiting",ref,link,cstatus,age);
        reply(h,"200 OK",s);
        return true;
    }
    if(strcmp(method,"POST")||strcmp(airprint_http_content_type(h),"application/x-espprint-settings")) {
        airprint_http_close_after_response(h);
        reply(h,"400 Bad Request","{}");
        return true;
    }
    int64_t n=airprint_http_body_length(h);
    char b[224];
    if(n<=0||n>=sizeof b||airprint_http_read_body(h,b,n)!=n) {
        airprint_http_close_after_response(h);
        reply(h,"400 Bad Request","{}");
        return true;
    }
    b[n]=0;
    size_t l=strlen(csrf);
    if((size_t)n<=l||strncmp(b,csrf,l)||b[l]!='\n'||strlen(b)!=n) {
        reply(h,"403 Forbidden","{}");
        return true;
    }
    char *v=b+l+1;
    if(!strcmp(v,"off")||!strcmp(v,"on")) {
        bool off=!strcmp(v,"off");
        if(!off&&LAN_TOKEN[0]&&!airprint_token_matches(LAN_TOKEN,airprint_http_auth_token(h))) {
            reply(h,"403 Forbidden","{}");
            return true;
        }
        if(!off&&!worker_handle&&xTaskCreate(worker,"cloud",12288,NULL,2,&worker_handle)!=pdPASS) {
            reply(h,"503 Service Unavailable","{}");
            return true;
        }
        if(!off&&atomic_load(&mode)) {
            reply(h,"200 OK","{\"enabled\":true}");
            return true;
        }
        cloud_config_t next=config;
        next.mode=off?0:CLOUD_READY;
        if(off) {
            grant_until=0;
            atomic_store(&mode,0); // Fail closed even if persistence fails.
            atomic_store(&registration,REG_NONE);
            cloud_reset_contact();
            cups_ready_until=0;
            atomic_store(&online,false);
        }
        bool ok=save("config",&next,sizeof next);
        if(ok) {
            config.mode=next.mode; // No concurrent change to the bearer bytes.
            atomic_store(&mode,next.mode);
        }
        erase(&next,sizeof next);
        reply(h,ok?"200 OK":"500 Internal Server Error",off?"{\"enabled\":false}":"{\"enabled\":true}");
        return true;
    }
    if(!atomic_load(&mode)) {
        reply(h,"403 Forbidden","{}");
        return true;
    }
    if(!strncmp(v,"permissions\n",12)) {
        unsigned m=atomic_load(&mode);
        const char *p=v+12;
        if(!(m&CLOUD_AUTO)||strlen(p)!=1||p[0]<'1'||p[0]>'7'||!((p[0]-'0')&1)||
           (LAN_TOKEN[0]&&!airprint_token_matches(LAN_TOKEN,airprint_http_auth_token(h)))) {
            reply(h,"403 Forbidden","{}");
            return true;
        }
        cloud_config_t next=config;
        next.mode=CLOUD_AUTO|(p[0]-'0');
        bool ok=save("config",&next,sizeof next);
        if(ok) {
            config.mode=next.mode;
            atomic_store(&mode,next.mode);
        }
        erase(&next,sizeof next);
        reply(h,ok?"200 OK":"500 Internal Server Error","{}");
        return true;
    }
    if(!strcmp(v,"challenge")) {
        int64_t now=esp_timer_get_time();
        if(grant_until<=now) {
            esp_fill_random(grant_nonce,sizeof grant_nonce);
            grant_until=now+GRANT_LIFETIME_US;
        }
        char nonce[65],s[128];
        hex(nonce,grant_nonce,sizeof grant_nonce);
        snprintf(s,sizeof s,"{\"challenge\":\"%s\",\"expiresIn\":%lld}",nonce,
                 (long long)((grant_until-now+999999)/1000000));
        reply(h,"200 OK",s);
        return true;
    }
    bool rotate=!strncmp(v,"rotate\n",7);
    if(rotate)v+=7;
    if(v[0]<'1'||v[0]>'7'||!((v[0]-'0')&1)||v[1]!='\n'||
       (LAN_TOKEN[0]&&!airprint_token_matches(LAN_TOKEN,airprint_http_auth_token(h)))) {
        reply(h,"403 Forbidden","{}");
        return true;
    }
    if(polling||atomic_load(&cups_busy)) {
        reply(h,"503 Service Unavailable","{}");
        return true;
    }
    unsigned f=v[0]-'0';
    const char *proof=v+2;
    uint8_t signature[64];
    bool granted=false;
    if(!strncmp(proof,"grant:",6)) {
        granted=grant_until>esp_timer_get_time()&&unhex(proof+6,signature,sizeof signature)&&
            ota_cloud_grant(grant_nonce,f|(rotate?GRANT_ROTATE:0),signature)&&grant_until>esp_timer_get_time();
    } else if(!rotate&&strlen(proof)==8) {
        granted=web_ota_consume_code((const uint8_t*)proof);
    }
    if(!granted) {
        reply(h,"403 Forbidden","{}");
        return true;
    }
    // Invalidate the outstanding challenge after either authorization method.
    grant_until=0;
    if(!worker_handle&&xTaskCreate(worker,"cloud",12288,NULL,2,&worker_handle)!=pdPASS) {
        reply(h,"503 Service Unavailable","{}");
        return true;
    }
    cloud_config_t next=config;
    next.mode=f;
    if(rotate||!has_bearer(&next))esp_fill_random(next.bearer,sizeof next.bearer);
    char t[65],enroll[65],s[144];
    uint8_t hash[32];
    hex(t,next.bearer,sizeof next.bearer);
    bool ok=has_bearer(&next)&&digest(t,64,hash)&&save("config",&next,sizeof next);
    erase(t,sizeof t);
    if(ok)config=next;
    erase(&next,sizeof next);
    if(!ok) {
        reply(h,"500 Internal Server Error","{}");
        return true;
    }
    hex(enroll,hash,32);
    atomic_store(&online,false);
    cups_ready_until=0;
    atomic_store(&registration,REG_NONE);
    cloud_reset_contact();
    atomic_store(&mode,f);
    snprintf(s,sizeof s,"{\"enabled\":true,\"flags\":%u,\"enrollment\":\"%s\"}",f,enroll);
    reply(h,"200 OK",s);
    return true;
}
bool cloud_http(airprint_http_t *h,const char *method,const char *path,const char *csrf)
{
    if(strcmp(path,"/api/settings/cloud"))return false;
    if(!atomic_load(&started)||!settings_lock||xSemaphoreTake(settings_lock,0)!=pdTRUE) {
        airprint_http_close_after_response(h);
        reply(h,"503 Service Unavailable","{}");
        return true;
    }
    bool ret=cloud_settings(h,method,csrf);
    xSemaphoreGive(settings_lock);
    return ret;
}

// Only the server can approve the reviewed generic-driver bypass. Locally
// recheck the exact driver and attachment; do not turn it into a queue driver.
static bool cups_ready(unsigned generation)
{
    return enabled(0) && !printer_target_is_net() &&
        cups_ready_until > (unsigned)(esp_timer_get_time()/1000000) && cups_generation == generation &&
        usb_printer_get_info(&(usb_printer_info_t){0}) && print_job_usb_driver() == cups_local_driver &&
        generation == usb_printer_generation();
}

typedef struct {
    airprint_http_t *http;
    unsigned generation;
    int64_t deadline;
    char id[37], digest[65];
} cups_job_t;

static bool cups_stopped(void *arg)
{
    cups_job_t *job=arg;
    return !enabled(0)||printer_target_is_net()||usb_printer_generation()!=job->generation||
        web_ota_busy()||management_restarting()||esp_timer_get_time()>job->deadline||airprint_http_peer_closed(job->http);
}

static esp_err_t cups_header(esp_http_client_event_t *e)
{
    if(e->event_id!=HTTP_EVENT_ON_HEADER)return ESP_OK;
    cups_job_t *j=e->user_data;
    if(!strcasecmp(e->header_key,"X-Job-ID")&&strlen(e->header_value)==36) memcpy(j->id,e->header_value,37);
    if(!strcasecmp(e->header_key,"X-Output-SHA256")&&strlen(e->header_value)==64) memcpy(j->digest,e->header_value,65);
    return ESP_OK;
}

static void cups_receipt(const char *auth,const char *id,bool sent)
{
    if(!uuid(id)||!enabled(0))return;
    esp_http_client_handle_t c=client(HOST "/api/v1/control/cups/receipt");
    if(!c)return;
    char body[80];
    int n=snprintf(body,sizeof body,"{\"id\":\"%s\",\"sent\":%s}",id,sent?"true":"false");
    esp_http_client_set_method(c,HTTP_METHOD_POST);
    if(esp_http_client_set_header(c,"Authorization",auth)==ESP_OK&&esp_http_client_set_header(c,"Content-Type","application/json")==ESP_OK&&
       esp_http_client_open(c,n)==ESP_OK&&esp_http_client_write(c,body,n)==n)esp_http_client_fetch_headers(c);
    esp_http_client_cleanup(c);
}

#ifdef PRINTSERVER_QEMU_CLOUD_TEST
// Same USB job queue as the emulator's RAW/scan paths; no simulated USB writes
// or alternate host are linked into hardware firmware.
extern esp_err_t cups_sink_begin(usb_job_stop_fn stop,void *ctx);
extern esp_err_t cups_sink_write(const uint8_t *data,size_t len);
extern esp_err_t cups_sink_flush(void);
extern void cups_sink_end(bool abort_job);
#else
static esp_err_t cups_sink_begin(usb_job_stop_fn stop,void *ctx)
{
    return usb_printer_raw_job_begin_interruptible(8000,stop,ctx);
}
#define cups_sink_write usb_printer_write
#define cups_sink_flush usb_printer_flush
#define cups_sink_end usb_printer_job_end
#endif

static bool cups_attachment(const printer_driver_t *local,const uint8_t expected[32])
{
    usb_printer_info_t i;
    uint8_t hash[32];
    char m[96],d[96],cmd[96];
    return usb_printer_get_info(&i)&&i.raw_stream&&!i.ipp_usb&&identity(&i,m,d,cmd,hash)&&
           (cmd[0]||!has_command_field(i.device_id))&&!memcmp(expected,hash,sizeof hash)&&print_job_usb_driver()==local;
}

static const char *cups_send(airprint_http_t *h,unsigned generation,const printer_driver_t *local,const uint8_t expected[32],int64_t n,bool *sent)
{
    char printer[65],gen[12],auth[80],secret[65];
    if(!cups_attachment(local,expected)||!token(secret))return "no_reviewed_driver";
    hex(printer,expected,32);
    snprintf(gen,sizeof gen,"%u",generation);
    snprintf(auth,sizeof auth,"Bearer %s",secret);
    erase(secret,sizeof secret);
    cups_job_t job={.http=h,.generation=generation,.deadline=esp_timer_get_time()+75000000};
    const esp_http_client_config_t config={.url=HOST "/api/v1/control/cups",.timeout_ms=55000,.buffer_size=1024,.buffer_size_tx=1024,
        .disable_auto_redirect=true,.crt_bundle_attach=esp_crt_bundle_attach,.event_handler=cups_header,.user_data=&job};
    esp_http_client_handle_t c=esp_http_client_init(&config);
    uint8_t *block=malloc(4096), *spool=NULL;
    bool owns_usb=false, wrote_usb=false;
    const char *error="conversion_failed",*stage="init";
    if(!c||!block||cups_stopped(&job))goto cleanup;
    stage="connect";
    ESP_LOGI("cloudcups","stage=connect");
    esp_http_client_set_method(c,HTTP_METHOD_POST);
    esp_http_client_set_timeout_ms(c,30000);
    if(esp_http_client_set_header(c,"Authorization",auth)!=ESP_OK||
       esp_http_client_set_header(c,"Content-Type","application/pdf")!=ESP_OK||
       esp_http_client_set_header(c,"X-Printer-Identity",printer)!=ESP_OK||
       esp_http_client_set_header(c,"X-USB-Generation",gen)!=ESP_OK||
       esp_http_client_set_header(c,"X-Device-Boot",boot_id)!=ESP_OK||
       esp_http_client_set_header(c,"X-Local-Driver",local?local->id:"none")!=ESP_OK||esp_http_client_open(c,(int)n)!=ESP_OK)goto cleanup;
    stage="upload";
    ESP_LOGI("cloudcups","stage=upload n=%lld",(long long)n);
    for(int64_t left=n;left>0;) {
        if(cups_stopped(&job)){stage="upload stopped";goto cleanup;}
        int got=airprint_http_read_some(h,block,left>4096?4096:(size_t)left);
        if(got<=0){stage="short upload";goto cleanup;}
        if(esp_http_client_write(c,(const char*)block,got)!=got){stage="cloud write";goto cleanup;}
        left-=got;
    }
    stage="response";
    ESP_LOGI("cloudcups","stage=response");
    esp_http_client_set_timeout_ms(c,55000);
    int64_t len=esp_http_client_fetch_headers(c);
    if(esp_http_client_get_status_code(c)==503) {error="converter_busy";goto cleanup;}
    if(esp_http_client_get_status_code(c)==409) {error="no_reviewed_driver";goto cleanup;}
    if(len<100||len>CUPS_RESULT_MAX||len>sbuf_size()||esp_http_client_is_chunked_response(c)||esp_http_client_get_status_code(c)!=200||!uuid(job.id))goto cleanup;
    stage="digest header";
    uint8_t want[32],actual[32];
    if(!unhex(job.digest,want,sizeof want)||cups_stopped(&job))goto cleanup;
    // Wait behind active print/scan work before reserving the shared buffer.
    // No USB write happens until the entire response validates.
    job.deadline=esp_timer_get_time()+95000000;
    error="usb_busy";
    if(cups_stopped(&job)||print_job_usb_driver()!=local||
       cups_sink_begin(cups_stopped,&job)!=ESP_OK)goto cleanup;
    owns_usb=true;
    if(cups_stopped(&job)||!cups_attachment(local,expected))goto cleanup;
    stage="download";
    ESP_LOGI("cloudcups","stage=download len=%lld",(long long)len);
    size_t cap;
    spool=sbuf_acquire(SBUF_PRINT,&cap);
    if(!spool||len>cap)goto cleanup;
    error="conversion_failed";
    esp_http_client_set_timeout_ms(c,8000);
    job.deadline=esp_timer_get_time()+35000000;
    for(size_t at=0;at<(size_t)len;) {
        if(cups_stopped(&job))goto cleanup;
        size_t left=(size_t)len-at;
        int got=esp_http_client_read(c,(char*)spool+at,left>4096?4096:left);
        if(got<=0)goto cleanup;
        at+=got;
    }
    if(!esp_http_client_is_complete_data_received(c)||!digest(spool,(size_t)len,actual)||memcmp(actual,want,sizeof want)||
       !cups_attachment(local,expected))goto cleanup;
    esp_http_client_cleanup(c);
    c=NULL;
    error="usb_unconfirmed";
    stage="USB";
    ESP_LOGI("cloudcups","stage=USB len=%zu",len);
    job.deadline=esp_timer_get_time()+90000000;
    size_t at=0;
    while(at<(size_t)len&&!cups_stopped(&job)) {
        size_t count=(size_t)len-at;if(count>4096)count=4096;
        wrote_usb=true;
        if(cups_sink_write(spool+at,count)!=ESP_OK)break;
        at+=count;
    }
    *sent=at==(size_t)len&&!cups_stopped(&job)&&cups_sink_flush()==ESP_OK&&usb_printer_generation()==generation;
cleanup:
    if(!*sent)ESP_LOGW("cloud","CUPS job stopped at %s (%d)",stage,c?esp_http_client_get_status_code(c):0);
    if(c)esp_http_client_cleanup(c);
    if(spool)sbuf_release(SBUF_PRINT,0);
    if(owns_usb)cups_sink_end(wrote_usb&&!*sent);
    free(block);
    cups_receipt(auth,job.id,*sent);
    erase(auth,sizeof auth);
    return error;
}

bool cloud_cups_http(airprint_http_t *h,const char *method)
{
    const unsigned gen=usb_printer_generation();
    if(!access_control_http(NULL,h,method,"/api/cups-print",true)) {
        airprint_http_close_after_response(h);
        reply(h,"403 Forbidden","{\"error\":\"denied\"}");
    } else if(!airprint_token_matches(LAN_TOKEN,airprint_http_auth_token(h))) {
        airprint_http_close_after_response(h);
        reply(h,"401 Unauthorized","{\"error\":\"denied\"}");
    } else if(strcmp(method,"GET")&&strcmp(method,"POST")) {
        airprint_http_close_after_response(h);
        reply(h,"405 Method Not Allowed","{}");
    } else {
        const bool read=!strcmp(method,"GET");
        const char *ticket=airprint_http_cups_ticket(h);
        char lease[sizeof cups_ticket]="";
        uint8_t identity_at_offer[32];
        const printer_driver_t *local=NULL;
        bool ready=false, reserved=false;
        if(atomic_load(&started)&&xSemaphoreTake(settings_lock,0)==pdTRUE) {
            ready=cups_ready(gen);
            if(ready) {
                local=cups_local_driver;
                memcpy(lease,cups_ticket,sizeof lease);
                memcpy(identity_at_offer,cups_identity,sizeof identity_at_offer);
                if(!read&&((local||ticket[0])&&strcmp(ticket,lease)))ready=false;
                if(!read&&ready&&!polling)reserved=!atomic_exchange(&cups_busy,true);
            }
            xSemaphoreGive(settings_lock);
        }
        if(read) {
            airprint_http_close_after_response(h);
            char json[160];
            if(ready)snprintf(json,sizeof json,"{\"ready\":true,\"reason\":\"%s\",\"ticket\":\"%s\"}",local?"mismatch":"unmatched",lease);
            reply(h,"200 OK",ready?json:"{\"ready\":false}");
            return true;
        }
        if(!ready) {
            airprint_http_close_after_response(h);
            reply(h,"409 Conflict","{\"error\":\"no_reviewed_driver\"}");
            return true;
        }
        if(!reserved) {
            airprint_http_close_after_response(h);
            reply(h,"503 Service Unavailable","{\"error\":\"converter_busy\"}");
            return true;
        }
        int64_t n=airprint_http_body_length(h);
        if(strcmp(airprint_http_content_type(h),"application/x-oneprint-cups-pdf")||n<8||n>CUPS_UPLOAD_MAX) {
            atomic_store(&cups_busy,false);
            airprint_http_close_after_response(h);
            reply(h,"400 Bad Request","{\"error\":\"invalid_pdf\"}");
        } else {
            bool sent=false;
            const char *error=cups_send(h,gen,local,identity_at_offer,n,&sent);
            atomic_store(&cups_busy,false);
            char json[64];
            snprintf(json,sizeof json,"{\"error\":\"%s\"}",error);
            airprint_http_close_after_response(h);
            reply(h,sent?"200 OK":"502 Bad Gateway",sent?"{\"sent\":true}":json);
        }
    }
    return true;
}

bool cloud_online(void)
{
    return atomic_load(&online);
}

bool cloud_enabled(void)
{
    return (atomic_load(&mode) & 1u) != 0;
}

cloud_status_t cloud_status(void)
{
    if (!cloud_enabled()) return CLOUD_UNKNOWN;
    if (atomic_load(&online)) return CLOUD_ONLINE;
    return atomic_load(&attempted) ? CLOUD_UNREACHABLE : CLOUD_UNKNOWN;
}
