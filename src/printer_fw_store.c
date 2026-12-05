// User-provided HP printer RAM firmware, never an ESP32 OTA payload.
// Only reviewed model/length/SHA-256 combinations can reach USB.
#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "printer_fw_policy.h"
#include "printer_fw_online.h"
#ifdef PRINTER_FW_HOST_TEST
#include "printer_fw_test_platform.h"
#else
#include "printer_fw_store.h"
#include "events.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "mbedtls/sha256.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "local_config.h"
#include "printer_target.h"
#include "scan_service.h"
#include "web_ota.h"
#include "wifi.h"
#endif
#ifndef LAN_TOKEN
#define LAN_TOKEN ""
#endif
static const char *TAG = "printer_fw";
#define PFW_MAGIC 0x50465731u
#define PFW_SUBTYPE 0x80
#define PFW_SECTOR_SIZE 4096u
#define PFW_MIN_BYTES 1024u
#define PFW_UPLOAD_TIMEOUT_US (45 * INT64_C(1000000))
typedef struct {
    uint32_t magic;
    uint16_t vid, pid;
    uint32_t length, crc32;
    char name[48];
} pfw_header_t;
_Static_assert(sizeof(pfw_header_t)==64, "PFW1 layout must remain unchanged");
enum { PFW_IDLE, PFW_FLASH, PFW_USB, PFW_STATUS, PFW_FETCH };
#define PFW_RETRY_US (60 * INT64_C(1000000))
static atomic_bool s_auto_enabled;
static atomic_flag s_consent_owner=ATOMIC_FLAG_INIT;
static unsigned s_auto_attempts;
static int64_t s_next_attempt_us;
static char s_download_state[16]="idle", s_download_error[96]="";
static size_t s_download_received, s_download_total;
static uint16_t s_scheduled_pid;
static bool system_busy(void);
void printer_fw_poll(void);
static atomic_int s_owner;
static portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_last_upload[16] = "idle";
static char s_last_error[96] = "";
static uint16_t s_uploaded_vid, s_uploaded_pid;
static uint32_t s_attach_generation, s_scheduled_generation;
static bool claim(int owner)
{
    int idle=PFW_IDLE;
    return atomic_compare_exchange_strong(&s_owner,&idle,owner);
}
static uint32_t attach_generation(void)
{
    portENTER_CRITICAL(&s_status_mux);
    uint32_t gen=s_attach_generation;
    portEXIT_CRITICAL(&s_status_mux);
    return gen;
}
// A slow failed task still owes a full cooldown; never delay a newer attachment.
static void retry_after_failure(uint32_t gen)
{
    int64_t next=esp_timer_get_time()+PFW_RETRY_US;
    portENTER_CRITICAL(&s_status_mux);
    if (gen==s_attach_generation) s_next_attempt_us=next;
    portEXIT_CRITICAL(&s_status_mux);
}
static bool is_hp_coldboot_pid(uint16_t vid, uint16_t pid)
{
    if (vid != 0x03f0)
        return false;
    switch (pid) {
    case 0x2b17: // LaserJet 1020
    case 0x4117: // LaserJet 1018
    case 0x0517: // LaserJet 1000
    case 0x1317: // LaserJet 1005
    case 0x3d17: // LaserJet P1005
    case 0x3e17: // LaserJet P1006
    case 0x3f17: // LaserJet P1505
    case 0x4017: // LaserJet P1505n
    case 0x4817: // LaserJet P1007
    case 0x4917: // LaserJet P1008
        return true;
    default:
        return false;
    }
}

static bool has_ci_substr(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0])
        return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nlen)
            return true;
    }
    return false;
}

void printer_fw_on_disconnect(void)
{
    portENTER_CRITICAL(&s_status_mux);
    s_attach_generation++;
    s_auto_attempts=0;
    s_next_attempt_us=0;
    s_uploaded_vid = 0;
    s_uploaded_pid = 0;
    portEXIT_CRITICAL(&s_status_mux);
}

bool printer_fw_needs_upload(uint16_t vid, uint16_t pid, const char *device_id)
{
    if (!is_hp_coldboot_pid(vid, pid))
        return false;
    portENTER_CRITICAL(&s_status_mux);
    bool done_for_attach = (s_uploaded_vid == vid && s_uploaded_pid == pid);
    portEXIT_CRITICAL(&s_status_mux);
    if (done_for_attach)
        return false;
    return !device_id || !has_ci_substr(device_id, "FWVER:");
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *buf, size_t len)
{
    uint32_t c = ~crc;
    for (size_t i = 0; i < len; i++) {
        c ^= buf[i];
        for (int b = 0; b < 8; b++)
            c = (c & 1u) ? (c >> 1) ^ 0xEDB88320u : (c >> 1);
    }
    return ~c;
}

static const esp_partition_t *find_slot(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, PFW_SUBTYPE, "prn_fw");
}

static void set_upload_state(const char *st, const char *err)
{
    taskENTER_CRITICAL(&s_status_mux);
    snprintf(s_last_upload, sizeof(s_last_upload), "%s", st ? st : "idle");
    snprintf(s_last_error, sizeof(s_last_error), "%s", err ? err : "");
    taskEXIT_CRITICAL(&s_status_mux);
}


// Caller owns the slot for the entire read. Integrity and admission are separate:
// CRC-valid legacy wildcard records remain visible but are never eligible.
static bool load_valid_header(const esp_partition_t *part, pfw_header_t *hdr, uint8_t digest[32])
{
    if (!part || part->size < sizeof(*hdr)+PFW_MIN_BYTES) return false;
    pfw_header_t h;
    if (esp_partition_read(part,0,&h,sizeof h)!=ESP_OK || h.magic!=PFW_MAGIC ||
        h.length<PFW_MIN_BYTES || h.length>part->size-sizeof h) return false;
    uint8_t *buf=malloc(PFW_SECTOR_SIZE);
    if (!buf) return false;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool ok=mbedtls_sha256_starts(&sha,0)==0;
    uint32_t crc=0;
    for (size_t pos=0;ok && pos<h.length;) {
        size_t n=h.length-pos;
        if (n>PFW_SECTOR_SIZE) n=PFW_SECTOR_SIZE;
        ok=esp_partition_read(part,sizeof h+pos,buf,n)==ESP_OK;
        if (ok) {
            crc=crc32_update(crc,buf,n);
            ok=mbedtls_sha256_update(&sha,buf,n)==0;
        }
        pos+=n;
    }
    if (ok) ok=mbedtls_sha256_finish(&sha,digest)==0;
    mbedtls_sha256_free(&sha);
    free(buf);
    if (!ok || crc!=h.crc32) return false;
    h.name[sizeof h.name-1]=0;
    *hdr=h;
    return true;
}
static bool attachment_matches(uint32_t gen, uint16_t vid, uint16_t pid)
{
    usb_printer_info_t info;
    return gen==attach_generation() && usb_printer_get_info(&info) &&
           info.vid==vid && info.pid==pid && gen==attach_generation();
}
// Caller owns slot and staged bytes; validation always precedes the first erase.
static esp_err_t commit_payload(const esp_partition_t *part,uint16_t pid,uint8_t *data,
                                size_t length,const char *name,uint32_t crc,const uint8_t digest[32],
                                bool (*guard)(void *),void *arg)
{
    if (!part || printer_fw_payload_error(0x03f0,pid,length,digest) ||
        length>part->size-sizeof(pfw_header_t) || (guard && !guard(arg))) return ESP_ERR_INVALID_STATE;
    size_t padded=(length+3u)&~3u;
    for (size_t i=length;i<padded;i++) data[i]=0xff;
    // Single-slot replacement is NOT power-loss transactional. Header is committed last.
    size_t erase_len=(sizeof(pfw_header_t)+padded+PFW_SECTOR_SIZE-1u)&~(PFW_SECTOR_SIZE-1u);
    if (erase_len>part->size) return ESP_ERR_INVALID_SIZE;
    esp_err_t err=esp_partition_erase_range(part,0,erase_len);
    for (size_t pos=0;err==ESP_OK && pos<padded;) {
        if (guard && !guard(arg)) { err=ESP_ERR_INVALID_STATE; break; }
        size_t n=padded-pos;
        if (n>PFW_SECTOR_SIZE) n=PFW_SECTOR_SIZE;
        err=esp_partition_write(part,sizeof(pfw_header_t)+pos,data+pos,n);
        pos+=n;
    }
    pfw_header_t hdr={.magic=PFW_MAGIC,.vid=0x03f0,.pid=pid,.length=(uint32_t)length,.crc32=crc};
    snprintf(hdr.name,sizeof hdr.name,"%s",name);
    if (err==ESP_OK && guard && !guard(arg)) err=ESP_ERR_INVALID_STATE;
    if (err==ESP_OK) err=esp_partition_write(part,0,&hdr,sizeof hdr);
    pfw_header_t readback;
    uint8_t actual[32];
    if (err==ESP_OK && (!load_valid_header(part,&readback,actual) ||
        printer_fw_payload_error(readback.vid,readback.pid,readback.length,actual))) err=ESP_ERR_INVALID_STATE;
    if (err==ESP_OK && guard && !guard(arg)) err=ESP_ERR_INVALID_STATE;
    if (err!=ESP_OK) (void)esp_partition_erase_range(part,0,PFW_SECTOR_SIZE);
    return err;
}
static void download_state(const char *state,const char *error)
{
    portENTER_CRITICAL(&s_status_mux);
    snprintf(s_download_state,sizeof s_download_state,"%s",state);
    snprintf(s_download_error,sizeof s_download_error,"%s",error?error:"");
    portEXIT_CRITICAL(&s_status_mux);
    events_poke();
}
static bool download_guard(void *arg)
{
    uint32_t gen=*(const uint32_t*)arg;
    usb_printer_info_t info;
    return atomic_load(&s_auto_enabled) && !system_busy() &&
           attachment_matches(gen,0x03f0,s_scheduled_pid) && usb_printer_get_info(&info) &&
           printer_fw_needs_upload(info.vid,info.pid,info.device_id);
}
static bool download_progress(size_t received,size_t total,void *arg)
{
    portENTER_CRITICAL(&s_status_mux);
    s_download_received=received;
    s_download_total=total;
    portEXIT_CRITICAL(&s_status_mux);
    return download_guard(arg);
}
static void fw_download_task(void *arg)
{
    (void)arg;
    const char *error="printer busy";
    bool usb_gate=false,net_gate=false;
    uint8_t *data=NULL;
    uint32_t gen=s_scheduled_generation;
    const printer_fw_profile_t *p=printer_fw_profile(0x03f0,s_scheduled_pid);
    const esp_partition_t *part=find_slot();
    if (!download_guard(&gen)) { error="download canceled"; goto done; }
    if (!p || !part || part->size<sizeof(pfw_header_t)+p->length+3) { error="printer firmware partition unavailable"; goto done; }
    usb_gate=usb_printer_maintenance_begin();
    if (!usb_gate) goto done;
    net_gate=net_printer_maintenance_begin();
    if (!net_gate) goto done;
    if (!download_guard(&gen)) { error="download canceled"; goto done; }
    size_t padded=(p->length+3u)&~3u;
    data=heap_caps_malloc(padded,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (!data) data=heap_caps_malloc(padded,MALLOC_CAP_8BIT);
    if (!data) { error="out of memory; old firmware preserved"; goto done; }
    download_state("downloading",NULL);
    error=printer_fw_download(p,data,download_progress,&gen);
    if (error) goto done;
    uint8_t digest[32];
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool hash_ok=mbedtls_sha256_starts(&sha,0)==0 &&
                 mbedtls_sha256_update(&sha,data,p->length)==0 && mbedtls_sha256_finish(&sha,digest)==0;
    mbedtls_sha256_free(&sha);
    error=hash_ok?printer_fw_payload_error(0x03f0,p->pid,p->length,digest):"SHA-256 computation failed";
    if (error) goto done;
    if (!download_guard(&gen)) { error="download canceled"; goto done; }
    download_state("saving",NULL);
    const char *source=printer_fw_source(0x03f0,p->pid);
    const char *name=source?strrchr(source,'/'):NULL;
    if (commit_payload(part,p->pid,data,p->length,name?name+1:"reviewed.dl",
                       crc32_update(0,data,p->length),digest,download_guard,&gen)!=ESP_OK)
        error="firmware flash write or verification failed; slot may need re-upload";
done:
    free(data);
    if (net_gate) net_printer_maintenance_end();
    if (usb_gate) usb_printer_maintenance_end();
    download_state(error?"failed":"cached",error);
    if (error) retry_after_failure(gen);
    else {
        portENTER_CRITICAL(&s_status_mux);
        if (gen==s_attach_generation) {
            s_auto_attempts=0;
            s_next_attempt_us=0; // The next tick can deliver the new cache immediately.
        }
        portEXIT_CRITICAL(&s_status_mux);
    }
    atomic_store(&s_owner,PFW_IDLE);
    vTaskDelete(NULL);
}
static void fw_upload_task(void *arg)
{
    (void)arg;
    const esp_partition_t *part=find_slot();
    pfw_header_t hdr;
    uint8_t digest[32];
    bool begun=false;
    uint8_t *buf=NULL;
    uint32_t gen=s_scheduled_generation;
    esp_err_t err=ESP_ERR_INVALID_STATE;
    if (!load_valid_header(part,&hdr,digest)) {
        set_upload_state("failed","invalid firmware slot"); goto done;
    }
    const char *reason=printer_fw_payload_error(hdr.vid,hdr.pid,hdr.length,digest);
    if (reason) { set_upload_state("failed",reason); goto done; }
    usb_printer_info_t info;
    if (!attachment_matches(gen,hdr.vid,hdr.pid) || !usb_printer_get_info(&info) ||
        !printer_fw_needs_upload(info.vid,info.pid,info.device_id)) {
        set_upload_state("failed","USB attachment changed or no longer needs firmware"); goto done;
    }
    set_upload_state("uploading","");
    err=usb_printer_raw_job_begin(15000);
    if (err!=ESP_OK) { set_upload_state("failed",esp_err_to_name(err)); goto done; }
    begun=true;
    // Raw-job acquisition may block. Never trust the pre-acquisition identity.
    if (!attachment_matches(gen,hdr.vid,hdr.pid)) { err=ESP_ERR_INVALID_STATE; goto transfer_done; }
    buf=malloc(PFW_SECTOR_SIZE);
    if (!buf) { err=ESP_ERR_NO_MEM; goto transfer_done; }
    ESP_LOGI(TAG,"uploading %lu-byte reviewed firmware to %04x:%04x",(unsigned long)hdr.length,hdr.vid,hdr.pid);
    for (size_t pos=0;pos<hdr.length && err==ESP_OK;) {
        size_t n=hdr.length-pos;
        if (n>PFW_SECTOR_SIZE) n=PFW_SECTOR_SIZE;
        if (!attachment_matches(gen,hdr.vid,hdr.pid)) { err=ESP_ERR_INVALID_STATE; break; }
        err=esp_partition_read(part,sizeof hdr+pos,buf,n);
        // A disconnect can happen during the flash read as well as before it.
        if (err==ESP_OK && !attachment_matches(gen,hdr.vid,hdr.pid)) err=ESP_ERR_INVALID_STATE;
        // The USB job pins its device; job_check also rejects a concurrent disconnect.
        if (err==ESP_OK) err=usb_printer_write(buf,n);
        pos+=n;
    }
    if (err==ESP_OK && !attachment_matches(gen,hdr.vid,hdr.pid)) err=ESP_ERR_INVALID_STATE;
    if (err==ESP_OK) err=usb_printer_flush();
    if (err==ESP_OK && !attachment_matches(gen,hdr.vid,hdr.pid)) err=ESP_ERR_INVALID_STATE;
transfer_done:
    if (begun) {
        // job_end otherwise flushes buffered data, even after a local read/identity failure.
        if (err!=ESP_OK) usb_printer_cancel();
        usb_printer_job_end(err!=ESP_OK && attachment_matches(gen,hdr.vid,hdr.pid));
    }
    if (err==ESP_OK && !attachment_matches(gen,hdr.vid,hdr.pid)) err=ESP_ERR_INVALID_STATE;
    if (err==ESP_OK) {
        portENTER_CRITICAL(&s_status_mux);
        if (gen==s_attach_generation) { s_uploaded_vid=hdr.vid; s_uploaded_pid=hdr.pid; }
        else err=ESP_ERR_INVALID_STATE;
        portEXIT_CRITICAL(&s_status_mux);
    }
    set_upload_state(err==ESP_OK?"ok":"failed",err==ESP_OK?"":esp_err_to_name(err));
    events_poke();
done:
    free(buf);
    if (err!=ESP_OK) retry_after_failure(gen);
    atomic_store(&s_owner,PFW_IDLE);
    vTaskDelete(NULL);
}
void printer_fw_maybe_upload_async(const usb_printer_info_t *info)
{
    if (!info || !printer_fw_needs_upload(info->vid,info->pid,info->device_id) ||
        !printer_fw_profile(info->vid,info->pid) || system_busy() || !claim(PFW_USB)) return;
    uint32_t gen=attach_generation();
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&s_status_mux);
    bool allowed=s_auto_attempts<3 && now>=s_next_attempt_us;
    portEXIT_CRITICAL(&s_status_mux);
    if (!allowed) { atomic_store(&s_owner,PFW_IDLE); return; }
    pfw_header_t hdr;
    uint8_t digest[32];
    bool valid=load_valid_header(find_slot(),&hdr,digest);
    bool cached=valid && !printer_fw_payload_error(hdr.vid,hdr.pid,hdr.length,digest) &&
                hdr.vid==info->vid && hdr.pid==info->pid;
    bool fetch=!cached && atomic_load(&s_auto_enabled) && wifi_connected();
    if ((!cached && !fetch) || !attachment_matches(gen,info->vid,info->pid)) {
        atomic_store(&s_owner,PFW_IDLE); return;
    }
    s_scheduled_generation=gen;
    s_scheduled_pid=info->pid;
    portENTER_CRITICAL(&s_status_mux);
    s_auto_attempts++;
    s_next_attempt_us=now+PFW_RETRY_US;
    if (fetch) { s_download_received=0;s_download_total=printer_fw_profile(info->vid,info->pid)->length; }
    portEXIT_CRITICAL(&s_status_mux);
    if (fetch) { atomic_store(&s_owner,PFW_FETCH); download_state("queued",NULL); }
    if (xTaskCreatePinnedToCore(fetch?fw_download_task:fw_upload_task,fetch?"fw_download":"fw_upload",
                                fetch?6144:4096,NULL,4,NULL,1)!=pdPASS) {
        if (fetch) download_state("failed","cannot spawn download task");
        else set_upload_state("failed","cannot spawn upload task");
        atomic_store(&s_owner,PFW_IDLE);
    }
}
void printer_fw_poll(void)
{
    usb_printer_info_t info;
    if (usb_printer_get_info(&info)) printer_fw_maybe_upload_async(&info);
}
static void fw_supervisor(void *arg)
{
    (void)arg;
    for (;;) { printer_fw_poll(); vTaskDelay(pdMS_TO_TICKS(2000)); }
}
void printer_fw_start(void)
{
    atomic_store(&s_auto_enabled,printer_fw_auto_load());
    if (xTaskCreatePinnedToCore(fw_supervisor,"fw_supervisor",4096,NULL,2,NULL,1)!=pdPASS)
        download_state("failed","cannot spawn firmware supervisor");
}
static void send_json(airprint_http_t *h,const char *status,const char *body)
{
    airprint_http_send_ex(h,status,"application/json","Cache-Control: no-store\r\n",body,strlen(body));
}
static void build_status_json(char *buf,size_t n)
{
    const esp_partition_t *part=find_slot();
    pfw_header_t hdr={0};
    uint8_t digest[32];
    bool stored=false;
    const char *reason="";
    bool locked=claim(PFW_STATUS);
    if (locked) {
        stored=load_valid_header(part,&hdr,digest);
        if (stored) reason=printer_fw_payload_error(hdr.vid,hdr.pid,hdr.length,digest);
        atomic_store(&s_owner,PFW_IDLE);
    }
    const printer_fw_profile_t *profile=stored?printer_fw_profile(hdr.vid,hdr.pid):NULL;
    usb_printer_info_t info;
    bool needs=usb_printer_get_info(&info) && printer_fw_needs_upload(info.vid,info.pid,info.device_id);
    char last_up[16],last_err[96],dl_state[16],dl_error[96];
    size_t received,total;
    unsigned attempts;
    taskENTER_CRITICAL(&s_status_mux);
    snprintf(last_up,sizeof last_up,"%s",s_last_upload);
    snprintf(last_err,sizeof last_err,"%s",s_last_error);
    snprintf(dl_state,sizeof dl_state,"%s",s_download_state);
    snprintf(dl_error,sizeof dl_error,"%s",s_download_error);
    received=s_download_received;total=s_download_total;attempts=s_auto_attempts;
    taskEXIT_CRITICAL(&s_status_mux);
    size_t p=0;
#define PUT(...) (p+=(size_t)snprintf(buf+(p<n?p:n),p<n?n-p:0,__VA_ARGS__))
#define STR(s) (p=events_json_str(buf,p,n,(s)))
    PUT("{\"supported\":%s,\"stored\":%s,\"busy\":%s,\"vid\":%u,\"pid\":%u,\"name\":",part?"true":"false",stored?"true":"false",locked?"false":"true",stored?hdr.vid:0,stored?hdr.pid:0);
    STR(stored?hdr.name:"");
    PUT(",\"size\":%lu,\"crc32\":\"%08lx\",\"eligible\":%s,\"model\":",stored?(unsigned long)hdr.length:0ul,stored?(unsigned long)hdr.crc32:0ul,stored && !reason?"true":"false");
    STR(profile?profile->model:"");
    PUT(",\"blocked_reason\":"); STR(reason?reason:"");
    PUT(",\"usb_needs_fw\":%s,\"last_upload\":",needs?"true":"false");STR(last_up);
    PUT(",\"last_error\":");STR(last_err);
    PUT(",\"auto_enabled\":%s,\"auto_attempts\":%u,\"download_received\":%lu,\"download_total\":%lu,\"download_state\":",atomic_load(&s_auto_enabled)?"true":"false",attempts,(unsigned long)received,(unsigned long)total);
    STR(dl_state);PUT(",\"download_error\":");STR(dl_error);PUT("}");
#undef PUT
#undef STR
}
static bool authorized_write(airprint_http_t *h)
{
    if (!LAN_TOKEN[0] || airprint_token_matches(LAN_TOKEN, airprint_http_auth_token(h)))
        return true;
    airprint_http_send_ex(h, "401 Unauthorized", "application/json",
                          "WWW-Authenticate: Bearer realm=\"ESPPrint\"\r\nCache-Control: no-store\r\n",
                          "{\"error\":\"unauthorized\"}", 24);
    return false;
}


static bool system_busy(void)
{
    return web_ota_busy() || usb_printer_job_active() || net_printer_job_active() || scan_service_active();
}
// Manual POST cleanup is called only after BOTH maintenance gates are acquired.
static void manual_upload_end(void)
{
    net_printer_maintenance_end();
    usb_printer_maintenance_end();
    atomic_store(&s_owner,PFW_IDLE);
}
static void post_error(airprint_http_t *h,const char *status,const char *json)
{
    manual_upload_end();
    send_json(h,status,json);
}
static void handle_post(airprint_http_t *h,const char *path)
{
    if (!authorized_write(h)) return;
    uint16_t pid;
    char name[48];
    if (!printer_fw_parse_pid(path,&pid)) {
        send_json(h,"400 Bad Request","{\"error\":\"select an explicit reviewed printer model (1018 or 1020)\"}"); return;
    }
    int name_result=printer_fw_query(path,"name",name,sizeof name);
    if (name_result<0) { send_json(h,"400 Bad Request","{\"error\":\"invalid firmware name\"}"); return; }
    if (!name_result || !name[0]) snprintf(name,sizeof name,"user-firmware.dl");
    const esp_partition_t *part=find_slot();
    if (!part || part->size<sizeof(pfw_header_t)+PFW_MIN_BYTES) {
        send_json(h,"503 Service Unavailable","{\"error\":\"printer firmware partition unavailable\"}"); return;
    }
    if (system_busy() || !claim(PFW_FLASH)) { send_json(h,"409 Conflict","{\"error\":\"printer busy\"}"); return; }
    bool usb_gate=usb_printer_maintenance_begin();
    bool net_gate=usb_gate && net_printer_maintenance_begin();
    if (!net_gate) {
        if (usb_gate) usb_printer_maintenance_end();
        atomic_store(&s_owner,PFW_IDLE);
        send_json(h,"409 Conflict","{\"error\":\"printer busy\"}"); return;
    }
    // Close admission races with scan/OTA state changes while taking the gates.
    if (system_busy()) { post_error(h,"409 Conflict","{\"error\":\"printer busy\"}"); return; }
    int64_t total=airprint_http_body_length(h);
    const printer_fw_profile_t *profile=printer_fw_profile(0x03f0,pid);
    if (total!=(int64_t)profile->length || total>(int64_t)(part->size-sizeof(pfw_header_t))) {
        post_error(h,"400 Bad Request","{\"error\":\"firmware length does not match selected model\"}"); return;
    }
    size_t padded=((size_t)total+3u)&~3u;
    uint8_t *data=heap_caps_malloc(padded,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (!data) data=heap_caps_malloc(padded,MALLOC_CAP_8BIT);
    if (!data) { post_error(h,"503 Service Unavailable","{\"error\":\"out of memory; old firmware preserved\"}"); return; }
    size_t got=0;
    int64_t deadline=esp_timer_get_time()+PFW_UPLOAD_TIMEOUT_US;
    esp_err_t err=ESP_OK;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool hash_ok=mbedtls_sha256_starts(&sha,0)==0;
    uint32_t crc=0;
    while (hash_ok && got<(size_t)total && esp_timer_get_time()<deadline) {
        size_t want=(size_t)total-got;
        if (want>PFW_SECTOR_SIZE) want=PFW_SECTOR_SIZE;
        int n=airprint_http_read_some(h,data+got,want);
        if (esp_timer_get_time()>=deadline) break;
        if (n<=0 || (size_t)n>want) { err=ESP_ERR_INVALID_SIZE; break; }
        crc=crc32_update(crc,data+got,(size_t)n);
        hash_ok=mbedtls_sha256_update(&sha,data+got,(size_t)n)==0;
        got+=(size_t)n;
    }
    uint8_t digest[32];
    if (hash_ok) hash_ok=mbedtls_sha256_finish(&sha,digest)==0;
    mbedtls_sha256_free(&sha);
    if (esp_timer_get_time()>=deadline) {
        free(data);
        post_error(h,"408 Request Timeout","{\"error\":\"upload timed out; old firmware preserved\"}"); return;
    }
    const char *reason=hash_ok?printer_fw_payload_error(0x03f0,pid,got,digest):"SHA-256 computation failed";
    if (err!=ESP_OK || got!=(size_t)total || reason) {
        free(data);
        post_error(h,"400 Bad Request","{\"error\":\"incomplete or unreviewed firmware for selected model; old firmware preserved\"}"); return;
    }
    for (size_t i=(size_t)total;i<padded;i++) data[i]=0xff;
    // Blocking reads and hash finalization can consume the remaining receive budget.
    // Once flash replacement starts it must finish, not be interrupted by this deadline.
    if (esp_timer_get_time()>=deadline) {
        free(data);
        post_error(h,"408 Request Timeout","{\"error\":\"upload timed out; old firmware preserved\"}"); return;
    }
    err=commit_payload(part,pid,data,(size_t)total,name,crc,digest,NULL,NULL);
    free(data);
    if (err!=ESP_OK) {
        post_error(h,"500 Internal Server Error","{\"error\":\"firmware flash write or verification failed; slot may need re-upload\"}"); return;
    }
    set_upload_state("idle","");
    download_state("idle",NULL);
    portENTER_CRITICAL(&s_status_mux);
    s_auto_attempts=0;s_next_attempt_us=0;s_download_received=s_download_total=0;
    portEXIT_CRITICAL(&s_status_mux);
    manual_upload_end();
    char resp[1536];
    build_status_json(resp,sizeof resp);
    send_json(h,"200 OK",resp);
    usb_printer_info_t info;
    if (usb_printer_get_info(&info)) printer_fw_maybe_upload_async(&info);
}
static void handle_delete(airprint_http_t *h)
{
    if (!authorized_write(h)) return;
    const esp_partition_t *part=find_slot();
    if (!part) { send_json(h,"503 Service Unavailable","{\"error\":\"printer firmware partition unavailable\"}"); return; }
    if (system_busy() || !claim(PFW_FLASH)) { send_json(h,"409 Conflict","{\"error\":\"printer busy\"}"); return; }
    esp_err_t err=esp_partition_erase_range(part,0,PFW_SECTOR_SIZE);
    if (err==ESP_OK) set_upload_state("idle","");
    atomic_store(&s_owner,PFW_IDLE);
    if (err!=ESP_OK) { send_json(h,"500 Internal Server Error","{\"error\":\"erase failed\"}"); return; }
    char resp[1536];build_status_json(resp,sizeof resp);send_json(h,"200 OK",resp);
}
static void handle_auto_control(airprint_http_t *h,const char *path,bool retry)
{
    if (!authorized_write(h)) return;
    if (airprint_http_body_length(h)!=0) { send_json(h,"400 Bad Request","{\"error\":\"expected empty control body\"}"); return; }
    bool enabled=false;
    if (!retry) {
        char value[2];
        if (printer_fw_query(path,"enabled",value,sizeof value)!=1 || (strcmp(value,"0") && strcmp(value,"1"))) {
            send_json(h,"400 Bad Request","{\"error\":\"enabled must be 0 or 1 exactly once\"}"); return;
        }
        enabled=value[0]=='1';
    }
    if (atomic_flag_test_and_set(&s_consent_owner)) { send_json(h,"409 Conflict","{\"error\":\"printer busy\"}"); return; }
    usb_printer_info_t info;
    bool can_retry=atomic_load(&s_auto_enabled) && usb_printer_get_info(&info) &&
                   printer_fw_profile(info.vid,info.pid) && printer_fw_needs_upload(info.vid,info.pid,info.device_id);
    bool exclusive=retry || enabled;
    if ((retry && !can_retry) || (exclusive && (system_busy() || !claim(PFW_STATUS)))) {
        atomic_flag_clear(&s_consent_owner);
        send_json(h,"409 Conflict","{\"error\":\"printer busy or automatic firmware unavailable\"}"); return;
    }
    if (!retry && !printer_fw_auto_save(enabled)) {
        if (exclusive) atomic_store(&s_owner,PFW_IDLE);
        atomic_flag_clear(&s_consent_owner);
        send_json(h,"500 Internal Server Error","{\"error\":\"automatic firmware setting save failed\"}"); return;
    }
    if (!retry) atomic_store(&s_auto_enabled,enabled);
    portENTER_CRITICAL(&s_status_mux);
    if (exclusive) { s_auto_attempts=0;s_next_attempt_us=0; }
    portEXIT_CRITICAL(&s_status_mux);
    if (exclusive) atomic_store(&s_owner,PFW_IDLE);
    atomic_flag_clear(&s_consent_owner);
    char resp[1536];build_status_json(resp,sizeof resp);
    send_json(h,retry?"202 Accepted":"200 OK",resp);
    printer_fw_poll();
}
bool printer_fw_http(airprint_http_t *h,const char *method,const char *path)
{
    size_t plen=strcspn(path,"?#");
    bool auto_control=plen==20 && !strncmp(path,"/api/printer-fw/auto",20);
    bool retry=plen==21 && !strncmp(path,"/api/printer-fw/retry",21);
    if (auto_control || retry) {
        if (!strcmp(method,"POST")) handle_auto_control(h,path,retry);
        else airprint_http_send_ex(h,"405 Method Not Allowed","text/plain","Allow: POST\r\n","",0);
        return true;
    }
    if (plen!=15 || strncmp(path,"/api/printer-fw",15)) return false;
    if (!strcmp(method,"GET") || !strcmp(method,"HEAD")) { char resp[1536];build_status_json(resp,sizeof resp);send_json(h,"200 OK",resp); }
    else if (!strcmp(method,"POST")) handle_post(h,path);
    else if (!strcmp(method,"DELETE")) handle_delete(h);
    else airprint_http_send_ex(h,"405 Method Not Allowed","text/plain","Allow: GET, HEAD, POST, DELETE\r\n","",0);
    return true;
}
