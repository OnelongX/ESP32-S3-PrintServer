// Private to cloud_control.c. The factory MAC identifies the unit. The PSA
// P-256 signing key belongs to that hardware identity and is independent of
// cloud bearer/enrollment credentials.
#pragma once
#include "esp_mac.h"

#define SIGNED_RASTER "application/vnd.oneprint.signed-raster"
#define SIGNED_PDF "application/vnd.oneprint.signed-pdf"
static char bound_id[65];
static int64_t server_offset;
static char factory_mac[13];
typedef struct { uint8_t owner[32], secret[32]; } signing_record_t;
typedef struct { char stamp[16],nonce[33]; const char *local_driver; bool raster; } request_stamp_t;

static bool factory_identity(void) {
    uint8_t mac[6];
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
    memcpy(mac,(uint8_t[]){2,0,0,0,0,1},6);
#else
    if(esp_efuse_mac_get_default(mac)!=ESP_OK)return false;
#endif
    if((mac[0]&1)||!memcmp(mac,(uint8_t[6]){0},6))return false;
    hex(factory_mac,mac,sizeof mac);
    return true;
}

static bool registration_id(char out[65]) {
    if(bound_id[0]){strcpy(out,bound_id);return true;}
    if(!factory_mac[0])return false;
    char text[40];
    int n=snprintf(text,sizeof text,"OnePrint MAC v1:%s",factory_mac);
    uint8_t h[32];
    if(!digest(text,n,h))return false;
    memcpy(out,"op-",3);
    hex(out+3,h,12);
    return true;
}

static bool identity_owner(uint8_t owner[32]) {
    char text[48];
    int n=snprintf(text,sizeof text,"OnePrint signing identity v1:%s",factory_mac);
    return factory_mac[0]&&n>0&&(size_t)n<sizeof text&&digest(text,n,owner);
}

// The signing key is hardware identity state. Cloud bearer rotation must not
// rotate it. Legacy records owned by the old bearer are migrated in place by
// changing only the owner marker while preserving the private key bytes.
static bool open_signer(psa_key_id_t *key,bool creating) {
    signing_record_t rec={0};
    uint8_t owner[32],legacy_owner[32];
    if(!identity_owner(owner))return false;
    nvs_handle_t h;
    size_t len=sizeof rec;
    esp_err_t status=ESP_ERR_NVS_NOT_FOUND;
    esp_err_t open_err=nvs_open(NS,NVS_READONLY,&h);
    if(open_err==ESP_OK){
        status=nvs_get_blob(h,"sign_p256",&rec,&len);
        nvs_close(h);
    }else if(!creating||open_err!=ESP_ERR_NVS_NOT_FOUND){
        return false;
    }
    bool ok=false;
    psa_key_attributes_t a=PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a,PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&a,256);
    psa_set_key_algorithm(&a,PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_set_key_usage_flags(&a,PSA_KEY_USAGE_SIGN_HASH);
    if(status==ESP_OK&&len==sizeof rec&&!memcmp(rec.owner,owner,32)){
        ok=psa_import_key(&a,rec.secret,32,key)==PSA_SUCCESS;
    }else if(status==ESP_OK&&len==sizeof rec&&has_bearer(&config)&&
             digest(config.bearer,sizeof config.bearer,legacy_owner)&&
             !memcmp(rec.owner,legacy_owner,32)){
        // Upgrade records created before the owner was made independent from
        // the bearer. Do not generate a replacement key during this migration.
        memcpy(rec.owner,owner,sizeof owner);
        ok=psa_import_key(&a,rec.secret,32,key)==PSA_SUCCESS;
        if(ok&&!save("sign_p256",&rec,sizeof rec))ok=false;
    }else if(creating&&status==ESP_ERR_NVS_NOT_FOUND){
        psa_set_key_usage_flags(&a,PSA_KEY_USAGE_SIGN_HASH|PSA_KEY_USAGE_EXPORT);
        memcpy(rec.owner,owner,32);
        if(psa_generate_key(&a,key)==PSA_SUCCESS){
            size_t n=0;
            ok=psa_export_key(*key,rec.secret,32,&n)==PSA_SUCCESS&&n==32&&save("sign_p256",&rec,sizeof rec);
            if(!ok)psa_destroy_key(*key);
        }
    }
    if(!ok&&status==ESP_OK&&len==sizeof rec)
        ESP_LOGW("cloud","signing key ownership mismatch; explicit enrollment reset required");
    erase(&rec,sizeof rec);
    psa_reset_key_attributes(&a);
    return ok;
}

static bool registration_body(char out[192]) {
    psa_key_id_t key;
    if(!factory_mac[0]||!open_signer(&key,true))return false;
    uint8_t raw[65]; size_t n=0;
    bool ok=psa_export_public_key(key,raw,sizeof raw,&n)==PSA_SUCCESS&&n==65&&raw[0]==4;
    psa_destroy_key(key);
    if(!ok)return false;
    char pub[131];
    hex(pub,raw,sizeof raw);
    int len=snprintf(out,192,"{\"mac\":\"%s\",\"publicKey\":\"%s\"}",factory_mac,pub);
    return len>0&&len<192;
}

static void clear_sign_bound(void) {
    nvs_handle_t h;
    if(nvs_open(NS,NVS_READWRITE,&h)!=ESP_OK)return;
    if(nvs_erase_key(h,"sign_bound")==ESP_OK)nvs_commit(h);
    nvs_close(h);
}

static bool device_headers(esp_http_client_handle_t c,request_stamp_t *s,const char *type) {
    s->local_driver=NULL;
    s->raster=false;
    if(!bound_id[0]||!server_offset)return false;
    uint8_t random[16];
    esp_fill_random(random,sizeof random);
    hex(s->nonce,random,sizeof random);
    snprintf(s->stamp,sizeof s->stamp,"%lld",(long long)(server_offset+esp_timer_get_time()/1000000));
    return esp_http_client_set_header(c,"X-Device-Id",bound_id)==ESP_OK&&
        esp_http_client_set_header(c,"X-Device-Time",s->stamp)==ESP_OK&&
        esp_http_client_set_header(c,"X-Device-Nonce",s->nonce)==ESP_OK&&
        esp_http_client_set_header(c,"Content-Type",type)==ESP_OK;
}

// Keep empty header positions. Firmware never supplies LAN, remote or patch
// headers. A signed PDF or raster appends the raw signature after its final byte.
static bool sign_request(const request_stamp_t *s,const char *path,const uint8_t hash[32],
                         const char *printer,const char *gen,uint8_t sig[64]) {
    char sha[65],text[512];
    hex(sha,hash,32);
    int n=snprintf(text,sizeof text,"OnePrint-Device-v1\n%s\n%s\n%s\n%s\nPOST\n/api/v1/control/%s\n%s\n%s\n%s\n%s\n\n\n\n%s%s%s",
        bound_id,factory_mac,s->stamp,s->nonce,path,printer?(s->raster?SIGNED_RASTER:SIGNED_PDF):"application/json",
        printer?printer:"",printer?boot_id:"",gen?gen:"",s->local_driver?s->local_driver:"",s->local_driver?"\n":"",sha);
    uint8_t message[32];
    psa_key_id_t key;
    if(n<1||(size_t)n>=sizeof text||!digest(text,n,message)||!open_signer(&key,false))return false;
    size_t used=0;
    bool ok=psa_sign_hash(key,PSA_ALG_ECDSA(PSA_ALG_SHA_256),message,32,sig,64,&used)==PSA_SUCCESS&&used==64;
    psa_destroy_key(key);
    return ok;
}
static bool signed_json(esp_http_client_handle_t c,const char *path,const char *body,size_t n) {
    request_stamp_t s;
    uint8_t hash[32],sig[64];
    char wire[129];
    if(!device_headers(c,&s,"application/json")||!digest(body,n,hash)||
       !sign_request(&s,path,hash,NULL,NULL,sig))return false;
    hex(wire,sig,sizeof sig);
    return esp_http_client_set_header(c,"X-Device-Signature",wire)==ESP_OK;
}
