// Pinned HP printer RAM firmware, never an ESP32 OTA payload.
// Only reviewed model/length/SHA-256 combinations can reach USB.
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "printer_fw_policy.h"
#include "printer_fw_format.h"
#include "printer_fw_online.h"
#include <time.h>
#ifdef PRINTER_FW_HOST_TEST
#include "printer_fw_test_platform.h"
#else
#include "printer_fw_store.h"
#include "events.h"
#include "usb_diag.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "psa/crypto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "local_config.h"
#include "printer_target.h"
#include "scan_service.h"
#include "web_ota.h"
#include "wifi.h"
#endif
// Use the public PSA interface on ESP-IDF 5 and 6; Mbed TLS 4 no longer
// exports the legacy SHA-256 header. Every operation is aborted on exit.
static bool fw_hash_start(psa_hash_operation_t *sha)
{
    return psa_crypto_init()==PSA_SUCCESS && psa_hash_setup(sha,PSA_ALG_SHA_256)==PSA_SUCCESS;
}

static bool fw_hash_finish(psa_hash_operation_t *sha, uint8_t digest[32])
{
    size_t n=0;
    return psa_hash_finish(sha,digest,32,&n)==PSA_SUCCESS && n==32;
}

#ifndef LAN_TOKEN
#define LAN_TOKEN ""
#endif
static const char *TAG = "printer_fw";
#define PFW_MAGIC 0x50465731u
#define PFW_SUBTYPE 0x80
#define PFW_SECTOR_SIZE 4096u
#define PFW_STALL_RETRIES 3u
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
static bool ota_confirmation_pending(void);
#define PFW_DOWNLOAD_COOLDOWN_US (600 * INT64_C(1000000))
static bool s_download_attempted;
static int64_t s_download_next[8], s_probe_next;
static uint32_t s_consent_epoch;
static atomic_bool s_download_enabled, s_online_initialized;
static bool s_preference_pending, s_download_committing;
static const char *s_download_state="idle", *s_download_error="";
static size_t s_download_received, s_download_total;
static uint16_t s_manual_download_pid;
static uint32_t s_manual_download_gen, s_manual_download_consent;
static bool s_manual_download_connected;
static atomic_bool s_manual_pending;
static void maybe_download(const usb_printer_info_t *,uint32_t);
static void maybe_manual_download(void);
static void maybe_probe(const usb_printer_info_t *,uint32_t);
static atomic_int s_owner;
static portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_last_upload[24] = "idle";
static char s_last_error[96] = "";
static bool s_write_attempted;
static const char *s_delivery_path="none";
static unsigned s_delivery_bytes;
// Manual cache replacement must not re-arm cached-ID delivery.
static bool s_ever_written;
static uint16_t s_compat_pid, s_complete_pid;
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
    return vid == 0x03f0 && printer_fw_profile(vid, pid) != NULL;
}

static unsigned hp_download_slot(uint16_t pid)
{
    switch (pid) {
    case 0x4117: return 0;
    case 0x2b17: return 1;
    case 0x1317: return 2;
    case 0x3d17: return 3;
    case 0x3e17: return 4;
    case 0x4817: return 5;
    case 0x4917: return 6;
    case 0x3f17: return 7;
    default: return 0;
    }
}

void printer_fw_on_disconnect(void)
{
    portENTER_CRITICAL(&s_status_mux);
    s_attach_generation++;
    s_delivery_path="none";
    s_delivery_bytes=0;
    s_auto_attempts=0;
    s_next_attempt_us=0;
    s_write_attempted = false;
    s_ever_written=false;
    s_compat_pid=s_complete_pid=0;
    s_download_attempted=false;
    s_probe_next=0;
    s_download_state="idle";
    s_download_error="";
    s_download_received=0;
    s_download_total=0;
    s_manual_download_pid=0;
    s_manual_download_gen=0;
    s_manual_download_consent=0;
    s_manual_download_connected=false;
    atomic_store(&s_manual_pending,false);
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

// Compare complete descriptor strings, allowing Chinese-market "Professional"
// branding between "LaserJet " and the exact model token (e.g. P1007 / P1008).
static bool hp_model_matches(const char *reported, size_t len, const char *expected)
{
    if (!strncasecmp(reported, "HP ", 3) && len >= 3) {
        reported += 3;
        len -= 3;
    }
    if (!strncasecmp(expected, "HP ", 3))
        expected += 3;
    if (len >= 22 && !strncasecmp(reported, "LaserJet Professional ", 22) &&
        !strncasecmp(expected, "LaserJet ", 9)) {
        reported += 22;
        len -= 22;
        expected += 9;
    }
    if (len > 7 && !strncasecmp(reported + len - 7, " series", 7))
        len -= 7;
    return strlen(expected) == len && !strncasecmp(reported, expected, len);
}

static bool hp_descriptor_matches(const usb_printer_info_t *info)
{
    const printer_fw_profile_t *profile=printer_fw_profile(info->vid,info->pid);
    if (!profile) return false;
    if (strcasecmp(info->manufacturer,"HP") && strcasecmp(info->manufacturer,"Hewlett-Packard"))
        return false;
    return hp_model_matches(info->product, strlen(info->product), profile->model);
}

// An empty ID is eligible only after a transport failure, never a bad reply.

static bool hp_cold_identity(const usb_printer_info_t *info)
{
    const printer_fw_profile_t *profile=printer_fw_profile(info->vid,info->pid);
    if (!profile) return false;
    if (!info->device_id[0])
        return info->id_transport_failed && info->raw_stream && hp_descriptor_matches(info);
    bool hp=false, match=false;
    for (const char *s=info->device_id; *s;) {
        const char *end=strchr(s,';');
        if (!end) return false;
        while (s<end && (*s==' ' || *s=='\t')) ++s;
        size_t n=end-s;
        if (!strncasecmp(s,"FWVER:",6)) return false;
        if (!strncasecmp(s,"MFG:",4)) {
            if (hp || !((n==6 && !strncasecmp(s+4,"HP",2)) ||
                        (n==19 && !strncasecmp(s+4,"Hewlett-Packard",15)))) return false;
            hp=true;
        } else if (!strncasecmp(s,"MDL:",4)) {
            const char *v=s+4;
            size_t vlen=(size_t)(end-v);
            while (vlen && (v[vlen-1]==' ' || v[vlen-1]=='\t')) --vlen;
            if (match || !hp_model_matches(v, vlen, profile->model)) return false;
            match=true;
        }
        s=end+1;
    }
    return hp && match;
}

static bool compat_ready(const usb_printer_info_t *info)
{
    portENTER_CRITICAL(&s_status_mux);
    bool ready=s_compat_pid && s_compat_pid==info->pid && info->vid==0x03f0;
    portEXIT_CRITICAL(&s_status_mux);
    return ready;
}

static bool attachment_matches(uint32_t gen,uint16_t vid,uint16_t pid);
static bool hp_port_ready(uint32_t gen,uint16_t pid)
{
    uint8_t status=0;
    return attachment_matches(gen,0x03f0,pid) && usb_printer_job_ready() &&
           usb_printer_port_status(&status)==ESP_OK && (status & 0x38)==0x18 &&
           attachment_matches(gen,0x03f0,pid) && usb_printer_job_ready();
}

// Port status is weaker than FWVER. Only accept two fresh ready responses
// after all OUT completions were counted, on the same pinned attachment.
static bool confirm_compat(uint32_t gen,uint16_t pid,usb_printer_info_t *info)
{
    portENTER_CRITICAL(&s_status_mux);
    bool eligible=gen==s_attach_generation && pid && s_complete_pid==pid;
    portEXIT_CRITICAL(&s_status_mux);
    if (!eligible || !hp_port_ready(gen,pid)) return false;
    vTaskDelay(pdMS_TO_TICKS(500));
    if (!hp_port_ready(gen,pid) || !usb_printer_get_info(info) || !hp_cold_identity(info))
        return false;
    portENTER_CRITICAL(&s_status_mux);
    bool current=gen==s_attach_generation && s_complete_pid==pid;
    if (current) s_compat_pid=pid;
    portEXIT_CRITICAL(&s_status_mux);
    return current;
}

bool printer_fw_ready_for_jobs(void)
{
    usb_printer_info_t info;
    if (!usb_printer_get_info(&info)) return false;
    if (!printer_fw_profile(info.vid,info.pid) || compat_ready(&info)) return true;
    if (printer_fw_needs_upload(info.vid,info.pid,info.device_id)) return false;
    // A reported FWVER is not proof of a working build: older builds answer
    // FWVER and still render blank pages, so only the pinned build is ready.
    return printer_fw_fwver_ok(info.vid,info.pid,info.device_id);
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
    psa_hash_operation_t sha=PSA_HASH_OPERATION_INIT;
    bool ok=fw_hash_start(&sha);
    uint32_t crc=0;
    for (size_t pos=0;ok && pos<h.length;) {
        size_t n=h.length-pos;
        if (n>PFW_SECTOR_SIZE) n=PFW_SECTOR_SIZE;
        ok=esp_partition_read(part,bank->base+sizeof h+pos,buf,n)==ESP_OK;
        if (ok) {
            crc=crc32_update(crc,buf,n);
            ok=psa_hash_update(&sha,buf,n)==PSA_SUCCESS;
        }
        pos+=n;
    }
    if (ok) ok=fw_hash_finish(&sha,digest);
    (void)psa_hash_abort(&sha);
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

// Store a payload in the printer firmware slot under an explicit record name.
// The cloud download and the built-in blob share this one flash path, so the
// erase, the CRC read-back and the published marker stay identical.
bool printer_fw_store_named(uint16_t pid, uint8_t *data, size_t length, const char *name)
{
    const esp_partition_t *part=find_slot();
    if (!part || !data || length<4096 || length>PFW_BANK_DATA-sizeof(pfw_header_t)) return false;
    psa_hash_operation_t sha=PSA_HASH_OPERATION_INIT;
    uint8_t digest[32];
    size_t n=0;
    bool ok=psa_crypto_init()==PSA_SUCCESS && psa_hash_setup(&sha,PSA_ALG_SHA_256)==PSA_SUCCESS &&
            psa_hash_update(&sha,data,length)==PSA_SUCCESS &&
            psa_hash_finish(&sha,digest,sizeof digest,&n)==PSA_SUCCESS && n==32;
    (void)psa_hash_abort(&sha);
    if (!ok || printer_fw_payload_error(0x03f0,pid,length,digest)) return false;
    return commit_payload(part,pid,data,length,name?name:"firmware.dl",crc32_update(0,data,length),digest,NULL,NULL)==ESP_OK;
}

// Store a cloud-downloaded payload. Admission is the explicit reviewed model
// (printer_fw_payload_error); the bytes themselves are not pinned.
bool printer_fw_store_payload(uint16_t pid, uint8_t *data, size_t length)
{
    return printer_fw_store_named(pid,data,length,"cloud-dl.dl");
}

void printer_fw_note_error(const char *message)
{
    portENTER_CRITICAL(&s_status_mux);
    snprintf(s_last_error,sizeof s_last_error,"%s",message?message:"");
    portEXIT_CRITICAL(&s_status_mux);
}

static void fw_upload_task(void *arg)
{
    (void)arg;
    const esp_partition_t *part=find_slot();
    pfw_header_t hdr;
    uint8_t digest[32];
    bool begun=false, ambiguous_delivery=false, fallback=false, compatible=false;
    uint8_t *buf=NULL;
    uint32_t gen=s_scheduled_generation;
    esp_err_t err=ESP_ERR_INVALID_STATE;
    pfw_bank_t bank;
    if (!load_valid_header(part,&bank,&hdr,digest)) {
        set_upload_state_for(gen,"failed","invalid firmware slot"); goto done;
    }
    const char *reason=printer_fw_payload_error(hdr.vid,hdr.pid,hdr.length,digest);
    if (reason) { set_upload_state_for(gen,"failed",reason); goto done; }
    // Never write a payload whose envelope the printer cannot execute: a wrong
    // envelope is accepted and echoed, and can wedge the printer's USB controller
    // until it is power-cycled. Check before claiming the USB job.
    {
        uint8_t head[256];
        size_t want=hdr.length<sizeof head?(size_t)hdr.length:sizeof head;
        if (esp_partition_read(part,bank.base+sizeof hdr,head,want)!=ESP_OK) {
            set_upload_state_for(gen,"failed","cannot read stored firmware header"); goto done;
        }
        printer_fw_format_t format=printer_fw_format_classify(head,want);
        if (!printer_fw_format_pushable(format)) {
            char msg[80];
            snprintf(msg,sizeof msg,"stored firmware is %s; needs an ACL/PJL image",
                     printer_fw_format_name(format));
            set_upload_state_for(gen,"failed",msg); goto done;
        }
    }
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
    // A known conflicting model must never override the pinned USB product ID.
    if (printer_fw_conflicting_model(hdr.vid,hdr.pid,info.product)) {
        err=ESP_ERR_INVALID_STATE;
        set_upload_state_for(gen,"failed","USB printer identity conflict");
        goto release;
    }
    bool descriptor=false;
    bool cold_identity=hp_cold_identity(&info), transport_only=true;
    bool descriptor_only=cold_identity && !info.device_id[0];
    if (info.manufacturer[0] && info.product[0] && !hp_descriptor_matches(&info))
        cold_identity=false; // Unknown descriptor variants require a fresh IEEE 1284 reply.
    // Retry only read-only probes on the pinned device, never a USB write.
    static const unsigned settle_ms[] = {150, 350, 900};
    for (unsigned i=0; i<sizeof settle_ms/sizeof settle_ms[0]; ++i) {
        vTaskDelay(pdMS_TO_TICKS(settle_ms[i]));
        if (!attachment_matches(gen,hdr.vid,hdr.pid) || !usb_printer_job_ready()) {
            err=ESP_ERR_INVALID_STATE;
            break;
        }
        esp_err_t probe=usb_printer_refresh_device_id();
        usb_diag_fw_probe(i+1,probe);
        // A timed-out EP0 transfer can still be in flight on the next probe.
        if (probe!=ESP_ERR_INVALID_STATE || err!=ESP_ERR_TIMEOUT) err=probe;
        if (probe==ESP_ERR_INVALID_SIZE) transport_only=false;
        if (probe==ESP_OK || probe==ESP_ERR_NO_MEM) break;
    }
    // A successful status control request also proves EP0 is no longer busy.
    // Never ignore malformed replies, memory pressure or attachment changes.
    portENTER_CRITICAL(&s_status_mux);
    bool first=!s_ever_written && gen==s_attach_generation;
    portEXIT_CRITICAL(&s_status_mux);
    if ((err==ESP_ERR_TIMEOUT || err==ESP_FAIL) && first && transport_only && cold_identity &&
        hp_port_ready(gen,hdr.pid) && usb_printer_get_info(&info) && hp_cold_identity(&info)) {
        descriptor=descriptor_only && !info.device_id[0];
        fallback=true;
        err=ESP_OK;
    }
    if (err!=ESP_OK || !attachment_matches(gen,hdr.vid,hdr.pid) ||
        !usb_printer_job_ready() || !usb_printer_get_info(&info)) {
        if (err==ESP_OK) err=ESP_ERR_INVALID_STATE;
        char reason_id[96];
        snprintf(reason_id,sizeof reason_id,"cannot confirm USB printer ID: %.48s",esp_err_to_name(err));
        set_upload_state_for(gen,"failed",reason_id);
        goto release;
    }
    if (!printer_fw_needs_upload(info.vid,info.pid,info.device_id)) goto transfer_done;
    // A successful refresh supersedes descriptors. Do not send if these sources disagree.
    if (descriptor_only && !fallback && !hp_cold_identity(&info)) {
        err=ESP_ERR_INVALID_STATE;
        set_upload_state_for(gen,"failed","USB printer identity conflict");
        goto release;
    }
    cold_identity=cold_identity && hp_cold_identity(&info);
    buf=malloc(PFW_SECTOR_SIZE);
    if (!buf) { err=ESP_ERR_NO_MEM; goto transfer_done; }
    set_upload_state_for(gen,"uploading", "");
    ESP_LOGI(TAG,"uploading %lu-byte reviewed firmware to %04x:%04x",(unsigned long)hdr.length,hdr.vid,hdr.pid);
    unsigned stalls=0;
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
            if (current) s_ever_written=s_write_attempted=ambiguous_delivery=true;
            portEXIT_CRITICAL(&s_status_mux);
            err=current?usb_printer_write(buf,n):ESP_ERR_INVALID_STATE;
        }
        if (err!=ESP_OK && stalls<PFW_STALL_RETRIES && attachment_matches(gen,hdr.vid,hdr.pid) &&
            usb_printer_out_recoverable()) {
            // A stalled endpoint rejects the transaction it stalled on. Resume from
            // the bytes the printer accepted; never replay that prefix, and never
            // restart the whole payload.
            unsigned accepted=usb_printer_fw_bytes();
            if (usb_printer_recover_out_stall()==ESP_OK && accepted>=pos &&
                accepted<=pos+n && accepted<=hdr.length) {
                ++stalls;
                pos=accepted;
                err=ESP_OK;
                continue;
            }
        }
        pos+=n;
    }
    if (err==ESP_OK && !attachment_matches(gen,hdr.vid,hdr.pid)) err=ESP_ERR_INVALID_STATE;
    if (err==ESP_OK) err=usb_printer_flush();
    if (err==ESP_OK && usb_printer_fw_bytes()!=hdr.length) err=ESP_ERR_INVALID_SIZE;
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
                esp_err_t check=usb_printer_refresh_device_id();
                if (check==ESP_OK && printer_fw_ready_for_jobs()) break;
                if (check==ESP_ERR_INVALID_SIZE) cold_identity=false;
            }
        }
        if (ambiguous_delivery) {
            if (err==ESP_OK && cold_identity && !printer_fw_ready_for_jobs()) {
                portENTER_CRITICAL(&s_status_mux);
                if (gen==s_attach_generation) s_complete_pid=hdr.pid;
                portEXIT_CRITICAL(&s_status_mux);
                compatible=confirm_compat(gen,hdr.pid,&info);
            }
            unsigned transferred=usb_printer_fw_bytes();
            portENTER_CRITICAL(&s_status_mux);
            if (gen==s_attach_generation) {
                s_delivery_path=descriptor?"descriptor":fallback?"cached":"fresh";
                s_delivery_bytes=transferred;
            }
            portEXIT_CRITICAL(&s_status_mux);
            usb_diag_fw_delivery(fallback,descriptor,transferred,err);
        }
        // job_end otherwise flushes buffered data, even after a local read/identity failure.
        if (err!=ESP_OK) usb_printer_cancel();
        usb_printer_job_end(false); // Do not reset a printer that may have loaded all or part of its RAM firmware.
    }
    if (err==ESP_OK && !attachment_matches(gen,hdr.vid,hdr.pid)) err=ESP_ERR_INVALID_STATE;
    bool ready=err==ESP_OK && printer_fw_ready_for_jobs();
    const char *failure = err!=ESP_OK ? (ambiguous_delivery ? "USB delivery interrupted; not retried automatically" : esp_err_to_name(err)) : "";
    char unconfirmed[80];
    snprintf(unconfirmed,sizeof unconfirmed,"firmware sent; readiness not confirmed");
    if (err==ESP_OK && !ready && !compatible) {
        usb_printer_info_t now;
        const printer_fw_profile_t *profile=printer_fw_profile(hdr.vid,hdr.pid);
        char reported[32];
        if (profile && profile->fwver && usb_printer_get_info(&now) &&
            printer_fw_device_fwver(now.device_id,reported,sizeof reported)==1 &&
            strcmp(reported,profile->fwver))
            snprintf(unconfirmed,sizeof unconfirmed,"printer FWVER %s; needs %s",
                     reported,profile->fwver);
    }
    set_upload_state_for(gen,err!=ESP_OK?"failed":compatible?"compat_ready":ready?"ready":"sent_unconfirmed",
                     err!=ESP_OK?failure:ready?"":unconfirmed);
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
    if (!info || compat_ready(info) || !printer_fw_needs_upload(info->vid,info->pid,info->device_id) ||
        !printer_fw_profile(info->vid,info->pid) || !claim(PFW_USB)) return;
    uint32_t gen=attach_generation();
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&s_status_mux);
    bool allowed=!s_write_attempted && s_auto_attempts<3 && now>=s_next_attempt_us;
    portEXIT_CRITICAL(&s_status_mux);
    if (!allowed) {
        atomic_store(&s_owner,PFW_IDLE);
        maybe_probe(info,gen);
        return;
    }
    pfw_header_t hdr;
    uint8_t digest[32];
    pfw_bank_t bank;
    bool valid=load_valid_header(find_slot(),&bank,&hdr,digest);
    bool cached=valid && !printer_fw_payload_error(hdr.vid,hdr.pid,hdr.length,digest) &&
                hdr.vid==info->vid && hdr.pid==info->pid;
    if (!cached || !attachment_matches(gen,info->vid,info->pid)) {
        atomic_store(&s_owner,PFW_IDLE);
        if (!cached) maybe_download(info,gen);
        return;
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
    if (xTaskCreatePinnedToCoreWithCaps(fw_upload_task,"fw_upload",6144,NULL,4,NULL,1,
                                        MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
        set_upload_state_for(gen,"failed","cannot spawn upload task");
        atomic_store(&s_owner,PFW_IDLE);
    }
}
void printer_fw_poll(void)
{
    if (ota_confirmation_pending()) return;
    maybe_manual_download();
    usb_printer_info_t info;
    if (usb_printer_get_info(&info)) printer_fw_maybe_upload_async(&info);
}
static void fw_supervisor(void *arg)
{
    (void)arg;
    for (;;) {
        printer_fw_poll();
        for (int i=0; i<20 && !atomic_load(&s_manual_pending); ++i)
            vTaskDelay(pdMS_TO_TICKS(100));
    }
}
#ifdef PRINTSERVER_EMBED_HP1020_FW
// The reviewed HP LaserJet 1020 blob linked into this image: src/CMakeLists.txt
// copies PRINTSERVER_EMBED_HP1020_FW to build/hp1020_builtin.dl and embeds it,
// so the blob never enters the source tree. It is seeded only into an empty
// slot at startup, so firmware the user uploaded explicitly is never replaced,
// and nothing is downloaded to do it.
extern const uint8_t hp1020_builtin_start[] asm("_binary_hp1020_builtin_dl_start");
extern const uint8_t hp1020_builtin_end[] asm("_binary_hp1020_builtin_dl_end");

static void seed_builtin_firmware(void)
{
    const esp_partition_t *part=find_slot();
    if (!part) return;
    if (system_busy() || !claim(PFW_FLASH)) {
        ESP_LOGW(TAG,"built-in firmware not seeded: the printer firmware slot is busy");
        return;
    }
    pfw_bank_t bank;
    pfw_header_t hdr;
    uint8_t digest[32];
    bool stored=load_valid_header(part,&bank,&hdr,digest);
    size_t length=(size_t)(hp1020_builtin_end-hp1020_builtin_start);
    uint8_t *buf=NULL;
    bool ok=false;
    if (stored) {
        ESP_LOGI(TAG,"built-in firmware not needed: \"%s\" is already stored",hdr.name);
    } else if (length<4096 || length>PFW_BANK_DATA-sizeof(pfw_header_t)) {
        ESP_LOGE(TAG,"built-in firmware has an unusable size (%u bytes)",(unsigned)length);
    } else if ((buf=heap_caps_malloc(length+3,MALLOC_CAP_SPIRAM))!=NULL) {
        memcpy(buf,hp1020_builtin_start,length);
        ok=printer_fw_store_named(0x2b17,buf,length,"sihp1020-builtin.dl");
        heap_caps_free(buf);
        ESP_LOGI(TAG,"built-in HP 1020 firmware %s (%u bytes)",ok?"stored":"could not be stored",(unsigned)length);
    } else {
        ESP_LOGE(TAG,"no memory for the built-in firmware");
    }
    atomic_store(&s_owner,PFW_IDLE);
}
#endif

#define PFW_SUPERVISOR_STACK (16 * 1024)
_Static_assert(PFW_SUPERVISOR_STACK >= 16 * 1024, "fw_supervisor runs mbedTLS + flash writes");

void printer_fw_start(void)
{
#ifdef PRINTSERVER_EMBED_HP1020_FW
    seed_builtin_firmware();
#endif
    // fw_supervisor performs HTTPS downloads and prn_fw flash writes, so its stack must stay in internal RAM.
    if (xTaskCreatePinnedToCoreWithCaps(fw_supervisor,"fw_supervisor",PFW_SUPERVISOR_STACK,NULL,2,NULL,1,
                                        MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS)
        set_upload_state("failed","cannot spawn firmware supervisor");
}
static void send_json(airprint_http_t *h,const char *status,const char *body)
{
    airprint_http_send_ex(h,status,"application/json","Cache-Control: no-store\r\n",body,strlen(body));
}
// Called only on the supervisor. Wait until Wi-Fi/NVS startup before the first consent read;
// never delay the local cache/USB path waiting for connectivity.
static bool online_allowed(void)
{
    return atomic_load(&s_download_enabled) && wifi_connected() && !ota_confirmation_pending();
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
    bool needs=attached && !compat_ready(&info) && printer_fw_needs_upload(info.vid,info.pid,info.device_id);
    char last_up[24],last_err[96];
    const char *download_state,*download_error;
    size_t download_received,download_total;
    int64_t now=esp_timer_get_time(),wait=0;
    taskENTER_CRITICAL(&s_status_mux);
    snprintf(last_up,sizeof last_up,"%s",s_last_upload[0]?s_last_upload:"idle");
    snprintf(last_err,sizeof last_err,"%s",s_last_error);
    download_state=s_download_state; download_error=s_download_error;
    download_received=s_download_received; download_total=s_download_total;
    if (attached) wait=s_download_next[hp_download_slot(attached->pid)]-now;
    taskEXIT_CRITICAL(&s_status_mux);
    size_t p=0;
#define PUT(...) (p+=(size_t)snprintf(buf+(p<n?p:n),p<n?n-p:0,__VA_ARGS__))
#define STR(s) (p=events_json_str(buf,p,n,(s)))
    PUT("{\"supported\":%s,\"stored\":%s,\"busy\":%s,\"vid\":%u,\"pid\":%u,\"name\":",slot_available(part)?"true":"false",stored?"true":"false",locked?"false":"true",stored?hdr.vid:0,stored?hdr.pid:0);
    STR(stored?hdr.name:"");
    PUT(",\"dual_slot\":%s",slot_available(part)?"true":"false");
    PUT(",\"size\":%lu,\"crc32\":\"%08lx\",\"eligible\":%s,\"model\":",stored?(unsigned long)hdr.length:0ul,stored?(unsigned long)hdr.crc32:0ul,stored && !reason?"true":"false");
    STR(profile?profile->model:"");
    PUT(",\"partition_size\":%u",(unsigned)(part?part->size:0));
    PUT(",\"blocked_reason\":"); STR(reason?reason:"");
    PUT(",\"connected_vid\":%u,\"connected_pid\":%u,\"connected_model\":",
        connected?(unsigned)info.vid:0u,connected?(unsigned)info.pid:0u);
    STR(attached?attached->model:"");
    PUT(",\"usb_needs_fw\":%s,\"last_upload\":",needs?"true":"false");STR(last_up);
    PUT(",\"last_error\":");STR(last_err);
    if (atomic_load(&s_online_initialized)) {
    PUT(",\"device_enrollment_supported\":true,\"download_enabled\":%s,\"download_received\":%u,\"download_total\":%u,\"download_retry_after\":%u,\"download_state\":",
        atomic_load(&s_download_enabled)?"true":"false",(unsigned)download_received,(unsigned)download_total,wait>0?(unsigned)((wait+999999)/1000000):0);
    STR(download_state);
    PUT(",\"download_error\":");STR(download_error);
    }
    PUT("}");
#undef PUT
#undef STR
}

// Optional poll fragment. Never read flash or upload free-form device logs.
void printer_fw_cloud_json(const usb_printer_info_t *info,char *out,size_t cap)
{
    if (!cap) return;
    out[0]=0;
    if (!printer_fw_profile(info->vid,info->pid)) return;
    char stage[sizeof s_last_upload],error[sizeof s_last_error];
    portENTER_CRITICAL(&s_status_mux);
    memcpy(stage,s_last_upload,sizeof stage);
    memcpy(error,s_last_error,sizeof error);
    const char *path=s_delivery_path;
    unsigned bytes=s_delivery_bytes;
    bool compat=s_compat_pid==info->pid;
    portEXIT_CRITICAL(&s_status_mux);
    bool needs=!compat && printer_fw_needs_upload(info->vid,info->pid,info->device_id);
    const char *reason=!*error?"none":strstr(error,"TIMEOUT")?"timeout":
        strstr(error,"NO_MEM")?"memory":strstr(error,"identity conflict")?"conflict":
        strstr(error,"printer ID")?"identity":strstr(error,"interrupted")?"interrupted":
        strstr(error,"not confirmed")?"unconfirmed":"other";
    int n=snprintf(out,cap,",\"firmware\":{\"stage\":\"%s\",\"path\":\"%s\",\"bytes\":%u,\"needs\":%s,\"error\":\"%s\"}",
        *stage?stage:"idle",path,bytes,needs?"true":"false",reason);
    if (n<0 || (size_t)n>=cap) out[0]=0;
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
// Require a parseable IEEE 1284 identity before contacting the service. VID/PID
// still select the exact profile; a USB model string is never used as a key.
static bool cold_online_id(const char *id)
{
    bool mfg=false, mdl=false;
    for (const char *p=id; *p;) {
        const char *end=strchr(p,';');
        if (!end) return false;
        while (p<end && (*p==' ' || *p=='\t')) ++p;
        const char *colon=memchr(p,':',(size_t)(end-p));
        if (!colon || colon==p || colon+1==end) return false;
        for (const char *q=p;q<colon;q++)
            if (!((*q>='A' && *q<='Z') || (*q>='a' && *q<='z') || (*q>='0' && *q<='9') || *q=='-' || *q=='_')) return false;
        bool value=false;
        for (const char *q=colon+1;q<end;q++) {
            unsigned char c=(unsigned char)*q;
            if ((c<0x20 && c!='\t') || c>=0x7f) return false;
            value |= c!=' ' && c!='\t';
        }
        size_t key=(size_t)(colon-p);
        if (key==5 && !strncasecmp(p,"FWVER",5)) return false;
        if ((key==3 && !strncasecmp(p,"MFG",3)) || (key==12 && !strncasecmp(p,"MANUFACTURER",12))) {
            if (!value || mfg) return false;
            mfg=true;
        }
        if ((key==3 && !strncasecmp(p,"MDL",3)) || (key==5 && !strncasecmp(p,"MODEL",5))) {
            if (!value || mdl) return false;
            mdl=true;
        }
        p=end+1;
    }
    return mfg && mdl;
}
typedef struct { uint32_t gen,consent; uint16_t pid; } online_job_t;
static bool online_guard(void *arg)
{
    const online_job_t *job=arg;
    usb_printer_info_t info;
    if (!online_allowed() || system_busy() || !usb_printer_get_info(&info) ||
        info.vid!=0x03f0 || info.pid!=job->pid || !cold_online_id(info.device_id)) return false;
    portENTER_CRITICAL(&s_status_mux);
    bool current=job->consent==s_consent_epoch && job->gen==s_attach_generation && !s_write_attempted;
    portEXIT_CRITICAL(&s_status_mux);
    return current;
}
static bool download_progress(size_t n,size_t total,void *arg)
{
    (void)total;
    const online_job_t *job=arg;
    if (!online_guard(arg)) return false;
    portENTER_CRITICAL(&s_status_mux);
    if (job->gen==s_attach_generation && job->consent==s_consent_epoch) s_download_received=n;
    portEXIT_CRITICAL(&s_status_mux);
    return true;
}
static void maybe_download(const usb_printer_info_t *info,uint32_t gen)
{
    const printer_fw_profile_t *p=printer_fw_profile(info->vid,info->pid);
    const esp_partition_t *part=find_slot();
    // Cache/USB probing is local. No network until Wi-Fi time and explicit consent are ready.
    if (!p || !cold_online_id(info->device_id) || !slot_available(part) || !online_allowed() || system_busy() ||
        time(NULL)<1735689600 || !claim(PFW_FLASH)) return;
    int64_t now=esp_timer_get_time();
    unsigned model=hp_download_slot(p->pid);
    online_job_t job={.gen=gen,.pid=p->pid};
    portENTER_CRITICAL(&s_status_mux);
    bool allowed=gen==s_attach_generation && !s_download_attempted && !s_write_attempted && now>=s_download_next[model];
    job.consent=s_consent_epoch;
    if (allowed) {
        s_download_attempted=true;
        s_download_next[model]=now+PFW_DOWNLOAD_COOLDOWN_US;
        s_download_received=0; s_download_total=p->length; s_download_state="downloading"; s_download_error="";
    }
    portEXIT_CRITICAL(&s_status_mux);
    if (!allowed) { atomic_store(&s_owner,PFW_IDLE); return; }
    const char *error=NULL;
    pfw_bank_t bank;
    pfw_header_t hdr;
    uint8_t hash[32];
    // Recheck after taking ownership: a manual upload could have won the race.
    if (load_valid_header(part,&bank,&hdr,hash) && hdr.vid==info->vid && hdr.pid==p->pid &&
        !printer_fw_payload_error(hdr.vid,hdr.pid,hdr.length,hash)) goto finish;
    uint8_t *data=heap_caps_malloc((p->length+3u)&~3u,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    error="out of memory; old firmware preserved";
    if (!data) goto finish;
    error=printer_fw_download(p,data,download_progress,&job);
    if (!error) {
        psa_hash_operation_t sha=PSA_HASH_OPERATION_INIT;
        bool ok=fw_hash_start(&sha) && psa_hash_update(&sha,data,p->length)==PSA_SUCCESS &&
            fw_hash_finish(&sha,hash);
        (void)psa_hash_abort(&sha);
        error=ok?printer_fw_payload_error(0x03f0,p->pid,p->length,hash):"SHA-256 computation failed";
        if (!error) {
            bool usb=online_guard(&job) && usb_printer_maintenance_begin();
            bool net=usb && net_printer_maintenance_begin();
            bool committing=net && online_guard(&job);
            portENTER_CRITICAL(&s_status_mux);
            committing=committing && !s_preference_pending && job.consent==s_consent_epoch && gen==s_attach_generation;
            if (committing) s_download_committing=true;
            portEXIT_CRITICAL(&s_status_mux);
            if (!committing) error="printer busy or attachment changed; old firmware preserved";
            else if (commit_payload(part,p->pid,data,p->length,"oneprint-online.dl",crc32_update(0,data,p->length),
                                    hash,online_guard,&job)!=ESP_OK)
                error="firmware cache commit failed; previous record preserved";
            if (committing) {
                portENTER_CRITICAL(&s_status_mux);
                s_download_committing=false;
                portEXIT_CRITICAL(&s_status_mux);
            }
            if (net) net_printer_maintenance_end();
            if (usb) usb_printer_maintenance_end();
        }
    }
    free(data);
finish:
    now=esp_timer_get_time();
    portENTER_CRITICAL(&s_status_mux);
    s_download_next[model]=now+PFW_DOWNLOAD_COOLDOWN_US;
    if (gen==s_attach_generation && job.consent==s_consent_epoch) {
        // Error strings returned by this module and the downloader are static.
        s_download_state=error?"failed":"cached";
        s_download_error=error?error:"";
    }
    portEXIT_CRITICAL(&s_status_mux);
    atomic_store(&s_owner,PFW_IDLE);
    events_poke();
}
typedef struct { uint32_t gen, consent; uint16_t pid; bool connected; } manual_online_job_t;
static bool manual_online_guard(void *arg)
{
    const manual_online_job_t *job=arg;
    if (!wifi_connected() || ota_confirmation_pending() || system_busy()) return false;
    usb_printer_info_t info;
    if (job->connected) {
        if (!attachment_matches(job->gen,0x03f0,job->pid)) return false;
    } else {
        if (job->gen!=attach_generation() || usb_printer_get_info(&info) || job->gen!=attach_generation())
            return false;
    }
    portENTER_CRITICAL(&s_status_mux);
    bool current=job->consent==s_consent_epoch && job->gen==s_attach_generation;
    portEXIT_CRITICAL(&s_status_mux);
    return current;
}
static bool manual_download_progress(size_t n,size_t total,void *arg)
{
    const manual_online_job_t *job=arg;
    if (!manual_online_guard(arg)) return false;
    portENTER_CRITICAL(&s_status_mux);
    if (job->gen==s_attach_generation && job->consent==s_consent_epoch) {
        s_download_received=n;
        if (total) s_download_total=total;
    }
    portEXIT_CRITICAL(&s_status_mux);
    return true;
}
static void maybe_manual_download(void)
{
    if (!atomic_load(&s_manual_pending)) return;
    if (ota_confirmation_pending() || system_busy() || !claim(PFW_FLASH)) return;
    manual_online_job_t job={0};
    portENTER_CRITICAL(&s_status_mux);
    bool pending=atomic_exchange(&s_manual_pending,false);
    if (pending) {
        job.pid=s_manual_download_pid;
        job.gen=s_manual_download_gen;
        job.consent=s_manual_download_consent;
        job.connected=s_manual_download_connected;
        s_manual_download_pid=0;
    }
    portEXIT_CRITICAL(&s_status_mux);
    if (!pending || !job.pid) { atomic_store(&s_owner,PFW_IDLE); return; }
    const printer_fw_profile_t *p=printer_fw_profile(0x03f0,job.pid);
    const esp_partition_t *part=find_slot();
    const char *error=NULL;
    if (!p) error="select an explicit reviewed HP LaserJet cold-boot model";
    else if (!slot_available(part)) error="printer firmware partition unavailable";
    else if (!wifi_connected()) error="device must be online and fully started";
    else if (time(NULL)<1735689600) error="network time not synchronized";
    else if (!manual_online_guard(&job)) error="printer busy or attachment changed; old firmware preserved";
    if (!error) {
        portENTER_CRITICAL(&s_status_mux);
        if (job.gen==s_attach_generation && job.consent==s_consent_epoch) {
            s_download_received=0;
            s_download_total=p->length;
            s_download_state="downloading";
            s_download_error="";
        }
        portEXIT_CRITICAL(&s_status_mux);
        events_poke();
        uint8_t *data=heap_caps_malloc((p->length+3u)&~3u,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if (!data) data=heap_caps_malloc((p->length+3u)&~3u,MALLOC_CAP_8BIT);
        if (!data) {
            error="out of memory; old firmware preserved";
        } else {
            error=printer_fw_download(p,data,manual_download_progress,&job);
            if (!error) {
                uint8_t hash[32];
                psa_hash_operation_t sha=PSA_HASH_OPERATION_INIT;
                bool ok=fw_hash_start(&sha) && psa_hash_update(&sha,data,p->length)==PSA_SUCCESS &&
                    fw_hash_finish(&sha,hash);
                (void)psa_hash_abort(&sha);
                error=ok?printer_fw_payload_error(0x03f0,p->pid,p->length,hash):"SHA-256 computation failed";
                if (!error) {
                    printer_fw_format_t format=printer_fw_format_classify(data,p->length<256?p->length:256);
                    if (!printer_fw_format_pushable(format))
                        error="incomplete or unreviewed firmware for selected model; old firmware preserved";
                }
                if (!error) {
                    bool usb=manual_online_guard(&job) && usb_printer_maintenance_begin();
                    bool net=usb && net_printer_maintenance_begin();
                    bool committing=net && manual_online_guard(&job);
                    portENTER_CRITICAL(&s_status_mux);
                    committing=committing && !s_preference_pending && job.consent==s_consent_epoch && job.gen==s_attach_generation;
                    if (committing) s_download_committing=true;
                    portEXIT_CRITICAL(&s_status_mux);
                    if (!committing) error="printer busy or attachment changed; old firmware preserved";
                    else if (commit_payload(part,p->pid,data,p->length,"oneprint-online.dl",crc32_update(0,data,p->length),
                                            hash,manual_online_guard,&job)!=ESP_OK)
                        error="firmware cache commit failed; previous record preserved";
                    if (committing) {
                        portENTER_CRITICAL(&s_status_mux);
                        s_download_committing=false;
                        portEXIT_CRITICAL(&s_status_mux);
                    }
                    if (net) net_printer_maintenance_end();
                    if (usb) usb_printer_maintenance_end();
                }
            }
            free(data);
        }
    }
    portENTER_CRITICAL(&s_status_mux);
    if (job.gen==s_attach_generation && job.consent==s_consent_epoch) {
        s_download_state=error?"failed":"cached";
        s_download_error=error?error:"";
        if (!error) {
            if (p) s_download_received=s_download_total=p->length;
            s_write_attempted=false;
            s_compat_pid=s_complete_pid=0;
            s_delivery_path="none";
            s_delivery_bytes=0;
            strcpy(s_last_upload,"idle");
            s_last_error[0]=0;
            s_auto_attempts=0;
            s_next_attempt_us=0;
        }
    }
    portEXIT_CRITICAL(&s_status_mux);
    atomic_store(&s_owner,PFW_IDLE);
    events_poke();
}
static void maybe_probe(const usb_printer_info_t *info,uint32_t gen)
{
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&s_status_mux);
    bool probe=s_write_attempted && gen==s_attach_generation && now>=s_probe_next;
    portEXIT_CRITICAL(&s_status_mux);
    if (!probe || system_busy() || !claim(PFW_USB)) return;
    if (attachment_matches(gen,info->vid,info->pid) && usb_printer_firmware_begin(1000)==ESP_OK) {
        // Busy polls do not consume the confirmation interval.
        now=esp_timer_get_time();
        portENTER_CRITICAL(&s_status_mux);
        if (gen==s_attach_generation) s_probe_next=now+10*INT64_C(1000000);
        portEXIT_CRITICAL(&s_status_mux);
        if (attachment_matches(gen,info->vid,info->pid)) {
            esp_err_t probe_err=usb_printer_refresh_device_id();
            usb_printer_info_t refreshed;
            if (probe_err==ESP_OK && attachment_matches(gen,info->vid,info->pid) && printer_fw_ready_for_jobs()) {
                set_upload_state_for(gen,"ready", "");
                events_poke();
            } else if (probe_err!=ESP_ERR_INVALID_SIZE && confirm_compat(gen,info->pid,&refreshed)) {
                set_upload_state_for(gen,"compat_ready","");
                events_poke();
            }
        }
        usb_printer_job_end(false);
    }
    atomic_store(&s_owner,PFW_IDLE);
}

// Network startup restores opt-in from its dedicated NVS key. It does not start the local supervisor.
void printer_fw_online_init(void)
{
    portENTER_CRITICAL(&s_status_mux);
    s_download_total=0;
    s_manual_download_pid=0;
    s_manual_download_gen=0;
    s_manual_download_consent=0;
    s_manual_download_connected=false;
    portEXIT_CRITICAL(&s_status_mux);
    atomic_store(&s_manual_pending,false);
    atomic_store(&s_download_enabled,printer_fw_auto_load());
    atomic_store(&s_online_initialized,true);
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
        send_json(h,"400 Bad Request","{\"error\":\"select an explicit reviewed HP LaserJet cold-boot model\"}"); return;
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
    // No payload pin: any length that fits one bank is accepted for an explicit model.
    if (total<=0 || total>(int64_t)(PFW_BANK_DATA-sizeof(pfw_header_t))) {
        post_error(h,"400 Bad Request","{\"error\":\"firmware length does not fit the printer firmware slot\"}"); return;
    }
    size_t padded=((size_t)total+3u)&~3u;
    uint8_t *data=heap_caps_malloc(padded,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (!data) data=heap_caps_malloc(padded,MALLOC_CAP_8BIT);
    if (!data) { post_error(h,"503 Service Unavailable","{\"error\":\"out of memory; old firmware preserved\"}"); return; }
    size_t got=0;
    int64_t deadline=esp_timer_get_time()+PFW_UPLOAD_TIMEOUT_US;
    esp_err_t err=ESP_OK;
    psa_hash_operation_t sha=PSA_HASH_OPERATION_INIT;
    bool hash_ok=fw_hash_start(&sha);
    uint32_t crc=0;
    while (hash_ok && got<(size_t)total && esp_timer_get_time()<deadline) {
        size_t want=(size_t)total-got;
        if (want>PFW_SECTOR_SIZE) want=PFW_SECTOR_SIZE;
        int n=airprint_http_read_some(h,data+got,want);
        if (esp_timer_get_time()>=deadline) break;
        if (n<=0 || (size_t)n>want) { err=ESP_ERR_INVALID_SIZE; break; }
        crc=crc32_update(crc,data+got,(size_t)n);
        hash_ok=psa_hash_update(&sha,data+got,(size_t)n)==PSA_SUCCESS;
        got+=(size_t)n;
    }
    uint8_t digest[32];
    if (hash_ok) hash_ok=fw_hash_finish(&sha,digest);
    (void)psa_hash_abort(&sha);
    if (esp_timer_get_time()>=deadline) {
        free(data);
        post_error(h,"408 Request Timeout","{\"error\":\"upload timed out; old firmware preserved\"}"); return;
    }
    printer_fw_format_t format=(data && got>=2)?printer_fw_format_classify(data,got<256?got:256):PFW_FMT_UNKNOWN;
    const char *reason=hash_ok?printer_fw_payload_error(0x03f0,pid,got,digest):"SHA-256 computation failed";
    if (!reason && !printer_fw_format_pushable(format)) reason="unpushable firmware format";
    if (err!=ESP_OK || got!=(size_t)total || reason) {
        // Keep the existing phrase first: the web workbench maps it to a message.
        char detail[240];
        snprintf(detail,sizeof detail,"incomplete or unreviewed firmware for selected model; old firmware preserved");
        if (reason && data && got>=2 && !printer_fw_format_pushable(format))
            snprintf(detail,sizeof detail,
                     "incomplete or unreviewed firmware for selected model (payload is %s; this model needs an ACL/PJL image); old firmware preserved",
                     printer_fw_format_name(format));
        char body[320];
        snprintf(body,sizeof body,"{\"error\":\"%s\"}",detail);
        free(data);
        post_error(h,"400 Bad Request",body); return;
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
    // A manual upload is an explicit request: clear the one-shot delivery gate
    // so the supervisor retries the new payload without a USB re-attach. Keep
    // this unconditional; a previous failed attempt must not veto the upload.
    s_write_attempted=false;
    s_compat_pid=s_complete_pid=0;
    s_delivery_path="none";
    s_delivery_bytes=0;
    strcpy(s_last_upload,"idle");
    s_last_error[0]=0;
    s_auto_attempts=0;
    s_next_attempt_us=0;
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
static void handle_enrollment(airprint_http_t *h,const char *query)
{
    bool rotate=!strcmp(query,"?rotate=1");
    if (*query && !rotate) {
        send_json(h,"400 Bad Request","{\"error\":\"invalid enrollment request\"}"); return;
    }
    // An unconfigured LAN token permits reading only the enrollment hash,
    // not destroying a working identity from an unauthenticated LAN request.
    if (rotate && !LAN_TOKEN[0]) {
        send_json(h,"403 Forbidden","{\"error\":\"LAN management token required for rotation\"}"); return;
    }
    if (!wifi_connected() || ota_confirmation_pending()) {
        send_json(h,"409 Conflict","{\"error\":\"device must be online and fully started\"}"); return;
    }
    portENTER_CRITICAL(&s_status_mux);
    bool admitted=!s_preference_pending && !s_download_committing;
    if (admitted) s_preference_pending=true;
    portEXIT_CRITICAL(&s_status_mux);
    if (!admitted) {
        send_json(h,"409 Conflict","{\"error\":\"online settings busy\"}"); return;
    }
    char id[65];
    bool saved=printer_fw_auth_id(id,rotate);
    portENTER_CRITICAL(&s_status_mux);
    if (saved && rotate) {
        s_consent_epoch++;
        s_download_state="idle"; s_download_error=""; s_download_received=0; s_download_total=0;
    }
    s_preference_pending=false;
    portEXIT_CRITICAL(&s_status_mux);
    if (!saved) {
        send_json(h,"503 Service Unavailable","{\"error\":\"could not persist device enrollment\"}"); return;
    }
    char result[96];
    snprintf(result,sizeof result,"{\"enrollment_id\":\"%s\"}",id);
    send_json(h,"200 OK",result);
}
bool printer_fw_http(airprint_http_t *h,const char *method,const char *path)
{
    size_t plen=strcspn(path,"?#");
    bool config=plen==20 && !strncmp(path,"/api/printer-fw/auto",20);
    bool retry=plen==21 && !strncmp(path,"/api/printer-fw/retry",21);
    bool manual_dl=plen==24 && !strncmp(path,"/api/printer-fw/download",24);
    static const char enrollment_path[]="/api/printer-fw/authorization";
    bool enrollment=plen==sizeof enrollment_path-1 && !memcmp(path,enrollment_path,plen);
    if (config || retry || enrollment || manual_dl) {
        if (!atomic_load(&s_online_initialized)) return false;
        if (strcmp(method,"POST")) { send_json(h,"405 Method Not Allowed","{\"error\":\"POST required\"}"); return true; }
        // Require a non-simple header in addition to the existing LAN credential.
        if (!authorized_write(h)) return true;
        if (strcmp(airprint_http_content_type(h),"application/x-espprint-settings")) {
            send_json(h,"415 Unsupported Media Type","{\"error\":\"settings content type required\"}"); return true;
        }
        if (enrollment) { handle_enrollment(h,path+plen); return true; }
        if (manual_dl) {
            if (ota_confirmation_pending()) {
                send_json(h,"409 Conflict","{\"error\":\"app update confirmation pending; firmware cache unchanged\"}"); return true;
            }
            uint16_t pid=0;
            if (!printer_fw_parse_pid(path,&pid)) {
                send_json(h,"400 Bad Request","{\"error\":\"select an explicit reviewed HP LaserJet cold-boot model\"}"); return true;
            }
            const printer_fw_profile_t *prof=printer_fw_profile(0x03f0,pid);
            const esp_partition_t *part=find_slot();
            if (!prof) {
                send_json(h,"400 Bad Request","{\"error\":\"select an explicit reviewed HP LaserJet cold-boot model\"}"); return true;
            }
            if (!slot_available(part)) {
                send_json(h,"503 Service Unavailable","{\"error\":\"printer firmware partition unavailable\"}"); return true;
            }
            if (!wifi_connected()) {
                send_json(h,"409 Conflict","{\"error\":\"device must be online and fully started\"}"); return true;
            }
            if (time(NULL)<1735689600) {
                send_json(h,"409 Conflict","{\"error\":\"network time not synchronized\"}"); return true;
            }
            if (system_busy() || atomic_load(&s_owner)!=PFW_IDLE) {
                send_json(h,"409 Conflict","{\"error\":\"printer busy\"}"); return true;
            }
            uint32_t gen=attach_generation();
            usb_printer_info_t info;
            bool connected=usb_printer_get_info(&info);
            if (connected && (info.vid!=0x03f0 || info.pid!=pid)) {
                send_json(h,"409 Conflict","{\"error\":\"firmware model does not match connected USB printer\"}"); return true;
            }
            portENTER_CRITICAL(&s_status_mux);
            bool already=atomic_load(&s_manual_pending) || s_download_committing ||
                         !strcmp(s_download_state,"downloading") || s_preference_pending;
            bool same=gen==s_attach_generation;
            if (!already && same) {
                s_manual_download_pid=pid;
                s_manual_download_gen=gen;
                s_manual_download_consent=s_consent_epoch;
                s_manual_download_connected=connected;
                s_download_received=0;
                s_download_total=prof->length;
                s_download_state="downloading";
                s_download_error="";
                atomic_store(&s_manual_pending,true);
            }
            portEXIT_CRITICAL(&s_status_mux);
            if (!same) {
                send_json(h,"409 Conflict","{\"error\":\"USB attachment changed\"}"); return true;
            }
            if (already) {
                send_json(h,"409 Conflict","{\"error\":\"printer busy\"}"); return true;
            }
            events_poke();
            char resp[1536]; build_status_json(resp,sizeof resp); send_json(h,"200 OK",resp);
            return true;
        }
        if (config) {
            char v[2];
            if (printer_fw_query(path,"enabled",v,sizeof v)!=1 || (strcmp(v,"0") && strcmp(v,"1"))) {
                send_json(h,"400 Bad Request","{\"error\":\"enabled must be 0 or 1\"}"); return true;
            }
            portENTER_CRITICAL(&s_status_mux);
            bool admitted=!s_preference_pending && !s_download_committing;
            if (admitted) s_preference_pending=true;
            portEXIT_CRITICAL(&s_status_mux);
            if (!admitted) {
                send_json(h,"409 Conflict","{\"error\":\"online settings busy\"}"); return true;
            }
            bool saved=printer_fw_auto_save(v[0]=='1');
            portENTER_CRITICAL(&s_status_mux);
            if (saved && atomic_load(&s_download_enabled)!=(v[0]=='1')) {
                s_consent_epoch++;
                atomic_store(&s_download_enabled,v[0]=='1');
                s_download_state="idle"; s_download_error=""; s_download_received=0; s_download_total=0;
            }
            s_preference_pending=false;
            portEXIT_CRITICAL(&s_status_mux);
            if (!saved) {
                send_json(h,"503 Service Unavailable","{\"error\":\"could not persist online preference\"}"); return true;
            }
        } else {
            if (!atomic_load(&s_download_enabled)) {
                send_json(h,"409 Conflict","{\"error\":\"online download not enabled\"}"); return true;
            }
            uint32_t generation=attach_generation();
            usb_printer_info_t info;
            if (!usb_printer_get_info(&info) || !printer_fw_profile(info.vid,info.pid) || !cold_online_id(info.device_id)) {
                send_json(h,"409 Conflict","{\"error\":\"no reviewed USB printer attached\"}"); return true;
            }
            unsigned i=hp_download_slot(info.pid);
            int64_t now=esp_timer_get_time();
            portENTER_CRITICAL(&s_status_mux);
            bool same=generation==s_attach_generation && atomic_load(&s_download_enabled);
            bool allowed=same && now>=s_download_next[i] && !s_write_attempted;
            if (allowed) s_download_attempted=false;
            portEXIT_CRITICAL(&s_status_mux);
            if (!same) { send_json(h,"409 Conflict","{\"error\":\"USB attachment changed\"}"); return true; }
            if (!allowed) { send_json(h,"429 Too Many Requests","{\"error\":\"online download cooldown active\"}"); return true; }
        }
        char resp[1536]; build_status_json(resp,sizeof resp); send_json(h,"200 OK",resp);
        return true;
    }
    if (plen!=15 || strncmp(path,"/api/printer-fw",15)) return false;
    if (!strcmp(method,"GET") || !strcmp(method,"HEAD")) { char resp[1536];build_status_json(resp,sizeof resp);send_json(h,"200 OK",resp); }
    else if (!strcmp(method,"POST")) handle_post(h,path);
    else if (!strcmp(method,"DELETE")) handle_delete(h);
    else airprint_http_send_ex(h,"405 Method Not Allowed","text/plain","Allow: GET, HEAD, POST, DELETE\r\n","",0);
    return true;
}

bool printer_fw_claim_wipe(void)
{
    if (atomic_load(&s_manual_pending) || !claim(PFW_FLASH))
        return false;
    portENTER_CRITICAL(&s_status_mux);
    bool busy = s_preference_pending || s_download_committing;
    portEXIT_CRITICAL(&s_status_mux);
    if (busy || atomic_load(&s_manual_pending)) {
        atomic_store(&s_owner, PFW_IDLE);
        return false;
    }
    return true;
}

void printer_fw_release_wipe(void)
{
    int expected = PFW_FLASH;
    atomic_compare_exchange_strong(&s_owner, &expected, PFW_IDLE);
}

bool printer_fw_erase_claimed(void)
{
    if (atomic_load(&s_owner) != PFW_FLASH)
        return false;
    const esp_partition_t *part = find_slot();
    if (!slot_available(part))
        return true;
    return esp_partition_erase_range(part, 0, part->size) == ESP_OK;
}
