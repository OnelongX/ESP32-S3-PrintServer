#include "printer_fw_online.h"
#include "printer_fw_manifest.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "printer_fw_policy.h"
#ifdef PRINTER_FW_ONLINE_HOST_TEST
#include "printer_fw_online_platform.h"
#else
#include "esp_http_client.h"
#include "esp_random.h"
#include "esp_log.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "nvs.h"
#include "psa/crypto.h"
#endif

#define DOWNLOAD_TIMEOUT_US (45 * INT64_C(1000000))
#define MIN_CLOCK UINT64_C(1735689600) // 2025-01-01; signed validity and TLS also apply.
#define AUTO_NS "printer_fw_auto"
#define AUTH_NS "printer_fw_auth"
#define AUTH_KEY "token_v1"

// Fixed public fallback for HP cold-boot firmware. It is deliberately an
// allowlist keyed by USB PID, never a user-supplied URL.
#define HP_FALLBACK_ROOT "http://oleg.wl500g.info/hplj/"

static void clear_secret(void *p, size_t n)
{
    volatile uint8_t *v=p;
    while(n--) *v++=0;
}

static void hex_encode(char out[65], const uint8_t raw[32])
{
    static const char hex[]= "0123456789abcdef";
    for(size_t i=0;i<32;i++) { out[i*2]=hex[raw[i]>>4]; out[i*2+1]=hex[raw[i]&15]; }
    out[64]=0;
}

static bool load_secret(uint8_t raw[32], bool provision, bool rotate)
{
    nvs_handle_t h;
    if(nvs_open(AUTH_NS,provision?NVS_READWRITE:NVS_READONLY,&h)!=ESP_OK) return false;
    size_t len=32;
    esp_err_t rc=nvs_get_blob(h,AUTH_KEY,raw,&len);
    bool ok=rc==ESP_OK && len==32;
    if(provision && (rotate || rc==ESP_ERR_NVS_NOT_FOUND)) {
        esp_fill_random(raw,32);
        ok=nvs_set_blob(h,AUTH_KEY,raw,32)==ESP_OK && nvs_commit(h)==ESP_OK;
    }
    nvs_close(h);
    return ok;
}

#ifndef PRINTER_FW_ONLINE_HOST_TEST
static bool enrollment_hash(const char *token,uint8_t hash[32])
{
    size_t n=0;
    return psa_crypto_init()==PSA_SUCCESS &&
        psa_hash_compute(PSA_ALG_SHA_256,(const uint8_t *)token,64,hash,32,&n)==PSA_SUCCESS && n==32;
}
#endif

bool printer_fw_auth_id(char out[65], bool rotate)
{
    uint8_t raw[32], hash[32];
    char token[65];
    bool ok=load_secret(raw,true,rotate);
    if(ok) {
        hex_encode(token,raw);
        ok=enrollment_hash(token,hash);
        clear_secret(token,sizeof token);
        if(ok) hex_encode(out,hash);
    }
    clear_secret(raw,sizeof raw);
    return ok;
}

typedef struct { char etag[96]; bool duplicate; } headers_t;
static esp_err_t on_header(esp_http_client_event_t *e)
{
    if(e->event_id!=HTTP_EVENT_ON_HEADER || !e->header_key || strcasecmp(e->header_key,"ETag")) return ESP_OK;
    headers_t *h=e->user_data;
    if(h->etag[0]) h->duplicate=true;
    if(!h->duplicate && e->header_value) {
        size_t n=strlen(e->header_value);
        const char *v=e->header_value;
        size_t q=n>=2 && v[0]=='W' && v[1]=='/'?2:0;
        if(n>q+2 && n<sizeof h->etag && v[q]=='"' && v[n-1]=='"') {
            for(size_t i=q+1;i<n-1;i++) if((unsigned char)v[i]<33 || (unsigned char)v[i]>=127 || v[i]=='"') return ESP_OK;
            memcpy(h->etag,v,n+1);
        }
    }
    return ESP_OK;
}
// This helper is private. Its URLs come only from the fixed adapter host / exact hash path.
static const char *receive(const char *url,const char *etag,const char *authorization,headers_t *headers,
                           uint8_t *data,size_t cap,size_t exact,size_t *got,bool *unchanged,
                           int64_t deadline,printer_fw_progress_t progress,void *arg)
{
    *got=0; *unchanged=false;
    if(esp_timer_get_time()>=deadline || !progress(0,exact,arg)) return "download canceled or timed out";
    esp_http_client_config_t config={
        .url=url,.timeout_ms=30000,.buffer_size=1024,.buffer_size_tx=512,.disable_auto_redirect=true,
        .keep_alive_enable=false,.crt_bundle_attach=esp_crt_bundle_attach,.event_handler=on_header,.user_data=headers,
    };
#ifndef PRINTER_FW_ONLINE_HOST_TEST
    // ESP-IDF debug output otherwise dumps outgoing headers verbatim.
    esp_log_level_set("HTTP_CLIENT",ESP_LOG_WARN);
#endif
    esp_http_client_handle_t client=esp_http_client_init(&config);
    if(!client) return "download client allocation failed";
    const char *error="HTTPS connection failed";
    if(authorization && esp_http_client_set_header(client,"Authorization",authorization)!=ESP_OK) goto done;
    if(etag && esp_http_client_set_header(client,"If-None-Match",etag)!=ESP_OK) goto done;
    if(esp_http_client_open(client,0)!=ESP_OK) goto done;
    int64_t n=esp_http_client_fetch_headers(client);
    if(n<0) {error="download headers failed"; goto done;}
    int code=esp_http_client_get_status_code(client);
    if(code==304 && etag) { *unchanged=true; error=NULL; goto finish; }
    if(code==404 && authorization) { error="device not authorized for this model or download unavailable"; goto done; }
    if(code!=200) {error="download HTTP status rejected (redirects disabled)"; goto done;}
    bool chunked=esp_http_client_is_chunked_response(client);
    if(!chunked && (!n || (uint64_t)n>cap || (exact && (uint64_t)n!=exact))) {
        error="download length rejected"; goto done;
    }
    for(;;) {
        if(esp_timer_get_time()>=deadline || !progress(exact?*got:0,exact,arg)) {
            error="download canceled or timed out"; goto done;
        }
        // Headers can buffer the complete small body. Drain it before checking
        // whether the network parser has received the complete response.
        size_t room=cap-*got;
        char extra;
        int count=esp_http_client_read(client,room?(char *)data+*got:&extra,(int)(room>4096?4096:room?room:1));
        if(count<0) {error="download read failed"; break;}
        if((size_t)count>room) {error="download oversized"; break;}
        *got+=(size_t)count;
        if(!count) {
            if(!esp_http_client_is_complete_data_received(client)) {error="download incomplete"; break;}
            error=*got && (!exact || *got==exact) && (chunked || *got==(size_t)n)?NULL:"download incomplete";
            break;
        }
    }
finish:
    if(!error && (esp_timer_get_time()>=deadline || !progress(exact?*got:0,exact,arg)))
        error="download canceled or timed out";
done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return error;
}

static const char *hp_fallback_file(uint16_t pid)
{
    switch (pid) {
    case 0x4117: return "sihp1018.dl";
    case 0x2b17: return "sihp1020.dl";
    case 0x1317: return "sihp1005.dl";
    case 0x3d17: return "sihpP1005.dl";
    case 0x3e17: return "sihpP1006.dl";
    case 0x4817: return "sihpP1007.dl";
    case 0x4917: return "sihpP1008.dl";
    case 0x3f17: return "sihpP1505.dl";
    default: return NULL;
    }
}

static bool hp_fallback_digest(const uint8_t *data, size_t length, uint8_t digest[32])
{
#ifdef PRINTER_FW_ONLINE_HOST_TEST
    // The host transport test does not link a crypto provider in the minimal
    // Windows toolchain. Firmware builds use PSA below. Hash vectors are
    // checked separately by tools/audit_printer_catalog.py.
    (void)data; (void)length; (void)digest;
    return false;
#else
    size_t out = 0;
    return psa_crypto_init() == PSA_SUCCESS &&
        psa_hash_compute(PSA_ALG_SHA_256, data, length, digest, 32, &out) == PSA_SUCCESS &&
        out == 32;
#endif
}

static const char *download_hp_fallback(const printer_fw_profile_t *p, uint8_t *data,
                                        printer_fw_progress_t progress, void *arg,
                                        int64_t deadline)
{
    const char *file = hp_fallback_file(p->pid);
    if (!file) return "no approved fallback firmware for this model";
    char url[128];
    int n = snprintf(url, sizeof url, HP_FALLBACK_ROOT "%s", file);
    if (n <= 0 || (size_t)n >= sizeof url) return "fallback firmware URL invalid";
    headers_t headers = {0};
    size_t got = 0;
    bool unchanged = false;
    const char *error = receive(url, NULL, NULL, &headers, data, p->length, p->length,
                                &got, &unchanged, deadline, progress, arg);
    if (error) return error;
    uint8_t digest[32];
    if (!hp_fallback_digest(data, got, digest) || memcmp(digest, p->sha256, 32))
        return "fallback firmware SHA-256 rejected";
    return NULL;
}

#ifndef PRINTER_FW_ONLINE_HOST_TEST
static const uint8_t adapter_pub[]={
#include "adapter_public_key.inc"
};
_Static_assert(sizeof adapter_pub==65,"adapter P-256 key required");
static bool verify_envelope(const printer_fw_envelope_t *env,uint8_t payload_hash[32])
{
    static const uint8_t domain[]=PFW_ADAPTER_DOMAIN; // Includes the single domain-separating NUL.
    if(psa_crypto_init()!=PSA_SUCCESS) return false;
    psa_hash_operation_t op=PSA_HASH_OPERATION_INIT;
    uint8_t signed_hash[32]; size_t n=0;
    psa_status_t rc=psa_hash_setup(&op,PSA_ALG_SHA_256);
    if(rc==PSA_SUCCESS) rc=psa_hash_update(&op,domain,sizeof domain);
    if(rc==PSA_SUCCESS) rc=psa_hash_update(&op,env->data,env->length);
    if(rc==PSA_SUCCESS) rc=psa_hash_finish(&op,signed_hash,sizeof signed_hash,&n);
    psa_hash_abort(&op);
    if(rc!=PSA_SUCCESS || n!=32) return false;
    psa_key_attributes_t attr=PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr,PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr,256);
    psa_set_key_usage_flags(&attr,PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attr,PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_key_id_t key=0;
    rc=psa_import_key(&attr,adapter_pub,sizeof adapter_pub,&key);
    psa_reset_key_attributes(&attr);
    if(rc!=PSA_SUCCESS) return false;
    rc=psa_verify_hash(key,PSA_ALG_ECDSA(PSA_ALG_SHA_256),signed_hash,32,env->signature,64);
    psa_destroy_key(key);
    if(rc!=PSA_SUCCESS) return false;
    return psa_hash_compute(PSA_ALG_SHA_256,env->data,env->length,payload_hash,32,&n)==PSA_SUCCESS && n==32;
}
#endif

typedef struct { uint32_t revision; uint8_t hash[32]; } revision_t;
static bool revision_accept(uint16_t pid,uint32_t revision,const uint8_t hash[32])
{
    char key[12]; snprintf(key,sizeof key,"r%04x",pid);
    nvs_handle_t h;
    if(nvs_open(AUTO_NS,NVS_READWRITE,&h)!=ESP_OK) return false;
    revision_t old, next={.revision=revision};
    memcpy(next.hash,hash,32);
    size_t n=sizeof old;
    esp_err_t err=nvs_get_blob(h,key,&old,&n);
    bool first=err==ESP_ERR_NVS_NOT_FOUND;
    bool valid=err==ESP_OK && n==sizeof old && old.revision!=0;
    bool ok=(first || (valid && revision>old.revision)) ?
        (nvs_set_blob(h,key,&next,sizeof next)==ESP_OK && nvs_commit(h)==ESP_OK) :
        (valid && revision==old.revision && !memcmp(old.hash,hash,32));
    nvs_close(h);
    return ok;
}

typedef struct { uint16_t pid; size_t len; char etag[96]; char wire[PFW_WIRE_LIMIT]; } manifest_cache_t;
// Only the single store supervisor calls the downloader. One small cache is enough for the current model.
static manifest_cache_t s_cache;
static bool verified(const char *wire,size_t n,const printer_fw_profile_t *p,printer_fw_envelope_t *env,
                     printer_fw_manifest_t *m,uint8_t hash[32])
{
    time_t now=time(NULL);
    return now>=0 && (uint64_t)now>=MIN_CLOCK && printer_fw_manifest_envelope(wire,n,env) &&
           verify_envelope(env,hash) && printer_fw_manifest_payload((const char *)env->data,env->length,p,(uint64_t)now,m);
}
const char *printer_fw_download(const printer_fw_profile_t *p,uint8_t *data,
                               printer_fw_progress_t progress,void *arg)
{
    if(!p || p!=printer_fw_profile(0x03f0,p->pid) || !data || !progress) return "firmware model not reviewed";
    time_t now=time(NULL);
    if(now<0 || (uint64_t)now<MIN_CLOCK) return "network time not synchronized";
    uint8_t raw[32];
    bool provisioned=load_secret(raw,false,false);
    char authorization[72]="Bearer ";
    if(provisioned) hex_encode(authorization+7,raw);
    clear_secret(raw,sizeof raw);
    if(!provisioned) return "device not enrolled for online firmware";
    char *wire=malloc(PFW_WIRE_LIMIT);
    printer_fw_envelope_t *env=malloc(sizeof *env);
    const char *error="out of memory; old firmware preserved";
    if(!wire || !env) goto done;
    printer_fw_manifest_t manifest;
    uint8_t hash[32];
    bool cached=s_cache.pid==p->pid && s_cache.etag[0] &&
        verified(s_cache.wire,s_cache.len,p,env,&manifest,hash);
    headers_t headers={0};
    char url[116]; snprintf(url,sizeof url,PFW_DEVICE_ADAPTER_ROOT "/adapters/03f0-%04x.json",p->pid);
    int64_t deadline=esp_timer_get_time()+DOWNLOAD_TIMEOUT_US;
    size_t got; bool unchanged;
    error=receive(url,cached?s_cache.etag:NULL,authorization,&headers,(uint8_t *)wire,PFW_WIRE_LIMIT,0,&got,&unchanged,deadline,progress,arg);
    if(!error && verified(unchanged?s_cache.wire:wire,unchanged?s_cache.len:got,p,env,&manifest,hash)) {
        if(!progress(0,0,arg) || !revision_accept(p->pid,manifest.revision,hash))
            error="adapter canceled, revision rejected or state unavailable";
        else {
            if(!unchanged) {
                s_cache.pid=p->pid; s_cache.len=got;
                memcpy(s_cache.wire,wire,got);
                strcpy(s_cache.etag,headers.duplicate?"":headers.etag);
            }
            if(manifest.url[0]) {
                headers=(headers_t){0};
                error=receive(manifest.url,NULL,authorization,&headers,data,p->length,p->length,&got,&unchanged,deadline,progress,arg);
            } else error="no approved online firmware for this model";
        }
    } else if(!error) error="adapter signature, model or validity rejected";
    if(error) {
        // A cloud failure may fall back to the fixed third-party mirror. The
        // fallback is still blocked by exact length and SHA-256 verification.
        const char *fallback = download_hp_fallback(p,data,progress,arg,
                                                    esp_timer_get_time()+DOWNLOAD_TIMEOUT_US);
        if(!fallback) error=NULL;
    }
done:
    clear_secret(authorization,sizeof authorization);
    free(env);
    free(wire);
    return error;
}

bool printer_fw_auto_load(void)
{
    nvs_handle_t h;
    // Only an absent preference gets the factory default. Preserve a saved
    // opt-out and fail closed on storage errors and malformed values.
    esp_err_t err=nvs_open("printer_fw_auto",NVS_READONLY,&h);
    if (err!=ESP_OK) return err==ESP_ERR_NVS_NOT_FOUND;
    uint8_t value=0;
    err=nvs_get_u8(h,"opt_in_v1",&value);
    nvs_close(h);
    return err==ESP_ERR_NVS_NOT_FOUND || (err==ESP_OK && value==1);
}
bool printer_fw_auto_save(bool enabled)
{
    nvs_handle_t h;
    if (nvs_open("printer_fw_auto",NVS_READWRITE,&h)!=ESP_OK) return false;
    bool ok=nvs_set_u8(h,"opt_in_v1",enabled?1:0)==ESP_OK && nvs_commit(h)==ESP_OK;
    nvs_close(h);
    return ok;
}
