// User-provided HP printer RAM firmware, never an ESP32 OTA payload.
// Only reviewed model/length/SHA-256 combinations can reach USB.
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "printer_fw_policy.h"
#ifdef PRINTER_FW_HOST_TEST
#include "printer_fw_test_platform.h"
#else
#include "printer_fw_store.h"
#include "events.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "mbedtls/sha256.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "local_config.h"
#include "printer_target.h"
#include "scan_service.h"
#include "web_ota.h"
#endif
#ifndef LAN_TOKEN
#define LAN_TOKEN ""
#endif
static const char *TAG = "printer_fw";
#define PFW_MAGIC 0x50465731u
#define PFW_SUBTYPE 0x80
#define PFW_SECTOR_SIZE 4096u
#define PFW_MIN_BYTES 1024u
#define PFW_BANK_SIZE 0x40000u
#define PFW_BANK_DATA (PFW_BANK_SIZE - PFW_SECTOR_SIZE)
#define PFW_COMMIT_MAGIC 0x50464332u
#define PFW_COMMIT_IMAGE 1u
#define PFW_COMMIT_DELETE 2u
#define PFW_UPLOAD_TIMEOUT_US (45 * INT64_C(1000000))
typedef struct {
    uint32_t magic;
    uint16_t vid, pid;
    uint32_t length, crc32;
    char name[48];
} pfw_header_t;
_Static_assert(sizeof(pfw_header_t)==64, "PFW1 layout must remain unchanged");
// Only the final marker publishes the inactive bank. A delete is a tombstone,
// not two independent erases which could resurrect the other bank on reboot.
typedef struct {
    uint64_t sequence;
    uint32_t magic, kind, header_crc, checksum;
} pfw_commit_t;
_Static_assert(sizeof(pfw_commit_t)==24, "PFW2 marker layout");
typedef struct { size_t base, limit; uint64_t sequence; uint32_t header_crc; bool image; } pfw_bank_t;
enum { PFW_IDLE, PFW_FLASH, PFW_USB, PFW_STATUS };
#define PFW_RETRY_US (60 * INT64_C(1000000))
static unsigned s_auto_attempts;
static int64_t s_next_attempt_us;
static bool system_busy(void);
static atomic_int s_owner;
static portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_last_upload[24] = "idle";
static char s_last_error[96] = "";
static bool s_write_attempted;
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
bool printer_fw_coldboot_model(uint16_t vid, uint16_t pid)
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

void printer_fw_on_disconnect(void)
{
    portENTER_CRITICAL(&s_status_mux);
    s_attach_generation++;
    s_auto_attempts=0;
    s_next_attempt_us=0;
    s_write_attempted = false;
    s_last_upload[0]=s_last_error[0]=0;
    portEXIT_CRITICAL(&s_status_mux);
}

bool printer_fw_needs_upload(uint16_t vid, uint16_t pid, const char *device_id)
{
    if (!printer_fw_coldboot_model(vid, pid)) return false;
    for (const char *field = device_id; field && *field;) {
        while (*field == ' ' || *field == '\t') field++;
        size_t n = strcspn(field, ";");
        if (n >= 6 && !strncasecmp(field, "FWVER:", 6)) {
            size_t first = 6;
            while (first < n && (field[first] == ' ' || field[first] == '\t')) first++;
            while (n > first && (field[n-1] == ' ' || field[n-1] == '\t')) n--;
            if (n == first) return true;
            for (size_t k = first; k < n; ++k) {
                unsigned char c = (unsigned char)field[k];
                if (c <= 0x20 || c >= 0x7f) return true;
            }
            return false;
        }
        field += n;
        if (*field) field++;
    }
    return true;
}

bool printer_fw_ready_for_jobs(void)
{
    usb_printer_info_t info;
    return usb_printer_get_info(&info) && (!printer_fw_profile(info.vid,info.pid) ||
           !printer_fw_needs_upload(info.vid,info.pid,info.device_id));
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

static void set_upload_state_for(uint32_t gen, const char *st, const char *err)
{
    taskENTER_CRITICAL(&s_status_mux);
    if (gen==s_attach_generation) {
        snprintf(s_last_upload, sizeof(s_last_upload), "%s", st ? st : "idle");
        snprintf(s_last_error, sizeof(s_last_error), "%s", err ? err : "");
    }
    taskEXIT_CRITICAL(&s_status_mux);
}


static void set_upload_state(const char *st,const char *err)
{
    set_upload_state_for(attach_generation(),st,err);
}

// Caller owns the slot for the entire read. Integrity and admission are separate:
// CRC-valid legacy wildcard records remain visible but are never eligible.
static bool load_valid_bank(const esp_partition_t *part, const pfw_bank_t *bank, pfw_header_t *hdr, uint8_t digest[32])
{
    if (!bank->image || bank->limit < sizeof(*hdr)+PFW_MIN_BYTES) return false;
    pfw_header_t h;
    if (esp_partition_read(part,bank->base,&h,sizeof h)!=ESP_OK || h.magic!=PFW_MAGIC ||
        (bank->sequence && crc32_update(0,(const uint8_t *)&h,sizeof h)!=bank->header_crc) ||
        h.length<PFW_MIN_BYTES || h.length>bank->limit-sizeof h) return false;
    uint8_t *buf=malloc(PFW_SECTOR_SIZE);
    if (!buf) return false;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool ok=mbedtls_sha256_starts(&sha,0)==0;
    uint32_t crc=0;
    for (size_t pos=0;ok && pos<h.length;) {
        size_t n=h.length-pos;
        if (n>PFW_SECTOR_SIZE) n=PFW_SECTOR_SIZE;
        ok=esp_partition_read(part,bank->base+sizeof h+pos,buf,n)==ESP_OK;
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
static bool slot_available(const esp_partition_t *part)
{
    return part && part->size >= 2 * PFW_BANK_SIZE;
}

// Only a valid published marker outranks legacy PFW1 at offset zero.
static bool select_bank(const esp_partition_t *part, pfw_bank_t *bank)
{
    if (!slot_available(part)) return false;
    *bank=(pfw_bank_t){.limit=part->size,.image=true};
    for (size_t base=0;base<2*PFW_BANK_SIZE;base+=PFW_BANK_SIZE) {
        pfw_commit_t m;
        if (esp_partition_read(part,base+PFW_BANK_DATA,&m,sizeof m)!=ESP_OK) return false;
        if (m.magic!=PFW_COMMIT_MAGIC || !m.sequence ||
            (m.kind!=PFW_COMMIT_IMAGE && m.kind!=PFW_COMMIT_DELETE) ||
            m.checksum!=crc32_update(0,(const uint8_t *)&m,offsetof(pfw_commit_t,checksum))) continue;
        if (m.sequence==bank->sequence) return false;
        if (m.sequence>bank->sequence)
            *bank=(pfw_bank_t){base,PFW_BANK_DATA,m.sequence,m.header_crc,m.kind==PFW_COMMIT_IMAGE};
    }
    return true;
}

static bool load_valid_header(const esp_partition_t *part,pfw_bank_t *bank,pfw_header_t *hdr,uint8_t digest[32])
{
    return select_bank(part,bank) && load_valid_bank(part,bank,hdr,digest);
}

static bool replacement_bank(const esp_partition_t *part,pfw_bank_t *next)
{
    pfw_bank_t old;
    if (!select_bank(part,&old) || old.sequence==UINT64_MAX) return false;
    if (!old.sequence) {
        // The old firmware could write a legacy record crossing the midpoint.
        // Do not destroy it to migrate; the user can explicitly clear it first.
        pfw_header_t h;
        if (esp_partition_read(part,0,&h,sizeof h)!=ESP_OK ||
            (h.magic==PFW_MAGIC && h.length>PFW_BANK_SIZE-sizeof h)) return false;
    }
    *next=(pfw_bank_t){.base=old.base?0:PFW_BANK_SIZE,.limit=PFW_BANK_DATA,.sequence=old.sequence+1,.image=true};
    return true;
}

static esp_err_t publish_bank(const esp_partition_t *part,const pfw_bank_t *bank,uint32_t kind,uint32_t header_crc)
{
    pfw_commit_t m={.sequence=bank->sequence,.magic=PFW_COMMIT_MAGIC,.kind=kind,.header_crc=header_crc};
    m.checksum=crc32_update(0,(const uint8_t *)&m,offsetof(pfw_commit_t,checksum));
    size_t addr=bank->base+PFW_BANK_DATA;
    esp_err_t err=esp_partition_write(part,addr,&m,sizeof m);
    pfw_commit_t actual;
    if (esp_partition_read(part,addr,&actual,sizeof actual)==ESP_OK && !memcmp(&m,&actual,sizeof m)) return ESP_OK;
    return err==ESP_OK?ESP_ERR_INVALID_STATE:err;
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
    pfw_bank_t dst;
    if (printer_fw_payload_error(0x03f0,pid,length,digest) ||
        !replacement_bank(part,&dst) || length>dst.limit-sizeof(pfw_header_t) ||
        (guard && !guard(arg))) return ESP_ERR_INVALID_STATE;
    size_t padded=(length+3u)&~3u;
    for (size_t i=length;i<padded;i++) data[i]=0xff;
    size_t erase_len=(sizeof(pfw_header_t)+padded+PFW_SECTOR_SIZE-1u)&~(PFW_SECTOR_SIZE-1u);
    esp_err_t err=esp_partition_erase_range(part,dst.base+PFW_BANK_DATA,PFW_SECTOR_SIZE);
    if (err==ESP_OK) err=esp_partition_erase_range(part,dst.base,erase_len);
    for (size_t pos=0;err==ESP_OK && pos<padded;) {
        if (guard && !guard(arg)) return ESP_ERR_INVALID_STATE;
        size_t n=padded-pos;
        if (n>PFW_SECTOR_SIZE) n=PFW_SECTOR_SIZE;
        err=esp_partition_write(part,dst.base+sizeof(pfw_header_t)+pos,data+pos,n);
        pos+=n;
    }
    if (err!=ESP_OK || (guard && !guard(arg))) return err!=ESP_OK?err:ESP_ERR_INVALID_STATE;
    pfw_header_t hdr={.magic=PFW_MAGIC,.vid=0x03f0,.pid=pid,.length=(uint32_t)length,.crc32=crc};
    snprintf(hdr.name,sizeof hdr.name,"%s",name);
    err=esp_partition_write(part,dst.base,&hdr,sizeof hdr);
    if (err!=ESP_OK) return err;
    pfw_header_t readback;
    uint8_t actual[32];
    dst.header_crc=crc32_update(0,(const uint8_t *)&hdr,sizeof hdr);
    if (!load_valid_bank(part,&dst,&readback,actual) ||
        printer_fw_payload_error(readback.vid,readback.pid,readback.length,actual) ||
        (guard && !guard(arg))) return ESP_ERR_INVALID_STATE;
    return publish_bank(part,&dst,PFW_COMMIT_IMAGE,dst.header_crc);
}

static void fw_upload_task(void *arg)
{
    (void)arg;
    const esp_partition_t *part=find_slot();
    pfw_header_t hdr;
    uint8_t digest[32];
    bool begun=false, ambiguous_delivery=false;
    uint8_t *buf=NULL;
    uint32_t gen=s_scheduled_generation;
    esp_err_t err=ESP_ERR_INVALID_STATE;
    pfw_bank_t bank;
    if (!load_valid_header(part,&bank,&hdr,digest)) {
        set_upload_state_for(gen,"failed","invalid firmware slot"); goto done;
    }
    const char *reason=printer_fw_payload_error(hdr.vid,hdr.pid,hdr.length,digest);
    if (reason) { set_upload_state_for(gen,"failed",reason); goto done; }
    usb_printer_info_t info;
    if (!attachment_matches(gen,hdr.vid,hdr.pid) || !usb_printer_get_info(&info) ||
        !printer_fw_needs_upload(info.vid,info.pid,info.device_id)) {
        set_upload_state_for(gen,"failed","USB attachment changed or no longer needs firmware"); goto done;
    }
    set_upload_state_for(gen,"queued", "");
    err=usb_printer_firmware_begin(15000);
    if (err!=ESP_OK) { set_upload_state_for(gen,"failed","firmware USB queue unavailable or timed out"); goto done; }
    begun=true;
    // Raw-job acquisition may block. Never trust the pre-acquisition identity.
    if (!attachment_matches(gen,hdr.vid,hdr.pid) || !usb_printer_get_info(&info) ||
        !printer_fw_needs_upload(info.vid,info.pid,info.device_id)) {
        err=ESP_ERR_INVALID_STATE; goto transfer_done;
    }
    // An unreadable ID is not evidence that the current device is cold.
    if (usb_printer_refresh_device_id()!=ESP_OK || !attachment_matches(gen,hdr.vid,hdr.pid) ||
        !usb_printer_get_info(&info)) {
        err=ESP_ERR_INVALID_STATE;
        set_upload_state_for(gen,"failed","cannot confirm USB printer ID before firmware delivery");
        goto release;
    }
    if (!printer_fw_needs_upload(info.vid,info.pid,info.device_id)) goto transfer_done;
    buf=malloc(PFW_SECTOR_SIZE);
    if (!buf) { err=ESP_ERR_NO_MEM; goto transfer_done; }
    set_upload_state_for(gen,"uploading", "");
    ESP_LOGI(TAG,"uploading %lu-byte reviewed firmware to %04x:%04x",(unsigned long)hdr.length,hdr.vid,hdr.pid);
    for (size_t pos=0;pos<hdr.length && err==ESP_OK;) {
        size_t n=hdr.length-pos;
        if (n>PFW_SECTOR_SIZE) n=PFW_SECTOR_SIZE;
        if (!attachment_matches(gen,hdr.vid,hdr.pid)) { err=ESP_ERR_INVALID_STATE; break; }
        err=esp_partition_read(part,bank.base+sizeof hdr+pos,buf,n);
        // A disconnect can happen during the flash read as well as before it.
        if (err==ESP_OK && !attachment_matches(gen,hdr.vid,hdr.pid)) err=ESP_ERR_INVALID_STATE;
        // The USB job pins its device; job_check also rejects a concurrent disconnect.
        if (err==ESP_OK) {
            // Once a write is attempted, the printer may have consumed a prefix
            // even when the host reports an error; never resend it automatically.
            portENTER_CRITICAL(&s_status_mux);
            bool current=gen==s_attach_generation;
            if (current) s_write_attempted=ambiguous_delivery=true;
            portEXIT_CRITICAL(&s_status_mux);
            err=current?usb_printer_write(buf,n):ESP_ERR_INVALID_STATE;
        }
        pos+=n;
    }
    if (err==ESP_OK && !attachment_matches(gen,hdr.vid,hdr.pid)) err=ESP_ERR_INVALID_STATE;
    if (err==ESP_OK) err=usb_printer_flush();
    if (err==ESP_OK && !attachment_matches(gen,hdr.vid,hdr.pid)) err=ESP_ERR_INVALID_STATE;
transfer_done:
    if (begun) {
        // Probe read-only IEEE 1284 firmware evidence while the job still pins the attachment.
        if (err==ESP_OK && ambiguous_delivery) {
            set_upload_state_for(gen,"checking", "");
            for (unsigned attempt=0; attempt<8; ++attempt) {
                if (attempt) vTaskDelay(pdMS_TO_TICKS(500));
                if (!attachment_matches(gen,hdr.vid,hdr.pid) || !usb_printer_job_ready()) {
                    err=ESP_ERR_INVALID_STATE;
                    break;
                }
                if (usb_printer_refresh_device_id()==ESP_OK && printer_fw_ready_for_jobs()) break;
            }
        }
        // job_end otherwise flushes buffered data, even after a local read/identity failure.
        if (err!=ESP_OK) usb_printer_cancel();
        usb_printer_job_end(false); // Do not reset a printer that may have loaded all or part of its RAM firmware.
    }
    if (err==ESP_OK && !attachment_matches(gen,hdr.vid,hdr.pid)) err=ESP_ERR_INVALID_STATE;
    bool ready=err==ESP_OK && printer_fw_ready_for_jobs();
    const char *failure = err!=ESP_OK ? (ambiguous_delivery ? "USB delivery interrupted; not retried automatically" : esp_err_to_name(err)) : "";
    set_upload_state_for(gen,err!=ESP_OK?"failed":ready?"ready":"sent_unconfirmed",
                     err!=ESP_OK?failure:ready?"":"firmware sent; printer readiness not confirmed");
    goto done;
release:
    usb_printer_cancel();
    usb_printer_job_end(false);
done:
    events_poke();
    free(buf);
    if (err!=ESP_OK && !ambiguous_delivery) retry_after_failure(gen);
    atomic_store(&s_owner,PFW_IDLE);
    vTaskDelete(NULL);
}
static void printer_fw_maybe_upload_async(const usb_printer_info_t *info)
{
    if (!info || !printer_fw_needs_upload(info->vid,info->pid,info->device_id) ||
        !printer_fw_profile(info->vid,info->pid) || !claim(PFW_USB)) return;
    uint32_t gen=attach_generation();
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&s_status_mux);
    bool allowed=!s_write_attempted && s_auto_attempts<3 && now>=s_next_attempt_us;
    portEXIT_CRITICAL(&s_status_mux);
    if (!allowed) { atomic_store(&s_owner,PFW_IDLE); return; }
    pfw_header_t hdr;
    uint8_t digest[32];
    pfw_bank_t bank;
    bool valid=load_valid_header(find_slot(),&bank,&hdr,digest);
    bool cached=valid && !printer_fw_payload_error(hdr.vid,hdr.pid,hdr.length,digest) &&
                hdr.vid==info->vid && hdr.pid==info->pid;
    if (!cached || !attachment_matches(gen,info->vid,info->pid)) {
        atomic_store(&s_owner,PFW_IDLE); return;
    }
    s_scheduled_generation=gen;
    portENTER_CRITICAL(&s_status_mux);
    if (gen!=s_attach_generation) {
        portEXIT_CRITICAL(&s_status_mux);
        atomic_store(&s_owner,PFW_IDLE);
        return;
    }
    s_auto_attempts++;
    s_next_attempt_us=now+PFW_RETRY_US;
    portEXIT_CRITICAL(&s_status_mux);
    if (xTaskCreatePinnedToCore(fw_upload_task,"fw_upload",4096,NULL,4,NULL,1)!=pdPASS) {
        set_upload_state_for(gen,"failed","cannot spawn upload task");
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
    if (xTaskCreatePinnedToCore(fw_supervisor,"fw_supervisor",4096,NULL,2,NULL,1)!=pdPASS)
        set_upload_state("failed","cannot spawn firmware supervisor");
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
        pfw_bank_t bank;
        stored=load_valid_header(part,&bank,&hdr,digest);
        if (stored) reason=printer_fw_payload_error(hdr.vid,hdr.pid,hdr.length,digest);
        atomic_store(&s_owner,PFW_IDLE);
    }
    const printer_fw_profile_t *profile=stored?printer_fw_profile(hdr.vid,hdr.pid):NULL;
    usb_printer_info_t info;
    bool connected=usb_printer_get_info(&info);
    const printer_fw_profile_t *attached=connected?printer_fw_profile(info.vid,info.pid):NULL;
    bool needs=attached && printer_fw_needs_upload(info.vid,info.pid,info.device_id);
    char last_up[24],last_err[96];
    taskENTER_CRITICAL(&s_status_mux);
    snprintf(last_up,sizeof last_up,"%s",s_last_upload[0]?s_last_upload:"idle");
    snprintf(last_err,sizeof last_err,"%s",s_last_error);
    taskEXIT_CRITICAL(&s_status_mux);
    size_t p=0;
#define PUT(...) (p+=(size_t)snprintf(buf+(p<n?p:n),p<n?n-p:0,__VA_ARGS__))
#define STR(s) (p=events_json_str(buf,p,n,(s)))
    PUT("{\"supported\":%s,\"stored\":%s,\"busy\":%s,\"vid\":%u,\"pid\":%u,\"name\":",slot_available(part)?"true":"false",stored?"true":"false",locked?"false":"true",stored?hdr.vid:0,stored?hdr.pid:0);
    STR(stored?hdr.name:"");
    PUT(",\"dual_slot\":%s",slot_available(part)?"true":"false");
    PUT(",\"size\":%lu,\"crc32\":\"%08lx\",\"eligible\":%s,\"model\":",stored?(unsigned long)hdr.length:0ul,stored?(unsigned long)hdr.crc32:0ul,stored && !reason?"true":"false");
    STR(profile?profile->model:"");
    PUT(",\"blocked_reason\":"); STR(reason?reason:"");
    PUT(",\"connected_vid\":%u,\"connected_pid\":%u,\"connected_model\":",
        connected?(unsigned)info.vid:0u,connected?(unsigned)info.pid:0u);
    STR(attached?attached->model:"");
    PUT(",\"usb_needs_fw\":%s,\"last_upload\":",needs?"true":"false");STR(last_up);
    PUT(",\"last_error\":");STR(last_err);
    PUT("}");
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


#ifndef PRINTER_FW_HOST_TEST
static bool ota_confirmation_pending(void)
{
    const esp_partition_t *running=esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    return running && esp_ota_get_state_partition(running,&state)==ESP_OK && state==ESP_OTA_IMG_PENDING_VERIFY;
}
#endif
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
typedef struct { uint32_t generation; uint16_t pid; bool connected; } upload_binding_t;
static bool upload_attachment_current(void *arg)
{
    const upload_binding_t *b=arg;
    usb_printer_info_t info;
    if (b->connected) return attachment_matches(b->generation,0x03f0,b->pid);
    // An offline upload must stay offline for the duration of the write.
    if (b->generation!=attach_generation()) return false;
    return !usb_printer_get_info(&info) && b->generation==attach_generation();
}
static void handle_post(airprint_http_t *h,const char *path)
{
    if (!authorized_write(h)) return;
    if (ota_confirmation_pending()) {
        send_json(h,"409 Conflict","{\"error\":\"app update confirmation pending; firmware cache unchanged\"}"); return;
    }
    uint16_t pid;
    char name[48];
    if (!printer_fw_parse_pid(path,&pid)) {
        send_json(h,"400 Bad Request","{\"error\":\"select an explicit reviewed printer model (1018 or 1020)\"}"); return;
    }
    int name_result=printer_fw_query(path,"name",name,sizeof name);
    if (name_result<0) { send_json(h,"400 Bad Request","{\"error\":\"invalid firmware name\"}"); return; }
    if (!name_result || !name[0]) snprintf(name,sizeof name,"user-firmware.dl");
    const esp_partition_t *part=find_slot();
    if (!slot_available(part)) {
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
    usb_printer_info_t attached;
    upload_binding_t binding={.generation=attach_generation(),.pid=pid,.connected=usb_printer_get_info(&attached)};
    if (!upload_attachment_current(&binding)) {
        post_error(h,"409 Conflict","{\"error\":\"firmware model does not match connected USB printer\"}"); return;
    }
    pfw_bank_t next;
    if (!replacement_bank(part,&next)) {
        post_error(h,"409 Conflict","{\"error\":\"cannot prepare replacement bank; legacy firmware may exceed one bank\"}"); return;
    }
    int64_t total=airprint_http_body_length(h);
    const printer_fw_profile_t *profile=printer_fw_profile(0x03f0,pid);
    if (total!=(int64_t)profile->length || total>(int64_t)(PFW_BANK_DATA-sizeof(pfw_header_t))) {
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
    if (!upload_attachment_current(&binding)) {
        free(data);
        post_error(h,"409 Conflict","{\"error\":\"USB attachment changed during upload\"}"); return;
    }
    err=commit_payload(part,pid,data,(size_t)total,name,crc,digest,upload_attachment_current,&binding);
    free(data);
    if (err!=ESP_OK) {
        post_error(h,"500 Internal Server Error","{\"error\":\"firmware flash write or verification failed; previous committed record was not erased\"}"); return;
    }
    taskENTER_CRITICAL(&s_status_mux);
    if (!s_write_attempted) {
        strcpy(s_last_upload,"idle");
        s_last_error[0]=0;
        s_auto_attempts=0;
        s_next_attempt_us=0;
    }
    taskEXIT_CRITICAL(&s_status_mux);
    manual_upload_end();
    char resp[1536];
    build_status_json(resp,sizeof resp);
    send_json(h,"200 OK",resp);
    // The supervisor handles delivery on its next tick, with a fresh USB ID
    // and generation. The HTTP request changes only the exact-model cache.
}
static void handle_delete(airprint_http_t *h)
{
    if (!authorized_write(h)) return;
    if (ota_confirmation_pending()) {
        send_json(h,"409 Conflict","{\"error\":\"app update confirmation pending; firmware cache unchanged\"}"); return;
    }
    const esp_partition_t *part=find_slot();
    if (!slot_available(part)) { send_json(h,"503 Service Unavailable","{\"error\":\"printer firmware partition unavailable\"}"); return; }
    if (system_busy() || !claim(PFW_FLASH)) { send_json(h,"409 Conflict","{\"error\":\"printer busy\"}"); return; }
    bool usb_gate=usb_printer_maintenance_begin();
    bool net_gate=usb_gate && net_printer_maintenance_begin();
    if (!net_gate) {
        if (usb_gate) usb_printer_maintenance_end();
        atomic_store(&s_owner,PFW_IDLE);
        send_json(h,"409 Conflict","{\"error\":\"printer busy\"}"); return;
    }
    pfw_bank_t old;
    esp_err_t err=ESP_FAIL;
    if (!system_busy() && select_bank(part,&old) && old.sequence!=UINT64_MAX) {
        pfw_bank_t dst={.base=old.base?0:PFW_BANK_SIZE,.sequence=old.sequence+1};
        if (!old.sequence) {
            pfw_header_t h0;
            if (esp_partition_read(part,0,&h0,sizeof h0)!=ESP_OK) {
                post_error(h,"500 Internal Server Error","{\"error\":\"cannot read legacy firmware header\"}"); return;
            }
            if (h0.magic==PFW_MAGIC && h0.length>dst.base+PFW_BANK_DATA-sizeof h0) {
                post_error(h,"409 Conflict","{\"error\":\"legacy firmware overlaps delete marker; cache unchanged\"}"); return;
            }
        }
        err=esp_partition_erase_range(part,dst.base+PFW_BANK_DATA,PFW_SECTOR_SIZE);
        if (err==ESP_OK) err=publish_bank(part,&dst,PFW_COMMIT_DELETE,0);
    }
    // Clearing flash cannot unload RAM firmware or resolve an uncertain transfer.
    manual_upload_end();
    if (err!=ESP_OK) { send_json(h,"500 Internal Server Error","{\"error\":\"erase failed\"}"); return; }
    char resp[1536];build_status_json(resp,sizeof resp);send_json(h,"200 OK",resp);
}
bool printer_fw_http(airprint_http_t *h,const char *method,const char *path)
{
    size_t plen=strcspn(path,"?#");
    if ((plen==20 && !strncmp(path,"/api/printer-fw/auto",20)) ||
        (plen==21 && !strncmp(path,"/api/printer-fw/retry",21))) {
        send_json(h,"410 Gone","{\"error\":\"online firmware acquisition disabled; upload a reviewed file\"}");
        return true;
    }
    if (plen!=15 || strncmp(path,"/api/printer-fw",15)) return false;
    if (!strcmp(method,"GET") || !strcmp(method,"HEAD")) { char resp[1536];build_status_json(resp,sizeof resp);send_json(h,"200 OK",resp); }
    else if (!strcmp(method,"POST")) handle_post(h,path);
    else if (!strcmp(method,"DELETE")) handle_delete(h);
    else airprint_http_send_ex(h,"405 Method Not Allowed","text/plain","Allow: GET, HEAD, POST, DELETE\r\n","",0);
    return true;
}
