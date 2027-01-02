#include "cloud_control.h"
#include "cloud_origin.h"
#include "web_ota.h"
#include "ota_signature.h"
#include "catalog.h"
#include "driver_pack.h"
#include "log_capture.h"
#include "usb_diag.h"
#include "print_job.h"
#include "remote_print.h"
#include "webrtc_p2p.h"
#include "pdf.h"
#include "usb_ipp_transport.h"
#include "airprint_esp.h"
#include "scan_service.h"
#include "shared_buf.h"
#include "printer_target.h"
#include "printer_fw_policy.h"
#include "printer_fw_store.h"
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
#include "esp_sntp.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "heap_diag.h"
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
// The poll runs an mbedTLS handshake and NVS writes on this task, so its stack
// must stay internal: a PSRAM stack would fault while a flash write has the
// cache disabled. The measured peak was 11092 B of 12288, leaving 1196 B;
// 16 KB keeps about half the stack free. Both bounds are asserted here and
// mirrored by tools/preflight.ps1. The stack is pinned to internal RAM with
// MALLOC_CAP_INTERNAL: the global malloc threshold is not a guarantee, and a
// PSRAM stack faults while a flash write has the cache disabled.
#define CLOUD_WORKER_STACK (16 * 1024)
_Static_assert(CLOUD_WORKER_STACK >= 16 * 1024, "cloud worker: mbedTLS + NVS need this headroom");
_Static_assert(CLOUD_WORKER_STACK <= 20 * 1024, "cloud worker: an internal stack this large starves the heap");
#if defined(PRINTSERVER_QEMU_CLOUD_TEST) && !defined(PRINTSERVER_QEMU_SELFTEST)
#error Cloud fixture must never be enabled in a hardware build
#endif
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
// Slirp maps its virtual gateway to the harness's host loopback listener.
#define HOST "http://192.168.4.2:18767"
#else
#define HOST ONEPRINT_DEVICE_ORIGIN
#endif
#ifndef OTA_HOST
#define OTA_HOST HOST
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
static void cloud_contact(unsigned link) {
    cloud_link=link;
    if(link==LINK_OK)cloud_last_success_us=esp_timer_get_time();
}
static void cloud_reset_contact(void) {
    cloud_link=LINK_WAITING;
    cloud_last_success_us=0;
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
static atomic_bool cups_busy, remote_enabled, sync_print_consent;
static atomic_bool usbip_mode;
// Lease fields protected by settings_lock, invalidation may be asynchronous.
#include "system_print.h"
static system_grant_t cups_grant;
static atomic_uint system_until,grant_generation;
static unsigned cups_generation, cups_mismatch_until;
static const printer_driver_t *cups_local_driver;
static char cups_ticket[33];
static uint8_t cups_identity[32];
static atomic_uint cups_ready_until;
#define CUPS_UPLOAD_MAX SYSTEM_MAX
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
// Cloud printer catalog: two immutable buffers so a download never changes the
// bytes a concurrent matcher is reading; the old buffer is kept until the next
// download reuses it. PSRAM only, absent when the cloud is off.
static uint8_t *catalog_buf[2];
static unsigned catalog_len[2];
static unsigned catalog_active;
static uint32_t catalog_version;
// OPD1 signed driver & enhanced matching packs: double-buffered per scope
// (fleet "drvpack" <= 4096 B, device "opd_dev" <= 2048 B) in PSRAM with heap fallback.
static uint8_t *drvpack_buf[2];
static unsigned drvpack_active;
static uint8_t drvpack_sha[32];
static uint8_t *opd_dev_buf[2];
static unsigned opd_dev_active;
static uint8_t opd_dev_sha[32];
static char result_id[37], result_state[16];
static char boot_id[33];
static uint8_t acked_diag_hash[32];
static bool has_acked_diag_hash;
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
typedef struct { char id[37], state[16]; } old_receipt_t;
typedef struct {
    old_receipt_t base;
    uint32_t received,total;
    uint8_t download;
} receipt_t;
static receipt_t last_receipt;
static bool simple_receipt;
static bool uuid(const char *s);
static const char *const safe_states[]= {
    "idle","pending","held","processing","completed","canceled","aborted","waiting","scanning","done","failed"
};
static const char *state(const char *s) {
    for(size_t i=0;s&&i<sizeof safe_states/sizeof *safe_states;i++)if(!strcmp(s,safe_states[i]))return safe_states[i];
    return "";
}
// Printer strings (IEEE-1284 MFG/MDL/CMD) are not JSON-safe; escape quotes,
// backslashes and control bytes before they enter the poll body.
static void json_escape(char *out,size_t cap,const char *in) {
    size_t o=0;
    if(!cap)return;
    for(;in&&*in&&o+7<cap;in++) {
        unsigned char c=(unsigned char)*in;
        switch(c) {
        case '"': case '\\': out[o++]='\\'; out[o++]=(char)c; break;
        case '\n': out[o++]='\\'; out[o++]='n'; break;
        case '\r': out[o++]='\\'; out[o++]='r'; break;
        case '\t': out[o++]='\\'; out[o++]='t'; break;
        default:
            if(c<0x20)o+=(size_t)snprintf(out+o,cap-o,"\\u%04x",c);
            else out[o++]=(char)c;
        }
    }
    out[o]=0;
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
// Cloud-connected devices unconditionally accept cryptographically signed
// firmware updates (bit 2) and signed printer driver/profile packs (bit 4).
static unsigned managed_mode(unsigned m) {
    return (m&1u) ? (m|6u) : m;
}
static void load_config(void) {
    config=(cloud_config_t){.mode=CLOUD_READY};
    if(load("config",&config,sizeof config)) {
        if(!valid_mode(config.mode)||((config.mode&1)&&!has_bearer(&config)))config.mode=0;
        config.mode=managed_mode(config.mode);
        return;
    }
    // An absent legacy key means factory default, but an explicit legacy off
    // must remain off after OTA. Keep any existing device identity.
    unsigned f;
    cloud_config_t legacy={.mode=CLOUD_READY};
    load("token",legacy.bearer,sizeof legacy.bearer);
    if(load("flags",&f,sizeof f))legacy.mode=f<=7&&valid_mode(f)&&(!(f&1)||has_bearer(&legacy))?managed_mode(f):0;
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
static bool verify_signature(const uint8_t *body,size_t n,const uint8_t *sig) {
    static const uint8_t pub[]= {
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
#include "qemu_signing_key.inc"
#else
#include "adapter_public_key.inc"
#endif
    };
    if(!body||!sig||psa_crypto_init()!=PSA_SUCCESS)return false;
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
    bool ok=digest(body,n,h)&&psa_verify_hash(key,PSA_ALG_ECDSA(PSA_ALG_SHA_256),h,32,sig,64)==PSA_SUCCESS;
    psa_destroy_key(key);
    return ok;
}
static bool verify_profile(const uint8_t *p) {
    if(memcmp(p,"OPP1",4)||!le(p+4)||le(p+8)>2)return false;
    return verify_signature(p,44,p+44);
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
static const printer_driver_t *catalog_driver(const usb_printer_info_t *i) {
    portENTER_CRITICAL(&lock);
    unsigned a=catalog_active;
    const uint8_t *b=catalog_buf[a];
    size_t n=catalog_len[a];
    portEXIT_CRITICAL(&lock);
    printer_catalog_t cat;
    if(!b||!n||!printer_catalog_parse(b,n,&cat))return NULL;
    char id[PRINTER_CATALOG_MAX_ID+1];
    if(!printer_catalog_match(&cat,i->vid,i->pid,i->device_id,i->product,id,sizeof id))return NULL;
    return printer_driver_find(id);
}
const printer_driver_t *cloud_profile_driver(const usb_printer_info_t *i,const printer_driver_t *base) {
    if(!i)return base;
    char m[96],d[96],c[96];
    uint8_t h[32];
    bool has_id=identity(i,m,d,c,h);
    const printer_driver_t *matched=NULL;
    // 1. Per-device OPD1 override (highest priority, may override or block with "none").
    if(opd_match_scope(OPD_SCOPE_DEVICE,i->vid,i->pid,i->device_id,i->product,
                       has_id?h:NULL,base,&matched)) {
        if(matched&&matched->usb_ipp!=i->ipp_usb)return base;
        return matched;
    }
    // 2. Legacy OPP1 108-byte per-device profile.
    uint8_t p[PROFILE_SIZE];
    portENTER_CRITICAL(&lock);
    memcpy(p,profile,sizeof p);
    portEXIT_CRITICAL(&lock);
    const uint32_t selector=le(p+8);
    if(le(p+4)&&selector&&profile_target(i,base,p)) {
        const printer_driver_t *drv=printer_driver_find(selector==2?"canon-g3010-ivec":"samsung-ml191x-252x");
        if(drv)return drv;
    }
    // 3. Fleet OPD1 driver & matching pack.
    if(opd_match_scope(OPD_SCOPE_FLEET,i->vid,i->pid,i->device_id,i->product,
                       has_id?h:NULL,base,&matched)) {
        if(matched&&matched->usb_ipp!=i->ipp_usb)return base;
        return matched;
    }
    // 4. Built-in firmware match; legacy OPC1 catalog only fills gaps.
    if(base)return base;
    const printer_driver_t *cat=catalog_driver(i);
    return cat;
}
static bool enabled(unsigned bit) {
    return (atomic_load(&mode)&(1|bit))==(1|bit);
}
#include "cloud_identity.h"
static void record_result(const char *id,const char *s,uint32_t received,uint32_t total,bool download) {
    snprintf(result_id,sizeof result_id,"%s",id);
    snprintf(result_state,sizeof result_state,"%s",s);
    last_receipt=(receipt_t){.received=received,.total=total,.download=download};
    memcpy(last_receipt.base.id,result_id,sizeof result_id);
    memcpy(last_receipt.base.state,result_state,sizeof result_state);
    simple_receipt=false;
    if(!save("receipt",&last_receipt,sizeof last_receipt))ESP_LOGW("cloud", "receipt persistence failed");
}
static void result(const char *id,const char *s) {
    record_result(id,s,0,0,false);
}
static atomic_bool last_poll_held;
static esp_http_client_handle_t client_sized_keepalive(const char *url,int buf,int timeout_ms,bool keep_alive) {
    esp_http_client_config_t cfg= {
        .url=url,.timeout_ms=timeout_ms,.buffer_size=buf,.buffer_size_tx=buf,.disable_auto_redirect=true,.keep_alive_enable=keep_alive,.crt_bundle_attach=esp_crt_bundle_attach
    };
    return esp_http_client_init(&cfg);
}
static esp_http_client_handle_t client_sized(const char *url,int buf) {
    return client_sized_keepalive(url,buf,4000,false);
}
static esp_http_client_handle_t client(const char *url) { return client_sized(url,1024); }
// The catalog is a signed `OPC1` blob: version, identity entries and an ECDSA
// P-256 signature. Only a strictly newer, correctly signed blob replaces the
// stored one. A download never blocks printing or scanning.
static bool catalog_load(void) {
    if(!catalog_buf[0])return false;
    nvs_handle_t h;
    if(nvs_open(NS,NVS_READONLY,&h)!=ESP_OK)return false;
    size_t len=PRINTER_CATALOG_MAX_SIZE;
    bool ok=nvs_get_blob(h,"catalog",catalog_buf[0],&len)==ESP_OK;
    nvs_close(h);
    printer_catalog_t cat;
    if(!ok||!printer_catalog_parse(catalog_buf[0],len,&cat))return false;
    catalog_len[0]=(unsigned)len;
    catalog_version=cat.version;
    catalog_active=0;
    return true;
}
static void catalog_fetch(const char *vers,const char *hash,const char *sizes) {
    if(!catalog_buf[0]||!catalog_buf[1])return;
    size_t vl=strlen(vers),hl=strlen(hash),sl=strlen(sizes);
    if(vl<1||vl>10||hl!=64||sl<1||sl>7)return;
    for(size_t i=0;i<vl;i++)if(vers[i]<'0'||vers[i]>'9')return;
    for(size_t i=0;i<sl;i++)if(sizes[i]<'0'||sizes[i]>'9')return;
    unsigned long v=strtoul(vers,NULL,10),n=strtoul(sizes,NULL,10);
    if(v<=catalog_version||n<PRINTER_CATALOG_HEADER+PRINTER_CATALOG_SIGNATURE||n>PRINTER_CATALOG_MAX_SIZE)return;
    uint8_t want[32];
    if(!unhex(hash,want,32))return;
    int slot=1-(int)catalog_active;
    char url[200];
    snprintf(url,sizeof url,HOST "/catalog/v1/printer/%s.bin",hash);
    esp_http_client_handle_t c=client(url);
    if(!c)return;
    bool ok=false;
    esp_http_client_set_method(c,HTTP_METHOD_GET);
    if(esp_http_client_open(c,0)==ESP_OK&&esp_http_client_fetch_headers(c)==(int64_t)n&&
       esp_http_client_get_status_code(c)==200&&!esp_http_client_is_chunked_response(c)) {
        size_t at=0;
        while(at<(size_t)n) {
            int got=esp_http_client_read(c,(char*)catalog_buf[slot]+at,((size_t)n-at)>4096?4096:((size_t)n-at));
            if(got<=0)break;
            at+=(size_t)got;
        }
        ok=at==(size_t)n&&esp_http_client_is_complete_data_received(c);
    }
    esp_http_client_cleanup(c);
    if(!ok)return;
    uint8_t got[32];
    printer_catalog_t cat;
    if(!digest(catalog_buf[slot],n,got)||memcmp(got,want,32)||
       !verify_signature(catalog_buf[slot],n-PRINTER_CATALOG_SIGNATURE,catalog_buf[slot]+n-PRINTER_CATALOG_SIGNATURE)||
       !printer_catalog_parse(catalog_buf[slot],n,&cat)||cat.version!=v)return;
    nvs_handle_t h;
    bool stored=false;
    if(nvs_open(NS,NVS_READWRITE,&h)==ESP_OK) {
        stored=nvs_set_blob(h,"catalog",catalog_buf[slot],n)==ESP_OK&&nvs_commit(h)==ESP_OK;
        nvs_close(h);
    }
    // Only switch the live catalog after it is durably stored, otherwise a
    // reboot would silently fall back to the old version while the device has
    // already reported the new one to the cloud.
    if(!stored)return;
    portENTER_CRITICAL(&lock);
    catalog_len[slot]=(unsigned)n;
    catalog_active=(unsigned)slot;
    catalog_version=v;
    portEXIT_CRITICAL(&lock);
}
static bool opd_load_nvs(opd_scope_t scope) {
    uint8_t **bufs=(scope==OPD_SCOPE_DEVICE)?opd_dev_buf:drvpack_buf;
    const char *key=(scope==OPD_SCOPE_DEVICE)?"opd_dev":"drvpack";
    size_t cap=(scope==OPD_SCOPE_DEVICE)?OPD_MAX_DEV_BLOB_SIZE:OPD_MAX_BLOB_SIZE;
    if(!bufs[0])return false;
    nvs_handle_t h;
    if(nvs_open(NS,NVS_READONLY,&h)!=ESP_OK)return false;
    size_t len=cap;
    bool ok=nvs_get_blob(h,key,bufs[0],&len)==ESP_OK;
    nvs_close(h);
    opd_pack_info_t info;
    if(!ok||len<OPD_HEADER_SIZE+OPD_SIGNATURE_SIZE||len>cap||
       !verify_signature(bufs[0],len-OPD_SIGNATURE_SIZE,bufs[0]+len-OPD_SIGNATURE_SIZE)||
       !opd_pack_validate(bufs[0],len,&info)||
       !opd_set_active_pack(scope,bufs[0],len))return false;
    uint8_t sha[32]={0};
    digest(bufs[0],len,sha);
    if(scope==OPD_SCOPE_DEVICE){opd_dev_active=0;memcpy(opd_dev_sha,sha,32);}
    else{drvpack_active=0;memcpy(drvpack_sha,sha,32);}
    ESP_LOGI("cloud","loaded OPD1 %s pack v%u (%u drivers, %u rules, %u B)",
             key,(unsigned)info.version,(unsigned)info.driver_count,(unsigned)info.rule_count,(unsigned)len);
    return true;
}
static bool apply_opd_blob(opd_scope_t scope,const uint8_t *src,size_t n,bool require_newer,const char **err_out) {
    uint8_t **bufs=(scope==OPD_SCOPE_DEVICE)?opd_dev_buf:drvpack_buf;
    unsigned *active=(scope==OPD_SCOPE_DEVICE)?&opd_dev_active:&drvpack_active;
    uint8_t *sha_dst=(scope==OPD_SCOPE_DEVICE)?opd_dev_sha:drvpack_sha;
    const char *key=(scope==OPD_SCOPE_DEVICE)?"opd_dev":"drvpack";
    size_t cap=(scope==OPD_SCOPE_DEVICE)?OPD_MAX_DEV_BLOB_SIZE:OPD_MAX_BLOB_SIZE;
    if(err_out)*err_out="invalid";
    if(!src||!bufs[0]||!bufs[1]||n<OPD_HEADER_SIZE+OPD_SIGNATURE_SIZE||n>cap)return false;
    if(!verify_signature(src,n-OPD_SIGNATURE_SIZE,src+n-OPD_SIGNATURE_SIZE)) {
        if(err_out)*err_out="bad_signature";
        return false;
    }
    opd_pack_info_t info;
    if(!opd_pack_validate(src,n,&info)) {
        if(err_out)*err_out="invalid_pack";
        return false;
    }
    if(require_newer&&info.version<=opd_active_version(scope)) {
        if(err_out)*err_out="stale_version";
        return false;
    }
    uint8_t sha[32]={0};
    if(!digest(src,n,sha))return false;
    bool got_gate=false;
    for(int tries=0;tries<60;tries++) {
        if(enter_gate()) { got_gate=true; break; }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if(!got_gate) {
        if(err_out)*err_out="busy";
        return false;
    }
    if(is_busy()||airprint_jobs_pending()||atomic_load(&cups_busy)||
       xSemaphoreTake(settings_lock,pdMS_TO_TICKS(500))!=pdTRUE) {
        leave_gate();
        if(err_out)*err_out="busy";
        return false;
    }
    bool ok=false;
    if(!is_busy()&&!airprint_jobs_pending()&&!atomic_load(&cups_busy)) {
        unsigned slot=1u-*active;
        memcpy(bufs[slot],src,n);
        nvs_handle_t h;
        bool stored=false;
        if(nvs_open(NS,NVS_READWRITE,&h)==ESP_OK) {
            stored=nvs_set_blob(h,key,bufs[slot],n)==ESP_OK&&nvs_commit(h)==ESP_OK;
            nvs_close(h);
        }
        if(stored&&opd_set_active_pack(scope,bufs[slot],n)) {
            *active=slot;
            memcpy(sha_dst,sha,32);
            probe_cache.driver=NULL;
            usb_printer_info_t cur;
            if(usb_printer_get_info(&cur))print_job_set_printer(&cur);
            airprint_esp_driver_changed();
            ok=true;
            ESP_LOGI("cloud","applied OPD1 %s pack v%u (%u drivers, %u rules, %u B)",
                     key,(unsigned)info.version,(unsigned)info.driver_count,(unsigned)info.rule_count,(unsigned)n);
        } else if(err_out) {
            *err_out=stored?"activate_failed":"save_failed";
        }
    } else if(err_out) {
        *err_out="busy";
    }
    xSemaphoreGive(settings_lock);
    leave_gate();
    return ok;
}
static void opd_fetch(opd_scope_t scope,const char *task_id,const char *vers,const char *hash,const char *sizes) {
    if(scope==OPD_SCOPE_DEVICE&&!enabled(0))return;
    size_t cap=(scope==OPD_SCOPE_DEVICE)?OPD_MAX_DEV_BLOB_SIZE:OPD_MAX_BLOB_SIZE;
    size_t hl=strlen(hash),sl=strlen(sizes);
    if(hl!=64||sl<1||sl>7) {
        if(task_id)result(task_id,"failed");
        return;
    }
    for(size_t i=0;i<sl;i++)if(sizes[i]<'0'||sizes[i]>'9') {
        if(task_id)result(task_id,"failed");
        return;
    }
    unsigned long n=strtoul(sizes,NULL,10),want_v=0;
    if(vers) {
        size_t vl=strlen(vers);
        if(vl<1||vl>10)return;
        for(size_t i=0;i<vl;i++)if(vers[i]<'0'||vers[i]>'9')return;
        want_v=strtoul(vers,NULL,10);
        if(want_v<=opd_active_version(scope))return;
    }
    uint8_t want[32];
    if(n<OPD_HEADER_SIZE+OPD_SIGNATURE_SIZE||n>cap||!unhex(hash,want,32)) {
        if(task_id)result(task_id,"failed");
        return;
    }
    uint8_t *tmp=heap_caps_malloc(n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!tmp)tmp=malloc(n);
    if(!tmp) {
        if(task_id)result(task_id,"failed");
        return;
    }
    char url[200];
    snprintf(url,sizeof url,HOST "/catalog/v1/drvpack/%s.bin",hash);
    esp_http_client_handle_t c=client(url);
    bool ok=false;
    if(c) {
        esp_http_client_set_method(c,HTTP_METHOD_GET);
        if(esp_http_client_open(c,0)==ESP_OK&&esp_http_client_fetch_headers(c)==(int64_t)n&&
           esp_http_client_get_status_code(c)==200&&!esp_http_client_is_chunked_response(c)) {
            size_t at=0;
            while(at<n) {
                int got=esp_http_client_read(c,(char*)tmp+at,(n-at)>4096?4096:(n-at));
                if(got<=0)break;
                at+=(size_t)got;
            }
            ok=at==n&&esp_http_client_is_complete_data_received(c);
        }
        esp_http_client_cleanup(c);
    }
    const char *err="download";
    if(ok) {
        uint8_t got[32];
        opd_pack_info_t info;
        if(!digest(tmp,n,got)||memcmp(got,want,32)) {
            ok=false;
            err="sha256_mismatch";
        } else if(vers&&(!opd_pack_validate(tmp,n,&info)||info.version!=want_v)) {
            ok=false;
            err="version_mismatch";
        } else {
            ok=apply_opd_blob(scope,tmp,n,vers!=NULL,&err);
        }
    }
    free(tmp);
    if(task_id) {
        if(!ok&&err&&!strcmp(err,"busy"))return; // retry cleanly on next idle poll
        result(task_id,ok?"applied":"failed");
    }
}
static void opd_clear_remote(const char *task_id) {
    if(!enabled(0))return;
    if(!enter_gate())return; // retry cleanly on next idle poll
    if(is_busy()||airprint_jobs_pending()||atomic_load(&cups_busy)||
       xSemaphoreTake(settings_lock,pdMS_TO_TICKS(500))!=pdTRUE) {
        leave_gate();
        return; // retry cleanly on next idle poll
    }
    nvs_handle_t nh;
    if(nvs_open(NS,NVS_READWRITE,&nh)==ESP_OK) {
        nvs_erase_key(nh,"opd_dev");
        nvs_commit(nh);
        nvs_close(nh);
    }
    opd_clear_active_pack(OPD_SCOPE_DEVICE);
    memset(opd_dev_sha,0,sizeof opd_dev_sha);
    probe_cache.driver=NULL;
    usb_printer_info_t cur;
    if(usb_printer_get_info(&cur))print_job_set_printer(&cur);
    airprint_esp_driver_changed();
    ESP_LOGI("cloud","cleared OPD1 device override via cloud command");
    result(task_id,"applied");
    xSemaphoreGive(settings_lock);
    leave_gate();
}
// On-demand diagnostics: the poll already carries the state summary; this
// adds the normal-mode log tail (and the full USB diagnostic ring) when the
// cloud asks. Rate limited, never blocks a job, no retry.
static void diag_upload(const char *id) {
    static int64_t last;
    int64_t now=esp_timer_get_time();
    if(!enabled(0)||is_busy()||now-last<10LL*1000000)return;
    last=now;
    char *log=malloc(2049);
    if(!log)return;
    size_t ln=log_capture_snapshot(log,2049);
    char *esc=malloc(ln*6+1), *diag=usb_diag_json();
    if(!esc||!diag) {
        free(log);
        free(esc);
        free(diag);
        return;
    }
    json_escape(esc,ln*6+1,log);
    free(log);
    usb_printer_info_t i= {
        0
    };
    usb_printer_get_info(&i);
    char m[96]="",d[96]="",c[96]="",hx[65]="";
    uint8_t h[32]= {
        0
    };
    if(identity(&i,m,d,c,h))hex(hx,h,32);
    airprint_activity_t a;
    airprint_get_activity(&a);
    scan_info_t scan;
    scan_service_get_info(&scan);
    size_t cap=4096+strlen(esc)+strlen(diag)+ln;
    char *body=malloc(cap);
    size_t used=0;
    if(body) {
        int n=snprintf(body,cap,"{\"id\":\"%s\",\"version\":\"%s\",\"uptime\":%u,\"heap\":%u,\"rssi\":%d,\"reset\":%d,\"boot\":\"%s\",\"printer\":{\"vid\":%u,\"pid\":%u,\"mfg\":\"%s\",\"mdl\":\"%s\",\"cmd\":\"%s\",\"identity\":\"%s\"},\"print\":\"%s\",\"scan\":\"%s\",\"diagnostics\":%s,\"log\":\"%s\"}",id,esp_app_get_description()->version,(unsigned)(now/1000000),(unsigned)esp_get_free_heap_size(),wifi_rssi(),(int)esp_reset_reason(),boot_id,i.vid,i.pid,m,d,c,hx,state(a.job.state),state(scan.state),diag,esc);
        if(n>0&&(size_t)n<cap)used=(size_t)n;
    }
    free(esc);
    free(diag);
    if(used) {
        esp_http_client_handle_t cli=client(HOST "/api/v1/control/diagnostics");
        if(cli) {
            bool sent=false;
            esp_http_client_set_method(cli,HTTP_METHOD_POST);
            if(signed_json(cli,"diagnostics",body,used)&&
               esp_http_client_open(cli,(int)used)==ESP_OK&&esp_http_client_write(cli,body,(int)used)==(int)used) {
                int64_t len=esp_http_client_fetch_headers(cli);
                int status=len>=0?esp_http_client_get_status_code(cli):0;
                sent=status>=200&&status<300&&esp_http_client_is_complete_data_received(cli);
            }
            if(!sent)ESP_LOGW("cloud","diagnostics upload was not confirmed");
            esp_http_client_cleanup(cli);
        }
    }
    free(body);
}
#if !defined(PRINTSERVER_QEMU_SELFTEST) || defined(PRINTSERVER_QEMU_CLOUD_TEST)
// Registration has no request signature. Only this call carries the legacy
// enrollment credential so an upgrade can retain the old ID and history.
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
static bool register_cloud(unsigned start_mode) {
    char secret[65],auth[80];
    char request[192],id[65]={0};
    int64_t epoch=0;
    uint8_t fingerprint[32],prior[32];
    if(!registration_body(request)||!digest(request,strlen(request),fingerprint)) {
        xSemaphoreTake(settings_lock,portMAX_DELAY);
        if(atomic_load(&mode)==start_mode)cloud_contact(LINK_LOCAL_ERROR);
        xSemaphoreGive(settings_lock);
        return false;
    }
    int request_len=(int)strlen(request);
    bool known=load("sign_bound",prior,sizeof prior)&&!memcmp(fingerprint,prior,sizeof prior);
    if(!known){
        if(!token(secret))return false;
        snprintf(auth,sizeof auth,"Bearer %s",secret);
        erase(secret,sizeof secret);
    }
    esp_http_client_handle_t c=client(HOST "/api/v1/control/register");
    int status=0;
    if(c) {
        esp_http_client_set_method(c,HTTP_METHOD_POST);
        if((known||esp_http_client_set_header(c,"Authorization",auth)==ESP_OK)&&
           esp_http_client_set_header(c,"Content-Type","application/json")==ESP_OK&&
           atomic_load(&mode)==start_mode&&esp_http_client_open(c,request_len)==ESP_OK&&
           atomic_load(&mode)==start_mode&&esp_http_client_write(c,request,request_len)==request_len) {
            int64_t len=esp_http_client_fetch_headers(c);
            if(len>=0)status=esp_http_client_get_status_code(c);
            if(status==200){
                char data[160];
                if(len<1||len>=(int64_t)sizeof data||esp_http_client_is_chunked_response(c)||
                   esp_http_client_read_response(c,data,(int)len)!=len)status=502;
                else{
                    data[len]=0;
                    if(!registration_reply(data,(size_t)len,id,&epoch))status=502;
                }
                if(status==502)ESP_LOGW("cloud","invalid registration reply (size=%d)",(int)len);
            }
        }
        esp_http_client_cleanup(c);
    }
    erase(auth,sizeof auth);
    if(status==409)
        ESP_LOGI("cloud","registration pending: server requires enrollment or key replacement");
    else if(status!=200)
        ESP_LOGW("cloud","registration status=%d",status);
    xSemaphoreTake(settings_lock,portMAX_DELAY);
    bool ok=atomic_load(&mode)==start_mode&&status==200;
    if(atomic_load(&mode)==start_mode) {
        if(status==200||status==202||status==409||status==410) {
            // A registration conflict is an expected authorization state. It
            // is retryable after an administrator issues a new enrollment or
            // replaces the device key, so keep the cloud link in waiting
            // instead of reporting a transport or device fault.
            if(status==409&&known&&has_bearer(&config))clear_sign_bound();
            atomic_store(&registration,status==202||status==409?REG_PENDING:status==410?REG_REVOKED:REG_NONE);
            cloud_contact(status==409?LINK_WAITING:LINK_OK);
        } else cloud_contact(http_link(status));
        if(ok) {
            if(!known&&!save("sign_bound",fingerprint,sizeof fingerprint))
                ESP_LOGW("cloud","could not persist registration marker");
            strcpy(bound_id,id);
            server_offset=epoch-esp_timer_get_time()/1000000;
        }
        if(ok&&start_mode==CLOUD_READY) {
            cloud_config_t next=config;
            // Initial approval enables diagnostics, signed OTA and signed profiles.
            // Never widen a previously saved scope on subsequent polls.
            next.mode=CLOUD_AUTO|7u;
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
#endif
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
    int64_t started, last_log;
    bool consent_held, read_failed;
} transfer_t;
static bool ota_read(void *v,void *b,size_t n,int64_t deadline) {
    transfer_t *t=v;
    if(!exact(t->h,b,n,deadline,0)){
        t->read_failed=true;
        int64_t ms=(esp_timer_get_time()-t->started)/1000;
        ESP_LOGW("cloud","ota read failed after %u bytes in %lld ms",(unsigned)t->received,(long long)ms);
        return false;
    }
    if(!t->received&&(n!=OTA_SIGNED_PREFIX||memcmp((uint8_t *)b+8,t->version,32)))return false;
    t->received+=n;
    // Progress every 512 KB: distinguishes a slow link from repeated reconnects.
    if(t->last_log+512*1024<=(int64_t)t->received) {
        t->last_log=(int64_t)t->received;
        int64_t ms=(esp_timer_get_time()-t->started)/1000;
        ESP_LOGI("cloud","ota %u bytes in %lld ms (%u B/s)",(unsigned)t->received,(long long)ms,(unsigned)(ms>0?(int64_t)t->received*1000/ms:0));
    }
    return psa_hash_update(&t->hash,b,n)==PSA_SUCCESS;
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
    if(!esp_http_client_is_complete_data_received(t->h)||psa_hash_finish(&t->hash,h,32,&n)!=PSA_SUCCESS||n!=32||memcmp(h,t->expected,32))return false;
    // Serialize the final consent check and boot-slot commit with local disable.
    if(xSemaphoreTake(settings_lock,0)!=pdTRUE)return false;
    t->consent_held=true;
    return enabled(0)&&save("pending",&p,sizeof p);
}
static void ota_watchdog(void *arg) {
    (void)arg;
    ESP_LOGW("cloud","ota watchdog: releasing the maintenance gate");
    web_ota_force_release();
}
static void ota(const char *id,const char *hash,unsigned n,const char *ver) {
    if(!enabled(0)||is_busy()||n<OTA_SIGNED_PREFIX+4096||n>OTA_SIGNED_PREFIX+4*1024*1024)return;
    transfer_t t= {
        .hash=PSA_HASH_OPERATION_INIT
    };
    t.started=esp_timer_get_time();
    if(!unhex(hash,t.expected,32)){result(id,"failed");return;}
    memcpy(t.id,id,37);
    snprintf(t.version,sizeof t.version,"%s",ver);
    char url[180];
    snprintf(url,sizeof url,OTA_HOST "/ota/v1/esp32s3-n16r8/%s.espota",hash);
    t.h=client_sized(url,4096);
    if(t.h)esp_http_client_set_timeout_ms(t.h,60000);
    if(!t.h){result(id,"failed");return;}
    esp_timer_handle_t wd=NULL;
    const esp_timer_create_args_t wa= { .callback=ota_watchdog, .name="ota_wd" };
    if(esp_timer_create(&wa,&wd)==ESP_OK)esp_timer_start_once(wd,330LL*1000000);
    const char *err="download";
    if(esp_http_client_open(t.h,0)==ESP_OK&&esp_http_client_fetch_headers(t.h)==n&&!esp_http_client_is_chunked_response(t.h)&&esp_http_client_get_status_code(t.h)==200&&psa_crypto_init()==PSA_SUCCESS&&psa_hash_setup(&t.hash,PSA_ALG_SHA_256)==PSA_SUCCESS)err=web_ota_signed_stream(n,ota_read,ota_finish,&t);
    if(wd) { esp_timer_stop(wd); esp_timer_delete(wd); }
    psa_hash_abort(&t.hash);
    esp_http_client_cleanup(t.h);
    if(!err) {
        ESP_LOGI("cloud","ota downloaded %u bytes in %lld ms",(unsigned)t.received,(long long)((esp_timer_get_time()-t.started)/1000));
        esp_restart();
    }
    else if(strcmp(err,"busy")&&strcmp(err,"not_ready")) {
        ESP_LOGW("cloud","ota failed: %s after %u bytes in %lld ms",err,(unsigned)t.received,(long long)((esp_timer_get_time()-t.started)/1000));
        pending_t empty= {
            0
        };
        save("pending",&empty,sizeof empty);
        record_result(id,"failed",(uint32_t)t.received,n,t.read_failed||!strcmp(err,"download"));
    }
    if(t.consent_held)xSemaphoreGive(settings_lock);
}
static void apply(const char *id,const char *wire) {
    uint8_t p[PROFILE_SIZE];
    if(!enabled(0)||is_busy())return;
    if(!unhex(wire,p,sizeof p)||!verify_profile(p)) {
        result(id,"failed");
        return;
    }
    if(!enter_gate())return;
    if(is_busy()||xSemaphoreTake(settings_lock,0)!=pdTRUE){leave_gate();return;}
    usb_printer_info_t i;
    bool ok=enabled(0)&&usb_printer_get_info(&i)&&profile_target(&i,printer_driver_match_usb(i.vid,i.pid,i.device_id,i.product),p);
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
// Fetch an HP printer firmware (`.dl`) over HTTPS and verify its SHA-256.
// A pinned model (1018/1020) is committed to the printer-firmware store, so the
// next cold-boot upload can send it to the printer; other files stay a probe.
static void dl_fetch(const char *id,const char *sha) {
    uint8_t expected[32];
    if(!enabled(0)||strlen(sha)!=64||!unhex(sha,expected,32)) {
        result(id,"failed");
        return;
    }
    const printer_fw_profile_t *profile=printer_fw_profile_by_sha(expected);
    char url[160];
    snprintf(url,sizeof url,HOST "/firmware/v1/%s.dl",sha);
    esp_http_client_handle_t c=client_sized(url,4096);
    if(!c) {
        result(id,"failed");
        return;
    }
    esp_http_client_set_timeout_ms(c,20000);
    int64_t started=esp_timer_get_time(),deadline=started+300LL*1000000;
    char trace[96];
    int op=esp_http_client_open(c,0);
    snprintf(trace,sizeof trace,"dl: open=%d status=%d",op,esp_http_client_get_status_code(c));
    printer_fw_note_error(trace);
    bool ok=op==ESP_OK;
    int64_t total=ok?esp_http_client_fetch_headers(c):-1;
    snprintf(trace,sizeof trace,"dl: status=%d total=%lld",esp_http_client_get_status_code(c),(long long)total);
    printer_fw_note_error(trace);
    ok=ok&&total>0&&total<=4*1024*1024;
    uint8_t *buf=ok?malloc(4096):NULL;
    ok=ok&&buf;
    uint8_t *payload=ok&&profile?heap_caps_malloc((size_t)total+3,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT):NULL;
    psa_hash_operation_t hash=PSA_HASH_OPERATION_INIT;
    ok=ok&&psa_crypto_init()==PSA_SUCCESS&&psa_hash_setup(&hash,PSA_ALG_SHA_256)==PSA_SUCCESS;
    int64_t got=0;
    while(ok&&esp_timer_get_time()<deadline) {
        int k=esp_http_client_read(c,(char*)buf,4096);
        if(k<0) { snprintf(trace,sizeof trace,"dl: read=%d at %lld/%lld",k,(long long)got,(long long)total); printer_fw_note_error(trace); ok=false; break; }
        if(!k) {
            if(got<total) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
            break;
        }
        if(payload) {
            if(got+k>total) { ok=false; break; }
            memcpy(payload+got,buf,k);
        }
        got+=k;
        if(psa_hash_update(&hash,buf,k)!=PSA_SUCCESS) { ok=false; break; }
    }
    uint8_t digest[32];
    size_t n=0;
    ok=ok&&got==total&&psa_hash_finish(&hash,digest,sizeof digest,&n)==PSA_SUCCESS&&n==32&&!memcmp(digest,expected,32);
    psa_hash_abort(&hash);
    free(buf);
    esp_http_client_cleanup(c);
    bool stored=false;
    printer_fw_note_error("");
    if(!ok) {
        // The open/status/read trace recorded above stays visible for support.
    } else if(profile && payload) {
        stored=printer_fw_store_payload(profile->pid,payload,(size_t)total);
        if(!stored) {
            ok=false;
            printer_fw_note_error("dl: printer firmware store rejected the payload");
        }
    }
    free(payload);
    ESP_LOGI("cloud","dl %s: %lld/%lld bytes in %lld ms: %s%s",sha,(long long)got,(long long)total,
             (long long)((esp_timer_get_time()-started)/1000),ok?"verified":"failed",
             stored?", stored for the printer":profile?", not a pinned printer firmware":"");
    result(id,ok?"downloaded":"failed");
}
static void remote_print(const char *,const char *,const char *,const char *,const char *);
static void remote_p2p(const char *,const char *,const char *);
#include "cloud_scan_cache.inc"
#include "cloud_support.inc"
static void command(char *s) {
    char *ctx=NULL,*type=strtok_r(s," ",&ctx),*id=strtok_r(NULL," ",&ctx),*arg=strtok_r(NULL," ",&ctx);
    if(!type)return;
    if(!strcmp(type,"rprint")) {
        char *bytes=strtok_r(NULL," ",&ctx),*gen=strtok_r(NULL," ",&ctx),*kind=strtok_r(NULL," ",&ctx);
        if(!strtok_r(NULL," ",&ctx)&&!atomic_exchange(&cups_busy,true)) {
            remote_print(id,arg,bytes,gen,kind);
            atomic_store(&cups_busy,false);
        }
        return;
    }
    if(!strcmp(type,"p2p")) {
        char *gen=strtok_r(NULL," ",&ctx);
        if(id&&arg&&gen&&!strtok_r(NULL," ",&ctx)&&!atomic_exchange(&cups_busy,true)) {
            remote_p2p(id,arg,gen);
            atomic_store(&cups_busy,false);
        }
        return;
    }
    if(!strcmp(type,"catalog")) {
        char *size=strtok_r(NULL," ",&ctx);
        if(!id||!arg||!size||strtok_r(NULL," ",&ctx))return;
        catalog_fetch(id,arg,size);
        return;
    }
    if(!strcmp(type,"drvpack")) {
        char *size=strtok_r(NULL," ",&ctx);
        if(!id||!arg||!size||strtok_r(NULL," ",&ctx))return;
        opd_fetch(OPD_SCOPE_FLEET,NULL,id,arg,size);
        return;
    }
    if(!strcmp(type,"diag")) {
        if(!id||!uuid(id)||!strcmp(id,result_id)||strtok_r(NULL," ",&ctx))return;
        diag_upload(id);
        return;
    }
    if(!strcmp(type,"dl")) {
        if(!id||!arg||!uuid(id)||!strcmp(id,result_id)||strtok_r(NULL," ",&ctx))return;
        dl_fetch(id,arg);
        return;
    }
    if(!id||!arg||!uuid(id)||!strcmp(id,result_id))return;
    if(!strcmp(type,"profile")&&!strtok_r(NULL," ",&ctx))apply(id,arg);
    else if(!strcmp(type,"opd")) {
        char *size=strtok_r(NULL," ",&ctx);
        if(!strcmp(arg,"clear")&&!size) {
            opd_clear_remote(id);
        } else {
            if(!size||strtok_r(NULL," ",&ctx))return;
            opd_fetch(OPD_SCOPE_DEVICE,id,NULL,arg,size);
        }
    }
    else if(!strcmp(type,"rprint-mode")&&!strtok_r(NULL," ",&ctx)) {
        if((!strcmp(arg,"on")||!strcmp(arg,"off"))&&enabled(0)) {
            uint8_t allow=!strcmp(arg,"on")?1:0;
            if(save("print_optin",&allow,sizeof allow)) {
                xSemaphoreTake(settings_lock,portMAX_DELAY);
                atomic_store(&remote_enabled,allow!=0);
                if(!allow)invite_reset();
                atomic_store(&sync_print_consent,true);
                xSemaphoreGive(settings_lock);
                result(id,"applied");
            } else {
                result(id,"failed");
            }
        } else {
            result(id,"failed");
        }
    }
    else if(!strcmp(type,"ota")) {
        char *size=strtok_r(NULL," ",&ctx),*ver=strtok_r(NULL," ",&ctx);
        if(!size||!ver||strlen(ver)>=32||strtok_r(NULL," ",&ctx)||strlen(size)>7||strspn(size,"0123456789")!=strlen(size))return;
        ota(id,arg,strtoul(size,NULL,10),ver);
    }
}
static bool is_idle_poll_reply(const char *s) {
    return !strcmp(s,"none") || !strcmp(s,"cups-ready") || !strcmp(s,"cups-ready-ipp") ||
           !strcmp(s,"cups-ready-mismatch") || !strcmp(s,"cups-ready-mismatch-ipp");
}
static void cloud_poll(char *cmd_out,size_t cmd_cap) {
    if(cmd_out&&cmd_cap)cmd_out[0]=0;
    // Keep the last acknowledged state visible until this poll has a result.
    unsigned start_mode=atomic_load(&mode), link=LINK_LOCAL_ERROR;
    if(!(start_mode&1))return;
    if(!bound_id[0])goto contact;
    char *diag=usb_diag_json(), *body=heap_caps_malloc(CAP,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!body)body=malloc(CAP);
    if(!diag||!body) {
        free(diag);
        free(body);
        goto contact;
    }
    usb_printer_info_t i= {
        0
    };
    const uint32_t usb_generation = usb_printer_generation();
    usb_printer_get_info(&i);
    char m[96],d[96],c[96],hx[65],em[256],ed[256],ec[256];
    uint8_t h[32]= {
        0
    };
    if(!identity(&i,m,d,c,h)) {
        goto done;
    }
    hex(hx,h,32);
    json_escape(em,sizeof em,m);
    json_escape(ed,sizeof ed,d);
    json_escape(ec,sizeof ec,c);
    if(!c[0]&&has_command_field(i.device_id))strcpy(c,"?invalid");
    const printer_driver_t *drv = i.vid ? print_job_match_usb(&i) : NULL;
    if(!atomic_load(&usbip_mode))check_driver(drv,h);
    char probe[100]="null";
    if(drv&&probe_cache.driver==drv&&!memcmp(h,probe_cache.identity,32))
        snprintf(probe,sizeof probe,"{\"bytes\":%u,\"hash\":\"%s\"}",probe_cache.bytes,probe_cache.hash);
    char fw[192];
    printer_fw_cloud_json(&i,fw,sizeof fw);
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
        receipt_t receipt={0};
        bool found=load("receipt",&receipt,sizeof receipt);
        if(!found){
            receipt=(receipt_t){0};
            found=load("receipt",&receipt.base,sizeof receipt.base);
        }
        const old_receipt_t *base=&receipt.base;
        if(found&&base->id[36]==0&&uuid(base->id)&&memchr(base->state,0,sizeof base->state)&&
           (!strcmp(base->state,"failed")||!strcmp(base->state,"applied")||!strcmp(base->state,"installed")||!strcmp(base->state,"rolled_back"))) {
            memcpy(result_id,base->id,sizeof result_id);
            memcpy(result_state,base->state,sizeof result_state);
            last_receipt=receipt;
            simple_receipt=false;
        }
    }
    char r[100]="null";
    if(result_id[0])snprintf(r,sizeof r,"{\"id\":\"%s\",\"state\":\"%s\"}",result_id,result_state);
    // Delta poll heartbeat: hash diagnostics + probe + printer identity; when
    // unchanged since the last HTTP 200 poll, strip events[] and probe to cut
    // standby cloud traffic by ~85% while staying validReport()-compatible.
    uint8_t cur_diag_hash[32]={0};
    bool diag_hash_ok=false, use_poll_keep=false;
    {
        psa_hash_operation_t dh=PSA_HASH_OPERATION_INIT;
        size_t dhn=0;
        const char *did=drv?drv->id:"";
        if(psa_hash_setup(&dh,PSA_ALG_SHA_256)==PSA_SUCCESS &&
           psa_hash_update(&dh,(const uint8_t*)boot_id,strlen(boot_id))==PSA_SUCCESS &&
           psa_hash_update(&dh,(const uint8_t*)&usb_generation,sizeof usb_generation)==PSA_SUCCESS &&
           psa_hash_update(&dh,(const uint8_t*)hx,64)==PSA_SUCCESS &&
           psa_hash_update(&dh,(const uint8_t*)did,strlen(did))==PSA_SUCCESS &&
           psa_hash_update(&dh,(const uint8_t*)diag,strlen(diag))==PSA_SUCCESS &&
           psa_hash_update(&dh,(const uint8_t*)probe,strlen(probe))==PSA_SUCCESS &&
           psa_hash_finish(&dh,cur_diag_hash,sizeof cur_diag_hash,&dhn)==PSA_SUCCESS && dhn==32) {
            diag_hash_ok=true;
            if(has_acked_diag_hash && !memcmp(cur_diag_hash,acked_diag_hash,32)) {
                char *ev=strstr(diag,"\"events\":[");
                if(ev) {
                    strcpy(ev,"\"events\":[]}");
                    strcpy(probe,"null");
                    use_poll_keep=true;
                }
            }
        }
        psa_hash_abort(&dh);
    }
    int n=snprintf(body,CAP,"{\"cupsFallback\":%s,\"version\":\"%s\",\"uptime\":%u,\"heap\":%u,\"rssi\":%d,\"otaValid\":%s,\"allowOta\":%s,\"allowProfile\":%s,\"printer\":{\"vid\":%u,\"pid\":%u,\"mfg\":\"%s\",\"mdl\":\"%s\",\"cmd\":\"%s\",\"driver\":\"%s\",\"identity\":\"%s\"}%s,\"print\":\"%s\",\"scan\":\"%s\",\"diagnostics\":%s,\"result\":%s,\"scanner\":%s,\"boot\":\"%s\",\"usbGeneration\":%u,\"catalog\":%u,\"probe\":%s}",atomic_load(&usbip_mode)?"false":"true",esp_app_get_description()->version,(unsigned)(esp_timer_get_time()/1000000),(unsigned)esp_get_free_heap_size(),wifi_rssi(),valid?"true":"false",enabled(0)?"true":"false",enabled(0)?"true":"false",i.vid,i.pid,em,ed,ec,drv?drv->id:"",hx,fw,state(a.job.state),state(scan.state),diag,r,print_job_usb_scan_model()?"true":"false",boot_id,(unsigned)usb_generation,(unsigned)catalog_version,probe);
    // The signed result remains compatible with older servers. If the
    // optional detail is rejected, the next poll carries the basic receipt.
    bool detail=!simple_receipt&&result_id[0]&&!strcmp(result_state,"failed")&&
        last_receipt.total>0&&last_receipt.total<=OTA_SIGNED_PREFIX+4*1024*1024&&
        last_receipt.received<=last_receipt.total;
    if(detail&&n>0&&n<CAP) {
        int extra=snprintf(body+n-1,CAP-n+1,",\"otaFailure\":{\"reason\":\"%s\",\"received\":%u,\"total\":%u}}",
                           last_receipt.download?"download":"install",(unsigned)last_receipt.received,(unsigned)last_receipt.total);
        n=extra>0?n-1+extra:CAP;
    }
    const char *route=printer_fw_ready_for_jobs()?rp_route(drv,i.vid,i.pid,i.ipp_usb):NULL;
    bool want_scan=route&&invite_allowed();
    if(n>0&&n<CAP&&want_scan) {
        int extra=snprintf(body+n-1,CAP-n+1,",\"remotePrint\":\"%s\"}",route);
        n=extra>0?n-1+extra:CAP;
    }
    free(diag);
    diag=NULL;
    if(n<=0||n>=CAP||!enabled(0)||usb_generation!=usb_printer_generation())goto done;
    HEAP_DIAG_NOTE("poll before client");
    unsigned poll_now=(unsigned)(esp_timer_get_time()/1000000);
    bool cups_live=atomic_load(&cups_ready_until)>poll_now||atomic_load(&system_until)>poll_now;
    bool want_long_poll=start_mode!=CLOUD_READY&&bound_id[0]&&time(NULL)>1735689600&&!cups_live;
    esp_http_client_handle_t cli=client_sized_keepalive(HOST "/api/v1/control/poll",1024,want_long_poll?30000:4000,false);
    if(cli) {
        char response[400], urf_caps[96]="", scan_header[20];
        char *scan_part=NULL;
        if(want_scan) {
            xSemaphoreTake(settings_lock,portMAX_DELAY);
            snprintf(scan_header,sizeof scan_header,"v1,%u",scan_known(usb_generation));
            xSemaphoreGive(settings_lock);
        }
        bool ok=false;
        int64_t poll_started=esp_timer_get_time();
        link=LINK_UNREACHABLE;
        esp_http_client_set_method(cli,HTTP_METHOD_POST);
        bool local_remote=route&&!strcmp(route,"mono");
        bool cups_remote=route&&!strcmp(route,"cups");
        if(local_remote)rp_urf_caps_ex(drv,i.device_id,urf_caps,sizeof urf_caps);
        char opd_hdr[48];
        snprintf(opd_hdr,sizeof opd_hdr,"opd1-v1,%u,%u",(unsigned)opd_active_version(OPD_SCOPE_FLEET),(unsigned)opd_active_version(OPD_SCOPE_DEVICE));
        bool hdr_ok=signed_json(cli,"poll",body,n)&&
           esp_http_client_set_header(cli,"X-OnePrint-System-Print","v1")==ESP_OK&&
           esp_http_client_set_header(cli,"X-OnePrint-CUPS-Capability","mismatch-v1")==ESP_OK&&
           esp_http_client_set_header(cli,"X-OnePrint-DrvPack",opd_hdr)==ESP_OK&&
           esp_http_client_set_header(cli,"X-OnePrint-Remote-Control","v1")==ESP_OK&&
           (!want_scan||esp_http_client_set_header(cli,"X-OnePrint-Scan-Cache",scan_header)==ESP_OK)&&
           (!want_long_poll||esp_http_client_set_header(cli,"X-OnePrint-Long-Poll","v1")==ESP_OK)&&
           (!use_poll_keep||esp_http_client_set_header(cli,"X-OnePrint-Poll-Keep","v1")==ESP_OK)&&
           (!local_remote||esp_http_client_set_header(cli,"X-OnePrint-Remote-Format",rp_has_600(drv)?"mono600-v1":"mono300z-v1")==ESP_OK)&&
           (!local_remote||esp_http_client_set_header(cli,"X-OnePrint-Remote-Raster","urf-pwg-32k-v2")==ESP_OK)&&
           (!local_remote||esp_http_client_set_header(cli,"X-OnePrint-Remote-Pdf","native-v1")==ESP_OK)&&
           (!local_remote||esp_http_client_set_header(cli,"X-OnePrint-Remote-P2P","webrtc-v1")==ESP_OK)&&
           (!local_remote||!urf_caps[0]||esp_http_client_set_header(cli,"X-OnePrint-Remote-URF",urf_caps)==ESP_OK)&&
           (!local_remote||!rp_color_supported(drv)||esp_http_client_set_header(cli,"X-OnePrint-Remote-Color","srgb24-v1")==ESP_OK)&&
           (!cups_remote||esp_http_client_set_header(cli,"X-OnePrint-Remote-Cups","sha256-32k-v1")==ESP_OK);
        if(hdr_ok&&esp_http_client_open(cli,n)==ESP_OK&&enabled(0)&&esp_http_client_write(cli,body,n)==n) {
            int64_t len=esp_http_client_fetch_headers(cli);
            int status=len>=0?esp_http_client_get_status_code(cli):0;
            if(status==400&&detail)simple_receipt=true;
            if(status!=200)link=http_link(status);
            // Reuse the transmitted report buffer. Only an idle response may
            // have a QR trailer. Never forward the trailer to command().
            if(len>0&&len<(want_scan?SUPPORT_CAP:400)&&!esp_http_client_is_chunked_response(cli)&&status==200&&
               exact(cli,body,len,esp_timer_get_time()+5000000,0)&&esp_http_client_is_complete_data_received(cli)&&!memchr(body,0,len)) {
                body[len]=0;
                scan_part=strchr(body,'\n');
                if(scan_part)*scan_part++=0;
                if(strlen(body)<sizeof response&&(!scan_part||(want_scan&&is_idle_poll_reply(body)))) {
                    strcpy(response,body);
                    ok=true;
                    bool refresh=scan_part&&strchr(scan_part,'\n');
                    atomic_store(&last_poll_held,want_long_poll&&(refresh||!is_idle_poll_reply(response)||(esp_timer_get_time()-poll_started)>=1500000));
                }
            }
        }
        if(!ok)atomic_store(&last_poll_held,false);
        HEAP_DIAG_NOTE("poll after exchange");
        if(!ok)ESP_LOGW("cloud","poll link=%u status_errno=%d",(unsigned)link,esp_http_client_get_errno(cli));
        esp_http_client_cleanup(cli);
        HEAP_DIAG_NOTE("poll after cleanup");
        xSemaphoreTake(settings_lock,portMAX_DELAY);
        ok=ok&&atomic_load(&mode)==start_mode;
        if(ok) {
            if(diag_hash_ok) {
                memcpy(acked_diag_hash,cur_diag_hash,32);
                has_acked_diag_hash=true;
            }
            cloud_contact(LINK_OK);
            atomic_store(&online,true);
            if(want_scan&&invite_allowed()&&!atomic_load(&sync_print_consent)&&usb_generation==usb_printer_generation()&&
               scan_update(scan_part,usb_generation,ed))invite_ready(usb_generation);
            else scan_forget();
            if(!atomic_load(&cups_busy)) {
                unsigned now=(unsigned)(esp_timer_get_time()/1000000);
                bool system=!strcmp(response,drv?"cups-ready-mismatch-ipp":"cups-ready-ipp");
                if((system||!strcmp(response,drv?"cups-ready-mismatch":"cups-ready")) &&
                   !atomic_load(&usbip_mode)&&i.raw_stream&&!i.ipp_usb&&usb_generation==usb_printer_generation()) {
                    if(cups_ready_until<=now||cups_generation!=usb_generation||cups_local_driver!=drv||memcmp(cups_identity,h,sizeof h)) {
                        uint8_t nonce[16];
                        esp_fill_random(nonce,sizeof nonce);
                        cups_grant.until=0;
                        hex(cups_ticket,nonce,sizeof nonce);
                        memcpy(cups_identity,h,sizeof h);
                    }
                    cups_grant.supported=system;
                    if(!system)cups_grant.until=0;
                    system_until=(unsigned)cups_grant.until;
                    cups_generation=usb_generation;
                    cups_local_driver=drv;
                    cups_ready_until=now+65;
                    cups_mismatch_until=drv?now+65:0;
                } else cups_ready_until=0;
            }
        }
        xSemaphoreGive(settings_lock);
        if(want_scan)erase(body,CAP);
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
            }
            free(diag);
            diag=NULL;
            free(body);
            body=NULL;
            if(!atomic_load(&cups_busy)&&cmd_out&&cmd_cap)snprintf(cmd_out,cmd_cap,"%s",response);
        }
    }
done:
    free(diag);
    free(body);
contact:
    if(link!=LINK_OK) {
        has_acked_diag_hash=false;
        xSemaphoreTake(settings_lock,portMAX_DELAY);
        if(atomic_load(&mode)==start_mode) {
            atomic_store(&online,false);
            invite_reset();
            atomic_store(&cups_ready_until,0);
            cloud_contact(link);
        }
        xSemaphoreGive(settings_lock);
    }
}
#if !defined(PRINTSERVER_QEMU_SELFTEST) || defined(PRINTSERVER_QEMU_CLOUD_TEST)
static void poll_if_enabled(void) {
    if(xSemaphoreTake(settings_lock,0)!=pdTRUE)return;
    unsigned m=atomic_load(&mode);
    // First enrollment only exchanges the device identity and public key.
    // It must work even if a local listener never came up. Never dispatch
    // work while the service/maintenance gate is busy.
    bool run=m&&!atomic_load(&cups_busy)&&!web_ota_busy()&&!management_restarting()&&
             (m==CLOUD_READY||!is_busy());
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
        if((m!=CLOUD_READY&&atomic_load(&online)&&bound_id[0])||register_cloud(m)) {
            if(!is_busy()&&!web_ota_busy()&&!management_restarting()) {
                atomic_store(&sync_print_consent,false);
                char cmd[400]="";
                cloud_poll(cmd,sizeof cmd);
                // Execute commands after cloud_poll() returns so its ~3 KB stack
                // frame is reclaimed before TLS/driver/flash command handlers run.
                if(cmd[0]&&!atomic_load(&cups_busy))command(cmd);
            }
        }
        xSemaphoreTake(settings_lock,portMAX_DELAY);
        polling=false;
        xSemaphoreGive(settings_lock);
    }
}
#endif
static void worker(void *arg) {
    (void)arg;
    unsigned wait_s=30;
#if !defined(PRINTSERVER_QEMU_SELFTEST)
    static const char *const clocks[]={"ntp.aliyun.com","ntp.tencent.com","pool.ntp.org"};
    unsigned next_clock=0;
    int64_t clock_retry=esp_timer_get_time()+15000000;
#endif
    HEAP_DIAG_STACK("cloud worker",&wait_s);
    for(;;) {
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
        if(!atomic_load(&mode))atomic_store(&online,false);
        else poll_if_enabled();
        unsigned delay_ms=4000;  // Keep the server's real poll rate limit.
#else
        if(!atomic_load(&mode)||!wifi_connected()){
            xSemaphoreTake(settings_lock,portMAX_DELAY);
            atomic_store(&online,false);
            invite_reset();
            xSemaphoreGive(settings_lock);
            wait_s=30;
        }
#ifndef PRINTSERVER_QEMU_SELFTEST
        else if(time(NULL)<=1735689600) {
            // Use the single configured SNTP slot in rotation until first sync.
            // Never bypass the clock or HTTPS checks to get online.
            if(esp_timer_get_time()>=clock_retry) {
                esp_sntp_setservername(0,clocks[next_clock]);
                next_clock=(next_clock+1)%(sizeof clocks/sizeof clocks[0]);
                esp_sntp_restart();
                clock_retry=esp_timer_get_time()+20000000;
            }
            wait_s=4;
        } else {
            poll_if_enabled();
            // mbedTLS + flash writes run inside this poll. Warn while a quarter of
            // the stack is still free, so growth shows up before it bites.
            UBaseType_t hw=uxTaskGetStackHighWaterMark(NULL);
            if(hw<CLOUD_WORKER_STACK/4)ESP_LOGW("cloud","stack low: %u B left of %d",(unsigned)hw,CLOUD_WORKER_STACK);
            unsigned link=cloud_link;
            if(link==LINK_WAITING)wait_s=4;
            else if(link==LINK_OK)wait_s=atomic_load(&last_poll_held)?3:30;
            else if(link==LINK_UNREACHABLE||link==LINK_REJECTED)
                wait_s=wait_s<30?30:wait_s<150?wait_s*2:300;
            else wait_s=30;
        }
#else
        // Tests exercise local consent only; never contact the production service.
        (void)cloud_poll;
#endif
        // Jitter avoids all devices retrying in lockstep after an outage.
        unsigned delay_ms=(wait_s+(esp_random()%5u))*1000u;
#endif
        const int64_t start_wait=esp_timer_get_time();
        int64_t until=start_wait+(int64_t)delay_ms*1000;
        while(esp_timer_get_time()<until) {
            // Sync opt-in promptly while respecting the server's 3s poll floor.
            if(atomic_load(&sync_print_consent)&&atomic_load(&mode)&&wifi_connected()&&time(NULL)>1735689600&&
               esp_timer_get_time()-start_wait>=4000000&&!is_busy()&&!atomic_load(&cups_busy)) {
                // Consume a single wake-up, retaining normal backoff if registration fails.
                if(!atomic_load(&online))atomic_store(&sync_print_consent,false);
                break;
            }
#ifndef PRINTSERVER_QEMU_SELFTEST
            static bool announced;
            bool active=cloud_system_active();
            if(active!=announced&&!atomic_load(&cups_busy)&&!airprint_jobs_pending()){
                announced=active;
                airprint_esp_driver_changed();
            }
#endif
            support_step();
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
}
void cloud_set_usbip(bool on) {
    atomic_store(&usbip_mode,on);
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
    if(!factory_identity())ESP_LOGE("cloud","factory identity unavailable");
    for(int k=0;k<2;k++)if(!catalog_buf[k]) {
        catalog_buf[k]=heap_caps_malloc(PRINTER_CATALOG_MAX_SIZE,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!catalog_buf[k])catalog_buf[k]=malloc(PRINTER_CATALOG_MAX_SIZE);
    }
    for(int k=0;k<2;k++) {
        if(!drvpack_buf[k]) {
            drvpack_buf[k]=heap_caps_malloc(OPD_MAX_BLOB_SIZE,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
            if(!drvpack_buf[k])drvpack_buf[k]=malloc(OPD_MAX_BLOB_SIZE);
        }
        if(!opd_dev_buf[k]) {
            opd_dev_buf[k]=heap_caps_malloc(OPD_MAX_DEV_BLOB_SIZE,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
            if(!opd_dev_buf[k])opd_dev_buf[k]=malloc(OPD_MAX_DEV_BLOB_SIZE);
        }
    }
    catalog_load();
    bool loaded_opd=opd_load_nvs(OPD_SCOPE_FLEET);
    loaded_opd=opd_load_nvs(OPD_SCOPE_DEVICE)||loaded_opd;
    atomic_store(&mode,config.mode);
    uint8_t allow=0;
    bool has_optin=load("print_optin",&allow,sizeof allow);
    atomic_store(&remote_enabled,has_optin?(allow==1):((config.mode&1u)!=0));
    uint8_t p[PROFILE_SIZE];
    bool loaded_profile=load("profile",p,sizeof p)&&verify_profile(p);
    if(loaded_profile) {
        portENTER_CRITICAL(&lock);
        memcpy(profile,p,sizeof p);
        portEXIT_CRITICAL(&lock);
    }
    if(loaded_profile||loaded_opd) {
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
    xSemaphoreTake(settings_lock,portMAX_DELAY);
    atomic_store(&started,true);
    if(config.mode&&xTaskCreateWithCaps(worker,"cloud",CLOUD_WORKER_STACK,NULL,2,&worker_handle,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS)
        ESP_LOGW("cloud","worker task creation failed, retry after startup");
    xSemaphoreGive(settings_lock);
}
// Called after the network initialization stack has been released. No
// allocation on the normal path. A failed allocation can also be retried
// explicitly from the authenticated settings handler.
void cloud_retry_start(void) {
    if(!atomic_load(&started)||!settings_lock||xSemaphoreTake(settings_lock,0)!=pdTRUE)return;
    if(atomic_load(&mode)&&!worker_handle&&
       xTaskCreateWithCaps(worker,"cloud",CLOUD_WORKER_STACK,NULL,2,&worker_handle,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS)
        ESP_LOGW("cloud","worker allocation retry failed");
    xSemaphoreGive(settings_lock);
}
static void reply(airprint_http_t *h,const char *status,const char *s) {
    airprint_http_send_ex(h,status,"application/json","Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n",s,strlen(s));
}
static const char *remote_state(void) {
    if(!atomic_load(&remote_enabled))return "off";
    if(atomic_load(&usbip_mode)||printer_target_is_net())return "target";
    usb_printer_info_t i;
    if(!usb_printer_get_info(&i)||!i.vid)return "no_printer";
    if(!printer_fw_ready_for_jobs())return "waiting_fw";
    const printer_driver_t *drv=print_job_match_usb(&i);
    const char *route=rp_route(drv,i.vid,i.pid,i.ipp_usb);
    if(!route)return "unsupported";
    if(atomic_load(&sync_print_consent))return "syncing";
    return (!strcmp(route,"mono")&&rp_color_supported(drv))?"color":route;
}
static bool cloud_settings(airprint_http_t *h,const char *method,const char *csrf) {
    if(!strcmp(method,"GET")) {
        char s[512], ref[65]="";
        unsigned m=atomic_load(&mode), r=atomic_load(&registration);
        if(m)registration_id(ref);
        const char *link=!m?"off":cloud_link==LINK_OK?"ok":cloud_link==LINK_UNREACHABLE?"unreachable":
            cloud_link==LINK_REJECTED?"rejected":cloud_link==LINK_LOCAL_ERROR?"local_error":"waiting";
#if !defined(PRINTSERVER_QEMU_SELFTEST)
        if(m&&!worker_handle)link="worker_error";
        else if(m&&!wifi_connected())link="wifi_offline";
        else if(m&&time(NULL)<=1735689600)link="waiting_time";
        else if(m&&!atomic_load(&online)&&is_busy()&&cloud_link<=LINK_OK)link="waiting_idle";
#endif
        const long long age=m&&cloud_last_success_us?(esp_timer_get_time()-cloud_last_success_us)/1000000:-1;
        snprintf(s,sizeof s,"{\"enabled\":%s,\"flags\":%u,\"online\":%s,\"autoRegistration\":true,\"autoManaged\":%s,\"registration\":\"%s\",\"deviceRef\":\"%s\",\"cloudLink\":\"%s\",\"lastCloudSuccessAgo\":%lld,\"remotePrint\":%s,\"remoteState\":\"%s\"}",
                 m?"true":"false",m&7,(m&1)&&atomic_load(&online)?"true":"false",m&CLOUD_AUTO?"true":"false",
                 !m?"off":r==REG_REVOKED?"revoked":r==REG_PENDING?"pending":(m&1)?"approved":"waiting",ref,link,age,atomic_load(&remote_enabled)?"true":"false",remote_state());
        reply(h,"200 OK",s);
        return true;
    }
    if(strcmp(method,"POST")||strcmp(airprint_http_content_type(h),"application/x-espprint-settings")) {
        airprint_http_close_after_response(h);
        reply(h,"400 Bad Request","{}");
        return true;
    }
    int64_t n=airprint_http_body_length(h);
    char small[224];
    char *b=n>0&&n<sizeof small?small:n>0&&n<=2200?heap_caps_malloc(n+1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT):NULL;
    if(!b||airprint_http_read_body(h,b,n)!=n) {
        if(b&&b!=small)free(b);
        airprint_http_close_after_response(h);
        reply(h,"400 Bad Request","{}");
        return true;
    }
    b[n]=0;
    size_t l=strlen(csrf);
    if((size_t)n<=l||strncmp(b,csrf,l)||b[l]!='\n'||strlen(b)!=n) {
        if(b!=small)free(b);
        reply(h,"403 Forbidden","{}");
        return true;
    }
    char *v=b+l+1;
    if(!strncmp(v,"support:",8)) {
        support_local(h,v+8);
        if(b!=small){erase(b,n);free(b);}
        return true;
    }
    if(b!=small){free(b);reply(h,"400 Bad Request","{}");return true;}
    if(!strcmp(v,"reconnect")) {
        if(!atomic_load(&mode)||(LAN_TOKEN[0]&&!airprint_token_matches(LAN_TOKEN,airprint_http_auth_token(h)))) {
            reply(h,"403 Forbidden","{}");return true;
        }
        if(!worker_handle&&xTaskCreateWithCaps(worker,"cloud",CLOUD_WORKER_STACK,NULL,2,&worker_handle,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
            reply(h,"503 Service Unavailable","{}");return true;
        }
        atomic_store(&sync_print_consent,true);
        reply(h,"200 OK","{}");return true;
    }
    if(!strcmp(v,"print-on")||!strcmp(v,"print-off")) {
        uint8_t allow=!strcmp(v,"print-on");
        if(LAN_TOKEN[0]&&!airprint_token_matches(LAN_TOKEN,airprint_http_auth_token(h))) {
            reply(h,"403 Forbidden","{}"); return true;
        }
        if(allow&&!atomic_load(&mode)){reply(h,"409 Conflict","{}");return true;}
        if(!save("print_optin",&allow,sizeof allow)){reply(h,"500 Internal Server Error","{}");return true;}
        if(atomic_exchange(&remote_enabled,allow!=0)!=(allow!=0))atomic_store(&sync_print_consent,true);
        if(!allow)invite_reset();
        reply(h,"200 OK",allow?"{\"remotePrint\":true}":"{\"remotePrint\":false}");
        return true;
    }
    if(!strcmp(v,"off")||!strcmp(v,"on")) {
        bool off=!strcmp(v,"off");
        if(!off&&LAN_TOKEN[0]&&!airprint_token_matches(LAN_TOKEN,airprint_http_auth_token(h))) {
            reply(h,"403 Forbidden","{}");
            return true;
        }
        if(!off&&!worker_handle&&xTaskCreateWithCaps(worker,"cloud",CLOUD_WORKER_STACK,NULL,2,&worker_handle,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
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
            invite_reset();
            support_clear();
            grant_until=0;
            atomic_store(&remote_enabled,false);
            atomic_store(&sync_print_consent,false);
            atomic_store(&mode,0); // Fail closed even if persistence fails.
            atomic_store(&registration,REG_NONE);
            cloud_reset_contact();
            atomic_store(&cups_ready_until,0);
            atomic_store(&online,false);
        }
        uint8_t denied=0;
        bool ok=(!off||save("print_optin",&denied,sizeof denied))&&save("config",&next,sizeof next);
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
    if(!strcmp(v,"ota-on")||!strcmp(v,"ota-off")) {
        unsigned m=atomic_load(&mode);
        if(!(m&1u)||(LAN_TOKEN[0]&&!airprint_token_matches(LAN_TOKEN,airprint_http_auth_token(h)))) {
            reply(h,"403 Forbidden","{}");return true;
        }
        // Cached clients may still submit the retired toggle.
        if(!strcmp(v,"ota-off"))reply(h,"409 Conflict","{}");
        else reply(h,"200 OK","{}");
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
        next.mode=managed_mode(CLOUD_AUTO|(p[0]-'0'));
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
    if(!worker_handle&&xTaskCreateWithCaps(worker,"cloud",CLOUD_WORKER_STACK,NULL,2,&worker_handle,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
        reply(h,"503 Service Unavailable","{}");
        return true;
    }
    if(rotate) {
        // Migrate any legacy bearer-owned signing record to the hardware MAC
        // owner before replacing config.bearer, preserving the private key.
        psa_key_id_t migrated=0;
        if(open_signer(&migrated,false))psa_destroy_key(migrated);
    }
    cloud_config_t next=config;
    next.mode=managed_mode(f);
    if(rotate) {
        uint8_t denied=0;
        invite_reset();
        atomic_store(&remote_enabled,false);
        if(!save("print_optin",&denied,sizeof denied)){
            erase(&next,sizeof next);
            reply(h,"500 Internal Server Error","{}");return true;
        }
    }
    if(rotate||!has_bearer(&next))esp_fill_random(next.bearer,sizeof next.bearer);
    char t[65],enroll[65],s[144];
    uint8_t hash[32];
    hex(t,next.bearer,sizeof next.bearer);
    bool ok=has_bearer(&next)&&digest(t,64,hash)&&save("config",&next,sizeof next);
    erase(t,sizeof t);
    if(ok) {
        config=next;
        if(rotate){clear_sign_bound();bound_id[0]=0;server_offset=0;}
    }
    unsigned saved_mode=next.mode;
    erase(&next,sizeof next);
    if(!ok) {
        reply(h,"500 Internal Server Error","{}");
        return true;
    }
    hex(enroll,hash,32);
    atomic_store(&online,false);
    atomic_store(&cups_ready_until,0);
    atomic_store(&registration,REG_NONE);
    cloud_reset_contact();
    atomic_store(&mode,saved_mode);
    snprintf(s,sizeof s,"{\"enabled\":true,\"flags\":%u,\"enrollment\":\"%s\"}",saved_mode&7u,enroll);
    reply(h,"200 OK",s);
    return true;
}
bool cloud_http(airprint_http_t *h,const char *method,const char *path,const char *csrf)
{
    size_t plen=strcspn(path,"?#");
    if(plen!=19||memcmp(path,"/api/settings/cloud",19))return false;
    if(!atomic_load(&started)||!settings_lock||xSemaphoreTake(settings_lock,pdMS_TO_TICKS(50))!=pdTRUE) {
        airprint_http_close_after_response(h);
        reply(h,"503 Service Unavailable","{}");
        return true;
    }
    bool ret=cloud_settings(h,method,csrf);
    xSemaphoreGive(settings_lock);
    return ret;
}
static void reply_driver_pack_status(airprint_http_t *h) {
    if(!settings_lock||xSemaphoreTake(settings_lock,pdMS_TO_TICKS(500))!=pdTRUE) {
        reply(h,"503 Service Unavailable","{\"error\":\"busy\"}");
        return;
    }
    opd_pack_info_t fi={0}, di={0};
    bool has_f=opd_get_active_info(OPD_SCOPE_FLEET,&fi);
    bool has_d=opd_get_active_info(OPD_SCOPE_DEVICE,&di);
    char fsha[65]="", dsha[65]="";
    if(has_f)hex(fsha,drvpack_sha,32);
    if(has_d)hex(dsha,opd_dev_sha,32);
    const printer_driver_t *drv=print_job_usb_driver();
    char s[512];
    snprintf(s,sizeof s,
             "{\"format\":\"opd1-v1\","
             "\"fleet\":{\"active\":%s,\"version\":%u,\"drivers\":%u,\"rules\":%u,\"sha256\":\"%s\"},"
             "\"device\":{\"active\":%s,\"version\":%u,\"drivers\":%u,\"rules\":%u,\"sha256\":\"%s\"},"
             "\"activeDriver\":\"%s\",\"packDriver\":%s}",
             has_f?"true":"false",(unsigned)fi.version,(unsigned)fi.driver_count,(unsigned)fi.rule_count,fsha,
             has_d?"true":"false",(unsigned)di.version,(unsigned)di.driver_count,(unsigned)di.rule_count,dsha,
             drv?drv->id:"",opd_is_pack_driver(drv)?"true":"false");
    xSemaphoreGive(settings_lock);
    reply(h,"200 OK",s);
}
bool cloud_driver_pack_http(airprint_http_t *h,const char *method,const char *path) {
    size_t plen=strcspn(path,"?#");
    if(plen!=25||memcmp(path,"/api/settings/driver-pack",25))return false;
    if(!atomic_load(&started)||!settings_lock) {
        airprint_http_close_after_response(h);
        reply(h,"503 Service Unavailable","{\"error\":\"not_ready\"}");
        return true;
    }
    const char *q=strchr(path,'?');
    opd_scope_t scope=(q&&strstr(q,"scope=fleet"))?OPD_SCOPE_FLEET:OPD_SCOPE_DEVICE;
    if(!strcmp(method,"GET")) {
        reply_driver_pack_status(h);
        return true;
    }
    if(LAN_TOKEN[0]&&!airprint_token_matches(LAN_TOKEN,airprint_http_auth_token(h))) {
        airprint_http_close_after_response(h);
        reply(h,"403 Forbidden","{\"error\":\"forbidden\"}");
        return true;
    }
    if(!strcmp(method,"POST")) {
        size_t cap=(scope==OPD_SCOPE_DEVICE)?OPD_MAX_DEV_BLOB_SIZE:OPD_MAX_BLOB_SIZE;
        int64_t len=airprint_http_body_length(h);
        if(strcmp(airprint_http_content_type(h),"application/octet-stream")||
           len<(int64_t)(OPD_HEADER_SIZE+OPD_SIGNATURE_SIZE)||len>(int64_t)cap) {
            airprint_http_close_after_response(h);
            reply(h,"400 Bad Request","{\"error\":\"invalid_pack_size\"}");
            return true;
        }
        uint8_t *buf=heap_caps_malloc((size_t)len,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!buf)buf=malloc((size_t)len);
        if(!buf) {
            airprint_http_close_after_response(h);
            reply(h,"503 Service Unavailable","{\"error\":\"oom\"}");
            return true;
        }
        if(airprint_http_read_body(h,(char*)buf,(size_t)len)!=len) {
            free(buf);
            airprint_http_close_after_response(h);
            reply(h,"400 Bad Request","{\"error\":\"incomplete_body\"}");
            return true;
        }
        const char *err="invalid";
        bool ok=apply_opd_blob(scope,buf,(size_t)len,false,&err);
        free(buf);
        if(!ok) {
            char ebuf[96];
            snprintf(ebuf,sizeof ebuf,"{\"error\":\"%s\"}",err);
            const char *st=!strcmp(err,"busy")?"409 Conflict":!strcmp(err,"bad_signature")?"403 Forbidden":"400 Bad Request";
            reply(h,st,ebuf);
            return true;
        }
        reply_driver_pack_status(h);
        return true;
    }
    if(!strcmp(method,"DELETE")) {
        const char *key=(scope==OPD_SCOPE_DEVICE)?"opd_dev":"drvpack";
        if(!enter_gate()) {
            reply(h,"409 Conflict","{\"error\":\"busy\"}");
            return true;
        }
        if(is_busy()||airprint_jobs_pending()||atomic_load(&cups_busy)||
           xSemaphoreTake(settings_lock,pdMS_TO_TICKS(500))!=pdTRUE) {
            leave_gate();
            reply(h,"409 Conflict","{\"error\":\"busy\"}");
            return true;
        }
        nvs_handle_t nh;
        if(nvs_open(NS,NVS_READWRITE,&nh)==ESP_OK) {
            nvs_erase_key(nh,key);
            nvs_commit(nh);
            nvs_close(nh);
        }
        opd_clear_active_pack(scope);
        if(scope==OPD_SCOPE_DEVICE)memset(opd_dev_sha,0,sizeof opd_dev_sha);
        else memset(drvpack_sha,0,sizeof drvpack_sha);
        probe_cache.driver=NULL;
        usb_printer_info_t cur;
        if(usb_printer_get_info(&cur))print_job_set_printer(&cur);
        airprint_esp_driver_changed();
        xSemaphoreGive(settings_lock);
        leave_gate();
        reply_driver_pack_status(h);
        return true;
    }
    airprint_http_send_ex(h,"405 Method Not Allowed","application/json",
                          "Cache-Control: no-store\r\nAllow: GET, POST, DELETE\r\n","{}",2);
    return true;
}

static bool cups_ready(unsigned generation)
{
    return atomic_load(&started) && enabled(0) && !atomic_load(&usbip_mode) && !printer_target_is_net() &&
        atomic_load(&cups_ready_until) > (unsigned)(esp_timer_get_time()/1000000) &&
        cups_generation == generation && generation == usb_printer_generation() &&
        usb_printer_get_info(&(usb_printer_info_t){0}) && print_job_usb_driver()==cups_local_driver;
}

typedef struct {
    airprint_http_t *http;
    unsigned generation;
    int64_t deadline;
    const printer_driver_t *local;
    bool (*cancel)(void *);
    void *ctx;
    char id[37], digest[65], root[65];
    size_t output;
    uint16_t first_block;
    bool has_block_fmt;
    bool z1;
    bool invalid;
} cups_job_t;

static bool cups_stopped(void *arg)
{
    cups_job_t *job=arg;
    return (job->cancel&&job->cancel(job->ctx))||!enabled(0)||atomic_load(&usbip_mode)||printer_target_is_net()||usb_printer_generation()!=job->generation||
        print_job_usb_driver()!=job->local||
        web_ota_busy()||management_restarting()||esp_timer_get_time()>job->deadline||airprint_http_peer_closed(job->http);
}

static esp_err_t cups_header(esp_http_client_event_t *e)
{
    if(e->event_id!=HTTP_EVENT_ON_HEADER)return ESP_OK;
    cups_job_t *j=e->user_data;
    const char *v=e->header_value;
    if(!strcasecmp(e->header_key,"X-OnePrint-Output-Length")) {
        if(j->output||!*v||*v=='0'||strlen(v)>8||strspn(v,"0123456789")!=strlen(v))j->invalid=true;
        else j->output=strtoul(v,NULL,10);
    } else if(!strcasecmp(e->header_key,"X-OnePrint-Block-Format")) {
        if(j->has_block_fmt)j->invalid=true;
        else if(!strcmp(v,"sha256-32k-z1")){j->has_block_fmt=true;j->z1=true;}
        else if(!strcmp(v,"sha256-32k-v1"))j->has_block_fmt=true;
        else j->invalid=true;
    } else if(!strcasecmp(e->header_key,"X-OnePrint-First-Block")) {
        if(j->first_block||!*v||*v=='0'||strlen(v)>5||strspn(v,"0123456789")!=strlen(v))j->invalid=true;
        else {
            unsigned long fw=strtoul(v,NULL,10);
            if(fw<37ul||fw>RP_BLOCK_Z1_WIRE_MAX)j->invalid=true;
            else j->first_block=(uint16_t)fw;
        }
    } else {
        char *field=NULL;
        size_t size=64;
        if(!strcasecmp(e->header_key,"X-Job-ID")) {field=j->id;size=36;}
        if(!strcasecmp(e->header_key,"X-Output-SHA256"))field=j->digest;
        if(!strcasecmp(e->header_key,"X-OnePrint-Block-Root"))field=j->root;
        if(field) {
            if(*field||strlen(v)!=size)j->invalid=true;
            else memcpy(field,v,size+1);
        }
    }
    return ESP_OK;
}

static void cups_receipt(const char *id,bool sent)
{
    if(!uuid(id)||!enabled(0))return;
    esp_http_client_handle_t c=client(HOST "/api/v1/control/cups/receipt");
    if(!c)return;
    char body[80];
    int n=snprintf(body,sizeof body,"{\"id\":\"%s\",\"sent\":%s}",id,sent?"true":"false");
    esp_http_client_set_method(c,HTTP_METHOD_POST);
    if(signed_json(c,"cups/receipt",body,n)&&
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

#include "remote_print.inc"

static const char *cups_send(airprint_http_t *h,unsigned generation,const printer_driver_t *local,
                             const uint8_t offered[32],int64_t n,bool *sent,
                             const char *raster,bool (*cancel)(void *),void *ctx)
{
    const bool chunked=n<0;
    if(n>SYSTEM_MAX || (chunked&&!raster) || (!chunked&&raster&&n<44))return "invalid_raster";
    system_input_t input={.http=h,.format=raster,.length=n};
    usb_printer_info_t i;
    uint8_t ih[32];
    char m[96],d[96],cmd[96],printer[65],gen[12];
    if(!usb_printer_get_info(&i)||i.ipp_usb||!i.raw_stream||!identity(&i,m,d,cmd,ih)||memcmp(ih,offered,32)||!bound_id[0])return "cloud_unavailable";
    hex(printer,ih,sizeof ih);
    snprintf(gen,sizeof gen,"%u",generation);
    request_stamp_t stamp;
    psa_hash_operation_t upload=PSA_HASH_OPERATION_INIT;
    uint8_t body_sha[32],signature[64];size_t sha_size=0;
    const int64_t upload_max_deadline=esp_timer_get_time()+240000000;
    cups_job_t job={.cancel=cancel,.ctx=ctx,.local=local,.http=h,.generation=generation,.deadline=esp_timer_get_time()+45000000};
    const esp_http_client_config_t config={.url=HOST "/api/v1/control/cups",.timeout_ms=55000,.buffer_size=1024,.buffer_size_tx=1024,
        .disable_auto_redirect=true,.crt_bundle_attach=esp_crt_bundle_attach,.event_handler=cups_header,.user_data=&job};
    esp_http_client_handle_t c=esp_http_client_init(&config);
    uint8_t *block=malloc(4096), *spool=NULL;
    bool owns_usb=false, wrote_usb=false;
    const char *error="conversion_failed",*stage="init";
    if(!c||!block||cups_stopped(&job)||(!cmd[0]&&has_command_field(i.device_id)))goto cleanup;
    stage="connect";
    esp_http_client_set_method(c,HTTP_METHOD_POST);
    esp_http_client_set_timeout_ms(c,8000);
    if(!device_headers(c,&stamp,raster?SIGNED_RASTER:SIGNED_PDF)||
       psa_hash_setup(&upload,PSA_ALG_SHA_256)!=PSA_SUCCESS||
       esp_http_client_set_header(c,"X-Device-Signature","suffix-v1")!=ESP_OK||
       (local&&esp_http_client_set_header(c,"X-OnePrint-Local-Driver",local->id)!=ESP_OK)||
       esp_http_client_set_header(c,"X-OnePrint-Blocks","sha256-32k-z1,sha256-32k-v1")!=ESP_OK||
       esp_http_client_set_header(c,"X-OnePrint-CUPS-Capability","mismatch-v1")!=ESP_OK||
       esp_http_client_set_header(c,"X-Printer-Identity",printer)!=ESP_OK||
       esp_http_client_set_header(c,"X-USB-Generation",gen)!=ESP_OK||
       esp_http_client_set_header(c,"X-Device-Boot",boot_id)!=ESP_OK||esp_http_client_open(c,chunked?-1:(int)n+64)!=ESP_OK)goto cleanup;
    stage="upload";
    while(!input.eof) {
        if(cups_stopped(&job)){stage="upload stopped";goto cleanup;}
        int got=system_read(&input,block,4096);
        if(got<0){stage="invalid upload";goto cleanup;}
        if(!got)break;
        if(psa_hash_update(&upload,block,got)!=PSA_SUCCESS)goto cleanup;
        if((chunked&&esp_http_client_chunk_write_begin(c,got))||
           esp_http_client_write(c,(const char*)block,got)!=got||
           (chunked&&esp_http_client_chunk_write_end(c,false))){stage="cloud write";goto cleanup;}
        int64_t next_dl=esp_timer_get_time()+45000000;
        job.deadline=next_dl<upload_max_deadline?next_dl:upload_max_deadline;
    }
    free(block);
    block=NULL;
    stage="sign upload";
    stamp.raster=raster!=NULL;
    stamp.local_driver=local?local->id:NULL;
    if(cups_stopped(&job)||psa_hash_finish(&upload,body_sha,sizeof body_sha,&sha_size)!=PSA_SUCCESS||sha_size!=32||
       !sign_request(&stamp,"cups",body_sha,printer,gen,signature)||
       (chunked&&esp_http_client_chunk_write_begin(c,64))||
       esp_http_client_write(c,(const char*)signature,64)!=64||
       (chunked&&esp_http_client_chunk_write_end(c,true)))goto cleanup;
    stage="response";
    job.deadline=esp_timer_get_time()+65000000;
    esp_http_client_set_timeout_ms(c,55000);
    int64_t len=esp_http_client_fetch_headers(c);
    if(esp_http_client_get_status_code(c)==503) {error="converter_busy";goto cleanup;}
    const bool any_frame=job.output||job.root[0]||job.has_block_fmt||job.first_block;
    const bool framed=job.output&&job.root[0]&&(job.z1?job.first_block>=37u:!job.first_block);
    const size_t max_bytes=framed?RP_RASTER_MAX_BYTES:CUPS_RESULT_MAX;
    const size_t bytes=framed?job.output:(size_t)len;
    const bool wire_ok=framed
        ? (job.z1 ? (len>=(int64_t)job.first_block && len<=(int64_t)(bytes+36u*((bytes+32767u)/32768u)))
                  : (len==(int64_t)(bytes+32u*((bytes+32767u)/32768u))))
        : (!any_frame && len==(int64_t)bytes);
    if(job.invalid||bytes<100||bytes>max_bytes||!wire_ok||
       esp_http_client_is_chunked_response(c)||esp_http_client_get_status_code(c)!=200||!uuid(job.id))goto cleanup;
    stage="digest header";
    uint8_t want[32],actual[32];
    if(!unhex(job.digest,want,sizeof want)||cups_stopped(&job))goto cleanup;
    // Legacy servers use whole-job integrity. New servers authenticate each
    // record against the TLS-pinned chain before any of its bytes reach USB.
    uint8_t next[32];
    if(framed&&!unhex(job.root,next,sizeof next))goto cleanup;
    job.deadline=esp_timer_get_time()+95000000;
    error="usb_busy";
    if(cups_stopped(&job)||
       cups_sink_begin(cups_stopped,&job)!=ESP_OK)goto cleanup;
    owns_usb=true;
    stage="reserve result buffer";
    size_t cap;
    size_t need=framed?(job.z1?RP_BLOCK_Z1_SPOOL_BYTES:((bytes>32768?32768:bytes)+32)):bytes;
    spool=sbuf_acquire_sized(SBUF_PRINT,need,&cap);
    if(!spool||need>cap)goto cleanup;
    error="conversion_failed";
    esp_http_client_set_timeout_ms(c,8000);
    if(framed) {
        job.deadline=esp_timer_get_time()+125000000;
        stage="start output digest";
        if(psa_hash_setup(&upload,PSA_ALG_SHA_256)!=PSA_SUCCESS)goto cleanup;
        uint16_t cur_wire_len=job.first_block;
        uint8_t *plain_dst=job.z1?(spool+RP_BLOCK_Z1_WIRE_MAX):(spool+32);
        for(size_t left=bytes;left;) {
            size_t count=left>32768?32768:left;
            size_t wire_need=job.z1?(size_t)cur_wire_len:(count+32u);
            if(job.z1&&(wire_need<37u||wire_need>RP_BLOCK_Z1_WIRE_MAX))goto cleanup;
            for(size_t at=0;at<wire_need;) {
                stage="receive stopped";
                if(cups_stopped(&job))goto cleanup;
                stage="receive block";
                size_t take=wire_need-at;
                int got=esp_http_client_read(c,(char*)spool+at,take>4096?4096:take);
                if(got<=0)goto cleanup;
                at+=got;
            }
            stage="verify block";
            if(!digest(spool,wire_need,actual)||memcmp(actual,next,32))goto cleanup;
            if(job.z1) {
                uint16_t next_w=((uint16_t)spool[32]<<8)|spool[33];
                uint16_t meta=((uint16_t)spool[34]<<8)|spool[35];
                bool is_def=(meta&0x8000u)!=0;
                size_t plen=(size_t)(meta&0x7FFFu)+1u;
                size_t dlen=wire_need-36u;
                if(plen!=count)goto cleanup;
                if(is_def) {
                    if(dlen>=plen||pdf_inflate_raw_bound(spool+36u,dlen,plain_dst,plen)!=PDF_OK)goto cleanup;
                } else {
                    if(dlen!=plen)goto cleanup;
                    memcpy(plain_dst,spool+36u,plen);
                }
                cur_wire_len=next_w;
            }
            if(psa_hash_update(&upload,plain_dst,count)!=PSA_SUCCESS)goto cleanup;
            memcpy(next,spool,32);
            if(count==left&&((job.z1&&cur_wire_len!=0)||!esp_http_client_is_complete_data_received(c)||memcmp(next,(uint8_t[32]){0},32)||
               psa_hash_finish(&upload,actual,32,&sha_size)!=PSA_SUCCESS||sha_size!=32||memcmp(actual,want,32)))goto cleanup;
            stage="write USB block";
            for(size_t at=0;at<count;at+=4096) {
                if(cups_stopped(&job))goto cleanup;
                wrote_usb=true;
                error="usb_unconfirmed";
                if(cups_sink_write(plain_dst+at,count-at>4096?4096:count-at)!=ESP_OK)goto cleanup;
            }
            left-=count;
            job.deadline=esp_timer_get_time()+125000000;
        }
        *sent=!cups_stopped(&job)&&cups_sink_flush()==ESP_OK&&!cups_stopped(&job);
        goto cleanup;
    }
    job.deadline=esp_timer_get_time()+35000000;
    for(size_t at=0;at<(size_t)len;) {
        if(cups_stopped(&job))goto cleanup;
        size_t left=(size_t)len-at;
        int got=esp_http_client_read(c,(char*)spool+at,left>4096?4096:left);
        if(got<=0)goto cleanup;
        at+=got;
    }
    if(!esp_http_client_is_complete_data_received(c)||!digest(spool,(size_t)len,actual)||memcmp(actual,want,sizeof want))goto cleanup;
    esp_http_client_cleanup(c);
    c=NULL;
    error="usb_unconfirmed";
    stage="USB";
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
    if(!*sent)ESP_LOGW("cloud","CUPS job stopped at %s (%d), internal heap %u, largest %u",stage,
        c?esp_http_client_get_status_code(c):0,(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    if(c)esp_http_client_cleanup(c);
    if(spool){erase(spool,cap);sbuf_release(SBUF_PRINT,0);}
    if(owns_usb)cups_sink_end(wrote_usb&&!*sent);
    free(block);
    psa_hash_abort(&upload);
    cups_receipt(job.id,*sent);
    return error;
}

// Only the discovery path uses this lock-free hint. The upload always
// revalidates the grant, peer and USB identity under settings_lock.
bool cloud_system_active(void)
{
    unsigned now=(unsigned)(esp_timer_get_time()/1000000);
    return system_until>now && cups_ready_until>now && grant_generation==usb_printer_generation() &&
           enabled(0) && !atomic_load(&usbip_mode) && !printer_target_is_net();
}

uint32_t cloud_system_route(airprint_http_t *h)
{
    if(!atomic_load(&started)||printer_target_is_net())return 0;
    uint32_t result=0;
    xSemaphoreTake(settings_lock,portMAX_DELAY);
    unsigned gen=usb_printer_generation();
    if(cups_ready(gen))
        result=system_serial(&cups_grant,h,esp_timer_get_time()/1000000);
    else if(!print_job_usb_driver() || (gen==cups_generation && cups_local_driver &&
            cups_local_driver==print_job_usb_driver() && (atomic_load(&cups_busy)||
            (enabled(0)&&cups_mismatch_until>(unsigned)(esp_timer_get_time()/1000000)))))
        result=UINT32_MAX;
    xSemaphoreGive(settings_lock);
    return result;
}

static void wait_poll_idle(airprint_http_t *h,bool (*cancel)(void *),void *ctx)
{
    const int64_t deadline=esp_timer_get_time()+4500000;
    while(!atomic_load(&cups_busy)&&esp_timer_get_time()<deadline) {
        if((cancel&&cancel(ctx))||(h&&airprint_http_peer_closed(h)))break;
        bool active=false;
        if(xSemaphoreTake(settings_lock,pdMS_TO_TICKS(50))==pdTRUE) {
            active=polling;
            xSemaphoreGive(settings_lock);
        }
        if(!active)break;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

bool cloud_system_print(airprint_http_t *h,uint32_t serial,const char *format,bool (*cancel)(void *),void *ctx)
{
    if(!serial||serial==UINT32_MAX||!atomic_load(&started))return false;
    wait_poll_idle(h,cancel,ctx);
    unsigned gen=usb_printer_generation();
    uint8_t offered[32];
    xSemaphoreTake(settings_lock,portMAX_DELAY);
    bool ok=cups_ready(gen)&&system_serial(&cups_grant,h,esp_timer_get_time()/1000000)==serial&&
        !polling&&!atomic_exchange(&cups_busy,true);
    const printer_driver_t *local=cups_local_driver;
    if(ok){
        memcpy(offered,cups_identity,sizeof offered);
        cups_grant.until=0;
        system_until=0;
        cups_ready_until=0;
    }
    xSemaphoreGive(settings_lock);
    if(!ok)return false;
    bool sent=false;
    cups_send(h,gen,local,offered,airprint_http_body_length(h),&sent,format,cancel,ctx);
    atomic_store(&cups_busy,false);
    atomic_store(&sync_print_consent,true);
    return sent;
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
        const char *type=airprint_http_content_type(h);
        bool on=!read&&!strcmp(type,SYSTEM_ON);
        bool adjust=on||(!read&&!strcmp(type,SYSTEM_OFF));
        unsigned now=(unsigned)(esp_timer_get_time()/1000000), remaining=0;
        bool available=false;
        char lease[sizeof cups_ticket]="";
        uint8_t identity_at_offer[32];
        const printer_driver_t *local=NULL;
        bool ready=false, reserved=false;
        if(!read&&!adjust&&atomic_load(&started))wait_poll_idle(h,NULL,NULL);
        bool locked=atomic_load(&started)&&xSemaphoreTake(settings_lock,pdMS_TO_TICKS(50))==pdTRUE;
        if(locked) {
            now=(unsigned)(esp_timer_get_time()/1000000);
            ready=cups_ready(gen);
            if(ready) {
                local=cups_local_driver;
                memcpy(lease,cups_ticket,sizeof lease);
                memcpy(identity_at_offer,cups_identity,sizeof identity_at_offer);
                if(!read&&((adjust||local||ticket[0])&&strcmp(ticket,lease)))ready=false;
                if(adjust&&ready){
                    ready=airprint_http_body_length(h)==0&&system_set(&cups_grant,h,now,on);
                    grant_generation=gen;
                    system_until=(unsigned)cups_grant.until;
                }
                available=system_available(&cups_grant,h,now);
                if(available&&cups_grant.until>now)remaining=(unsigned)(cups_grant.until-now);
                if(!read&&!adjust&&ready&&!polling&&!atomic_exchange(&cups_busy,true)) {
                    cups_grant.until=0;
                    system_until=0;
                    reserved=true;
                    cups_ready_until=0;
                }
            }
            xSemaphoreGive(settings_lock);
        }
        if(read||(adjust&&ready)) {
            airprint_http_close_after_response(h);
            char json[200];
            if(ready)snprintf(json,sizeof json,"{\"ready\":true,\"reason\":\"%s\",\"ticket\":\"%s\",\"systemAvailable\":%s,\"systemRemaining\":%u}",local?"mismatch":"unmatched",lease,available?"true":"false",remaining);
            reply(h,"200 OK",ready?json:"{\"ready\":false}");
            return true;
        }
        if(!locked) {
            airprint_http_close_after_response(h);
            reply(h,"503 Service Unavailable","{\"error\":\"converter_busy\"}");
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
            const char *error=cups_send(h,gen,local,identity_at_offer,n,&sent,NULL,NULL,NULL);
            atomic_store(&cups_busy,false);
            atomic_store(&sync_print_consent,true);
            char json[64];
            snprintf(json,sizeof json,"{\"error\":\"%s\"}",error);
            airprint_http_close_after_response(h);
            reply(h,sent?"200 OK":"502 Bad Gateway",sent?"{\"sent\":true}":json);
        }
    }
    return true;
}
