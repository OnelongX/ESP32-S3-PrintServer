// User-uploaded cold-boot printer firmware slot (Flash partition "prn_fw").
// Never bundles proprietary vendor binaries; users upload their own sihp*.dl
// via the Web Workbench when pairing RAM-firmware HP LaserJet 1020/1018 models.
#include "printer_fw_store.h"
#include "events.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "events.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "local_config.h"
#include "printer_target.h"
#include "scan_service.h"
#include "web_ota.h"

#ifndef LAN_TOKEN
#define LAN_TOKEN ""
#endif

static const char *TAG = "printer_fw";

#define PFW_MAGIC 0x50465731u // "PFW1"
#define PFW_SUBTYPE 0x80
#define PFW_SECTOR_SIZE 4096u
#define PFW_MIN_BYTES 1024u
#define PFW_UPLOAD_TIMEOUT_US (45 * INT64_C(1000000))

typedef struct {
    uint32_t magic;
    uint16_t vid;
    uint16_t pid;
    uint32_t length;
    uint32_t crc32;
    char name[48];
} pfw_header_t;

_Static_assert(sizeof(pfw_header_t) == 64, "pfw_header_t must remain 64 bytes");

static atomic_bool s_flash_busy;
static atomic_bool s_usb_uploading;
static portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_last_upload[16] = "idle";
static char s_last_error[96] = "";
static uint16_t s_uploaded_vid;
static uint16_t s_uploaded_pid;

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

static bool load_valid_header(const esp_partition_t *part, pfw_header_t *hdr)
{
    if (!part || part->size <= sizeof(*hdr) + PFW_MIN_BYTES)
        return false;
    pfw_header_t h;
    if (esp_partition_read(part, 0, &h, sizeof(h)) != ESP_OK)
        return false;
    if (h.magic != PFW_MAGIC || h.length < PFW_MIN_BYTES || h.length > part->size - sizeof(h))
        return false;
    h.name[sizeof(h.name) - 1] = 0;

    uint8_t *buf = malloc(PFW_SECTOR_SIZE);
    if (!buf)
        return false;
    uint32_t crc = 0;
    size_t off = sizeof(h);
    size_t rem = h.length;
    bool ok = true;
    while (rem) {
        size_t take = rem < PFW_SECTOR_SIZE ? rem : PFW_SECTOR_SIZE;
        if (esp_partition_read(part, off, buf, take) != ESP_OK) {
            ok = false;
            break;
        }
        crc = crc32_update(crc, buf, take);
        off += take;
        rem -= take;
    }
    free(buf);
    if (!ok || crc != h.crc32)
        return false;
    *hdr = h;
    return true;
}

static void fw_upload_task(void *arg)
{
    (void)arg;
    const esp_partition_t *part = find_slot();
    pfw_header_t hdr;
    if (!load_valid_header(part, &hdr)) {
        set_upload_state("failed", "invalid firmware slot");
        atomic_store(&s_usb_uploading, false);
        vTaskDelete(NULL);
        return;
    }

    usb_printer_info_t info;
    if (!usb_printer_get_info(&info) || !printer_fw_needs_upload(info.vid, info.pid, info.device_id) ||
        hdr.vid != info.vid || (hdr.pid != 0 && hdr.pid != info.pid)) {
        atomic_store(&s_usb_uploading, false);
        vTaskDelete(NULL);
        return;
    }

    set_upload_state("uploading", "");
    esp_err_t err = usb_printer_raw_job_begin(15000);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "cannot claim USB for cold-boot firmware upload: %s", esp_err_to_name(err));
        set_upload_state("failed", esp_err_to_name(err));
        atomic_store(&s_usb_uploading, false);
        vTaskDelete(NULL);
        return;
    }

    uint8_t *buf = malloc(PFW_SECTOR_SIZE);
    if (!buf) {
        usb_printer_job_end(false);
        set_upload_state("failed", "out of memory");
        atomic_store(&s_usb_uploading, false);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "uploading %lu-byte firmware \"%s\" to %04x:%04x", (unsigned long)hdr.length, hdr.name, info.vid,
             info.pid);
    size_t off = sizeof(hdr);
    size_t rem = hdr.length;
    while (rem && err == ESP_OK) {
        size_t take = rem < PFW_SECTOR_SIZE ? rem : PFW_SECTOR_SIZE;
        err = esp_partition_read(part, off, buf, take);
        if (err == ESP_OK)
            err = usb_printer_write(buf, take);
        off += take;
        rem -= take;
    }
    if (err == ESP_OK)
        err = usb_printer_flush();
    free(buf);
    usb_printer_job_end(err != ESP_OK);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "cold-boot firmware upload complete");
        portENTER_CRITICAL(&s_status_mux);
        s_uploaded_vid = info.vid;
        s_uploaded_pid = info.pid;
        portEXIT_CRITICAL(&s_status_mux);
        set_upload_state("ok", "");
        events_poke();
    } else {
        ESP_LOGW(TAG, "cold-boot firmware upload failed: %s", esp_err_to_name(err));
        set_upload_state("failed", esp_err_to_name(err));
    }
    atomic_store(&s_usb_uploading, false);
    vTaskDelete(NULL);
}

void printer_fw_maybe_upload_async(const usb_printer_info_t *info)
{
    if (!info || !printer_fw_needs_upload(info->vid, info->pid, info->device_id))
        return;
    if (atomic_load(&s_flash_busy))
        return;
    const esp_partition_t *part = find_slot();
    pfw_header_t hdr;
    if (!load_valid_header(part, &hdr))
        return;
    if (hdr.vid != info->vid || (hdr.pid != 0 && hdr.pid != info->pid))
        return;
    if (atomic_exchange(&s_usb_uploading, true))
        return;
    if (xTaskCreatePinnedToCore(fw_upload_task, "fw_upload", 4096, NULL, 4, NULL, 1) != pdPASS) {
        atomic_store(&s_usb_uploading, false);
        set_upload_state("failed", "cannot spawn upload task");
    }
}

static void send_json(airprint_http_t *h, const char *status, const char *body)
{
    airprint_http_send_ex(h, status, "application/json", "Cache-Control: no-store\r\n", body, strlen(body));
}

static void build_status_json(char *buf, size_t n)
{
    const esp_partition_t *part = find_slot();
    pfw_header_t hdr = {0};
    bool stored = part && !atomic_load(&s_flash_busy) && load_valid_header(part, &hdr);

    usb_printer_info_t uinfo = {0};
    bool usb_needs = usb_printer_get_info(&uinfo) && printer_fw_needs_upload(uinfo.vid, uinfo.pid, uinfo.device_id);

    char last_up[16], last_err[96];
    taskENTER_CRITICAL(&s_status_mux);
    snprintf(last_up, sizeof(last_up), "%s", s_last_upload);
    snprintf(last_err, sizeof(last_err), "%s", s_last_error);
    taskEXIT_CRITICAL(&s_status_mux);

    size_t p = 0;
#define PUT(...) (p += (size_t)snprintf(buf + p, p < n ? n - p : 0, __VA_ARGS__))
#define STR(s) (p = events_json_str(buf, p, n, (s)))
    PUT("{\"supported\":%s,\"stored\":%s,\"vid\":%u,\"pid\":%u,\"name\":", part ? "true" : "false",
        stored ? "true" : "false", stored ? (unsigned)hdr.vid : 0u, stored ? (unsigned)hdr.pid : 0u);
    STR(stored ? hdr.name : "");
    PUT(",\"size\":%lu,\"crc32\":\"%08lx\",\"usb_needs_fw\":%s,\"last_upload\":",
        stored ? (unsigned long)hdr.length : 0ul, stored ? (unsigned long)hdr.crc32 : 0ul,
        usb_needs ? "true" : "false");
    STR(last_up);
    PUT(",\"last_error\":");
    STR(last_err);
    PUT("}");
#undef PUT
#undef STR
}

static bool query_param(const char *path, const char *key, char *out, size_t cap)
{
    out[0] = 0;
    const char *q = strchr(path, '?');
    if (!q)
        return false;
    q++;
    size_t klen = strlen(key);
    while (*q) {
        const char *amp = strchr(q, '&');
        size_t seg = amp ? (size_t)(amp - q) : strlen(q);
        if (seg > klen + 1 && strncmp(q, key, klen) == 0 && q[klen] == '=') {
            const char *v = q + klen + 1;
            size_t vlen = seg - klen - 1;
            size_t o = 0;
            for (size_t i = 0; i < vlen && o + 1 < cap; i++) {
                char c = v[i];
                if (c == '%' && i + 2 < vlen && isxdigit((unsigned char)v[i + 1]) &&
                    isxdigit((unsigned char)v[i + 2])) {
                    char hx[3] = {v[i + 1], v[i + 2], 0};
                    c = (char)strtol(hx, NULL, 16);
                    i += 2;
                } else if (c == '+') {
                    c = ' ';
                }
                if ((unsigned char)c >= 0x20 && (unsigned char)c < 0x7f)
                    out[o++] = c;
            }
            out[o] = 0;
            return true;
        }
        q = amp ? amp + 1 : q + seg;
    }
    return false;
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
    return web_ota_busy() || atomic_load(&s_usb_uploading) || usb_printer_job_active() || net_printer_job_active() ||
           scan_service_active();
}

static void handle_post(airprint_http_t *h, const char *path)
{
    if (!authorized_write(h))
        return;
    const esp_partition_t *part = find_slot();
    if (!part || part->size <= sizeof(pfw_header_t) + PFW_MIN_BYTES) {
        send_json(h, "503 Service Unavailable", "{\"error\":\"printer firmware partition unavailable\"}");
        return;
    }
    if (system_busy() || atomic_exchange(&s_flash_busy, true)) {
        send_json(h, "409 Conflict", "{\"error\":\"printer busy\"}");
        return;
    }

    int64_t total = airprint_http_body_length(h);
    if (total < (int64_t)PFW_MIN_BYTES || total > (int64_t)(part->size - sizeof(pfw_header_t))) {
        atomic_store(&s_flash_busy, false);
        send_json(h, "400 Bad Request", "{\"error\":\"invalid firmware size\"}");
        return;
    }

    char pid_str[16], name[48];
    uint16_t pid = 0;
    if (query_param(path, "pid", pid_str, sizeof(pid_str)) && pid_str[0])
        pid = (uint16_t)strtoul(pid_str, NULL, 16);
    if (!query_param(path, "name", name, sizeof(name)) || !name[0])
        snprintf(name, sizeof(name), "sihp-coldboot.dl");

    uint8_t *buf = malloc(PFW_SECTOR_SIZE);
    if (!buf) {
        atomic_store(&s_flash_busy, false);
        send_json(h, "503 Service Unavailable", "{\"error\":\"out of memory\"}");
        return;
    }

    esp_err_t err = esp_partition_erase_range(part, 0, PFW_SECTOR_SIZE);
    size_t erased_end = PFW_SECTOR_SIZE;
    uint32_t crc = 0;
    size_t rem = (size_t)total;
    size_t off = sizeof(pfw_header_t);
    int64_t deadline = esp_timer_get_time() + PFW_UPLOAD_TIMEOUT_US;

    while (rem && err == ESP_OK && esp_timer_get_time() < deadline) {
        size_t want = rem < PFW_SECTOR_SIZE ? rem : PFW_SECTOR_SIZE;
        size_t got = 0;
        while (got < want && esp_timer_get_time() < deadline) {
            int n = airprint_http_read_some(h, buf + got, want - got);
            if (n <= 0) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            got += (size_t)n;
        }
        if (err != ESP_OK || got != want)
            break;

        crc = crc32_update(crc, buf, want);
        size_t aligned = (want + 3u) & ~3u;
        for (size_t k = want; k < aligned; k++)
            buf[k] = 0xff;
        while (off + aligned > erased_end && err == ESP_OK) {
            err = esp_partition_erase_range(part, erased_end, PFW_SECTOR_SIZE);
            erased_end += PFW_SECTOR_SIZE;
        }
        if (err == ESP_OK)
            err = esp_partition_write(part, off, buf, aligned);
        off += want;
        rem -= want;
    }
    free(buf);

    if (err == ESP_OK && rem == 0) {
        pfw_header_t hdr = {0};
        hdr.magic = PFW_MAGIC;
        hdr.vid = 0x03f0;
        hdr.pid = pid;
        hdr.length = (uint32_t)total;
        hdr.crc32 = crc;
        snprintf(hdr.name, sizeof(hdr.name), "%s", name);
        err = esp_partition_write(part, 0, &hdr, sizeof(hdr));
    } else if (err == ESP_OK) {
        err = ESP_ERR_TIMEOUT;
    }

    if (err != ESP_OK) {
        (void)esp_partition_erase_range(part, 0, PFW_SECTOR_SIZE);
        atomic_store(&s_flash_busy, false);
        send_json(h, "400 Bad Request", "{\"error\":\"firmware write failed\"}");
        return;
    }

    set_upload_state("idle", "");
    atomic_store(&s_flash_busy, false);

    usb_printer_info_t uinfo;
    if (usb_printer_get_info(&uinfo))
        printer_fw_maybe_upload_async(&uinfo);

    char resp[384];
    build_status_json(resp, sizeof(resp));
    send_json(h, "200 OK", resp);
}

static void handle_delete(airprint_http_t *h)
{
    if (!authorized_write(h))
        return;
    const esp_partition_t *part = find_slot();
    if (!part) {
        send_json(h, "503 Service Unavailable", "{\"error\":\"printer firmware partition unavailable\"}");
        return;
    }
    if (system_busy() || atomic_exchange(&s_flash_busy, true)) {
        send_json(h, "409 Conflict", "{\"error\":\"printer busy\"}");
        return;
    }
    esp_err_t err = esp_partition_erase_range(part, 0, PFW_SECTOR_SIZE);
    set_upload_state("idle", "");
    atomic_store(&s_flash_busy, false);
    if (err != ESP_OK) {
        send_json(h, "500 Internal Server Error", "{\"error\":\"erase failed\"}");
        return;
    }
    char resp[384];
    build_status_json(resp, sizeof(resp));
    send_json(h, "200 OK", resp);
}

bool printer_fw_http(airprint_http_t *h, const char *method, const char *path)
{
    size_t plen = strcspn(path, "?#");
    if (plen != 15 || strncmp(path, "/api/printer-fw", 15) != 0)
        return false;
    if (!strcmp(method, "GET") || !strcmp(method, "HEAD")) {
        char resp[384];
        build_status_json(resp, sizeof(resp));
        send_json(h, "200 OK", resp);
    } else if (!strcmp(method, "POST")) {
        handle_post(h, path);
    } else if (!strcmp(method, "DELETE")) {
        handle_delete(h);
    } else {
        airprint_http_send_ex(h, "405 Method Not Allowed", "text/plain", "Allow: GET, HEAD, POST, DELETE\r\n", "", 0);
    }
    return true;
}
