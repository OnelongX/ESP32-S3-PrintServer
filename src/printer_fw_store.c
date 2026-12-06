// User-uploaded cold-boot printer firmware slot (Flash partition "prn_fw").
// Never bundles proprietary vendor binaries; users upload their own sihp*.dl
// via the Web Workbench when pairing RAM-firmware HP LaserJet 1020/1018 models.
#include "printer_fw_store.h"
#include "printer_fw_policy.h"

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
#define PFW_SEND_TIMEOUT_US (25 * INT64_C(1000000))
#define PFW_READY_TIMEOUT_US (8 * INT64_C(1000000))
#define PFW_STATUS_SIZE 1024u

typedef struct {
    uint32_t magic;
    uint16_t vid;
    uint16_t pid;
    uint32_t length;
    uint32_t crc32;
    char name[48];
} pfw_header_t;

_Static_assert(sizeof(pfw_header_t) == 64, "pfw_header_t must remain 64 bytes");

// Serializes flash I/O (including status reads) with initialization. Never hold
// this from an attach callback or while waiting for the shared USB job gate.
static atomic_bool s_slot_busy;
static atomic_bool s_worker_pending;
static portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    unsigned generation;
    bool attempted;
    bool ready;
    const char *state;
    const char *error;
} s_status = {.state = "idle", .error = ""};

static void set_status(unsigned generation, const char *state, const char *error, bool attempted, bool ready)
{
    taskENTER_CRITICAL(&s_status_mux);
    s_status.generation = generation;
    s_status.state = state;
    s_status.error = error;
    s_status.attempted = attempted;
    s_status.ready = ready;
    taskEXIT_CRITICAL(&s_status_mux);
    events_poke();
}

static bool known_ready(const usb_printer_info_t *info)
{
    taskENTER_CRITICAL(&s_status_mux);
    bool ready = s_status.generation == info->generation && s_status.ready;
    taskEXIT_CRITICAL(&s_status_mux);
    return ready || printer_fw_has_version(info->device_id);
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

static bool load_header(const esp_partition_t *part, pfw_header_t *hdr, bool verify_crc)
{
    if (!part || part->size < sizeof(*hdr) + PFW_MIN_BYTES)
        return false;
    pfw_header_t h;
    if (esp_partition_read(part, 0, &h, sizeof(h)) != ESP_OK)
        return false;
    if (h.magic != PFW_MAGIC || h.length < PFW_MIN_BYTES || h.length > part->size - sizeof(h))
        return false;
    h.name[sizeof(h.name) - 1] = 0;
    for (char *c = h.name; *c; ++c)
        if ((unsigned char)*c < 0x20 || (unsigned char)*c > 0x7e) *c = '_';
    if (!verify_crc) {
        *hdr = h;
        return true;
    }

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

static esp_err_t read_ready_id(bool *ready)
{
    char id[1023];
    esp_err_t err = usb_printer_job_device_id(id, sizeof(id));
    *ready = err == ESP_OK && printer_fw_has_version(id);
    return err;
}

static esp_err_t prepare_owned(const usb_printer_info_t *info)
{
    unsigned gen = info->generation;
    if (!usb_printer_job_ready()) return ESP_ERR_INVALID_STATE;
    if (known_ready(info)) return ESP_OK;

    taskENTER_CRITICAL(&s_status_mux);
    bool attempted = s_status.generation == gen && s_status.attempted;
    taskEXIT_CRITICAL(&s_status_mux);

    // Recheck the live ID even after a failed/timed-out attempt. It could have
    // finished since the previous job, but never resend blindly on this attach.
    bool ready;
    esp_err_t id_result = read_ready_id(&ready);
    if (ready) {
        set_status(gen, "ok", "", attempted, true);
        return ESP_OK;
    }
    if (!usb_printer_job_ready() || attempted) return ESP_ERR_INVALID_STATE;
    if (id_result != ESP_OK) {
        set_status(gen, "failed", "device_id_unavailable", false, false);
        return id_result;
    }

    const esp_partition_t *part = find_slot();
    pfw_header_t hdr;
    if (!part || !load_header(part, &hdr, true)) {
        set_status(gen, "failed", part ? "missing_or_invalid" : "no_partition", false, false);
        return ESP_ERR_NOT_FOUND;
    }
    if (!printer_fw_binding_matches(hdr.vid, hdr.pid, info->vid, info->pid)) {
        set_status(gen, "failed", "wrong_model", false, false);
        return ESP_ERR_NOT_SUPPORTED;
    }

    uint8_t *buf = malloc(PFW_SECTOR_SIZE);
    if (!buf) {
        set_status(gen, "failed", "no_memory", false, false);
        return ESP_ERR_NO_MEM;
    }
    set_status(gen, "uploading", "", true, false);
    ESP_LOGI(TAG, "sending %lu-byte cold-start firmware to %04x:%04x", (unsigned long)hdr.length,
             info->vid, info->pid);
    int64_t deadline = esp_timer_get_time() + PFW_SEND_TIMEOUT_US;
    esp_err_t err = ESP_OK;
    for (size_t off = sizeof(hdr), rem = hdr.length; rem && err == ESP_OK;) {
        if (esp_timer_get_time() >= deadline) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        size_t take = rem < PFW_SECTOR_SIZE ? rem : PFW_SECTOR_SIZE;
        err = esp_partition_read(part, off, buf, take);
        if (err == ESP_OK) err = usb_printer_write(buf, take);
        off += take;
        rem -= take;
    }
    free(buf);
    if (err == ESP_OK)
        err = esp_timer_get_time() < deadline ? usb_printer_flush() : ESP_ERR_TIMEOUT;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "cold-start transfer failed: %s", esp_err_to_name(err));
        set_status(gen, "failed", "transfer_failed", true, false);
        return err;
    }

    // A successful bulk transfer is not proof the printer is ready to accept
    // pages. Keep ownership through the bounded readiness check as well.
    set_status(gen, "verifying", "", true, false);
    deadline = esp_timer_get_time() + PFW_READY_TIMEOUT_US;
    while (usb_printer_job_ready() && esp_timer_get_time() < deadline) {
        if (read_ready_id(&ready) == ESP_OK && ready) {
            set_status(gen, "ok", "", true, true);
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    set_status(gen, "unconfirmed", "ready_not_confirmed", true, false);
    return ESP_ERR_TIMEOUT;
}

esp_err_t printer_fw_prepare_owned(const usb_printer_info_t *info)
{
    if (known_ready(info)) return ESP_OK;
    // A status poll may briefly own the slot. Wait for it (or for a file being
    // saved) with a bound; the USB gate remains owned by this print job.
    int64_t deadline = esp_timer_get_time() + PFW_UPLOAD_TIMEOUT_US;
    while (atomic_exchange(&s_slot_busy, true)) {
        if (!usb_printer_job_ready()) return ESP_ERR_INVALID_STATE;
        if (esp_timer_get_time() >= deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    esp_err_t err = prepare_owned(info);
    atomic_store(&s_slot_busy, false);
    return err;
}

static unsigned s_worker_generation;

static void fw_upload_task(void *arg)
{
    (void)arg;
    usb_printer_prepare_firmware(s_worker_generation);
    atomic_store(&s_worker_pending, false);
    vTaskDelete(NULL);
}

void printer_fw_maybe_upload_async(const usb_printer_info_t *info)
{
    if (!info || !printer_fw_model_supported(info->vid, info->pid) || known_ready(info) ||
        atomic_exchange(&s_worker_pending, true))
        return;
    s_worker_generation = info->generation;
    if (xTaskCreatePinnedToCore(fw_upload_task, "fw_upload", 4096, NULL, 4, NULL, 1) != pdPASS)
        atomic_store(&s_worker_pending, false);
}

static void send_json(airprint_http_t *h, const char *status, const char *body)
{
    airprint_http_send_ex(h, status, "application/json", "Cache-Control: no-store\r\n", body, strlen(body));
}

static void build_status_json(char *buf, size_t n, bool slot_owned)
{
    const esp_partition_t *part = find_slot();
    pfw_header_t hdr = {0};
    bool slot_busy = !slot_owned && atomic_exchange(&s_slot_busy, true);
    bool stored = !slot_busy && part && load_header(part, &hdr, false);
    if (!slot_owned && !slot_busy) atomic_store(&s_slot_busy, false);

    usb_printer_info_t uinfo;
    bool connected = usb_printer_get_info(&uinfo);
    bool usb_supported = connected && printer_fw_model_supported(uinfo.vid, uinfo.pid);
    const char *last_up = "idle", *last_err = "";
    if (usb_supported) {
        taskENTER_CRITICAL(&s_status_mux);
        if (s_status.generation == uinfo.generation) {
            last_up = s_status.state;
            last_err = s_status.error;
        }
        taskEXIT_CRITICAL(&s_status_mux);
        if (printer_fw_has_version(uinfo.device_id)) last_up = "ok";
    }

    size_t p = 0;
#define PUT(...) do { \
    int written = snprintf(buf + p, n - p, __VA_ARGS__); \
    if (written < 0 || (size_t)written >= n - p) { \
        snprintf(buf, n, "{\"error\":\"status_overflow\"}"); \
        return; \
    } \
    p += (size_t)written; \
} while (0)
#define STR(s) (p = events_json_str(buf, p, n, (s)))
    PUT("{\"supported\":%s,\"stored\":%s,\"vid\":%u,\"pid\":%u,\"name\":", part ? "true" : "false",
        stored ? "true" : "false", stored ? (unsigned)hdr.vid : 0u, stored ? (unsigned)hdr.pid : 0u);
    STR(stored ? hdr.name : "");
    PUT(",\"size\":%lu,\"crc32\":\"%08lx\",\"usb_needs_fw\":%s,\"last_upload\":",
        stored ? (unsigned long)hdr.length : 0ul, stored ? (unsigned long)hdr.crc32 : 0ul,
        usb_supported && strcmp(last_up, "ok") ? "true" : "false");
    STR(last_up);
    PUT(",\"last_error\":");
    STR(last_err);
    PUT(",\"busy\":%s,\"legacy_unbound\":%s,\"usb_connected\":%s,\"usb_pid\":%u,\"models\":[",
        slot_busy ? "true" : "false",
        stored && !printer_fw_model_supported(hdr.vid, hdr.pid) ? "true" : "false",
        connected ? "true" : "false", usb_supported ? (unsigned)uinfo.pid : 0u);
    size_t count;
    const printer_fw_model_t *models = printer_fw_models(&count);
    for (size_t i = 0; i < count; ++i) {
        PUT("%s{\"pid\":%u,\"name\":", i ? "," : "", (unsigned)models[i].pid);
        STR(models[i].model);
        PUT("}");
    }
    PUT("]}");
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
                if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e) c = '_';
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
    return web_ota_busy() || usb_printer_job_active() || net_printer_job_active() ||
           scan_service_active();
}

static void handle_post(airprint_http_t *h, const char *path)
{
    if (!authorized_write(h))
        return;
    const char *type = airprint_http_content_type(h);
    if (!type || strcmp(type, "application/octet-stream") != 0) {
        send_json(h, "415 Unsupported Media Type", "{\"error\":\"invalid_media_type\"}");
        return;
    }
    const esp_partition_t *part = find_slot();
    if (!part || part->size < sizeof(pfw_header_t) + PFW_MIN_BYTES) {
        send_json(h, "503 Service Unavailable", "{\"error\":\"no_partition\"}");
        return;
    }
    // Reject incompatible requests before touching the existing file.
    char pid_str[16], name[48];
    uint16_t pid;
    if (!query_param(path, "pid", pid_str, sizeof(pid_str)) || !printer_fw_parse_pid(pid_str, &pid)) {
        send_json(h, "400 Bad Request", "{\"error\":\"model_required\"}");
        return;
    }
    if (!query_param(path, "name", name, sizeof(name)) || !name[0])
        snprintf(name, sizeof(name), "sihp-coldboot.dl");
    usb_printer_info_t info;
    if (usb_printer_get_info(&info) && !printer_fw_binding_matches(PFW_HP_VID, pid, info.vid, info.pid)) {
        send_json(h, "409 Conflict", "{\"error\":\"wrong_model\"}");
        return;
    }
    int64_t total = airprint_http_body_length(h);
    if (total < (int64_t)PFW_MIN_BYTES || total > (int64_t)(part->size - sizeof(pfw_header_t))) {
        send_json(h, "400 Bad Request", "{\"error\":\"invalid_size\"}");
        return;
    }
    if (system_busy() || atomic_exchange(&s_slot_busy, true)) {
        send_json(h, "409 Conflict", "{\"error\":\"busy\"}");
        return;
    }

    uint8_t *buf = malloc(PFW_SECTOR_SIZE);
    if (!buf) {
        atomic_store(&s_slot_busy, false);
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
        hdr.vid = PFW_HP_VID;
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
        atomic_store(&s_slot_busy, false);
        send_json(h, "400 Bad Request", "{\"error\":\"write_failed\"}");
        return;
    }

    // Return the committed metadata even if initialization grabs the slot
    // immediately. Do not hold the slot while sending the HTTP reply.
    char resp[PFW_STATUS_SIZE];
    build_status_json(resp, sizeof(resp), true);
    atomic_store(&s_slot_busy, false);
    usb_printer_info_t uinfo;
    if (usb_printer_get_info(&uinfo)) printer_fw_maybe_upload_async(&uinfo);
    send_json(h, "200 OK", resp);
}

static void handle_delete(airprint_http_t *h)
{
    if (!authorized_write(h))
        return;
    const esp_partition_t *part = find_slot();
    if (!part) {
        send_json(h, "503 Service Unavailable", "{\"error\":\"no_partition\"}");
        return;
    }
    if (system_busy() || atomic_exchange(&s_slot_busy, true)) {
        send_json(h, "409 Conflict", "{\"error\":\"busy\"}");
        return;
    }
    esp_err_t err = esp_partition_erase_range(part, 0, PFW_SECTOR_SIZE);
    if (err != ESP_OK) {
        atomic_store(&s_slot_busy, false);
        send_json(h, "500 Internal Server Error", "{\"error\":\"erase failed\"}");
        return;
    }
    char resp[PFW_STATUS_SIZE];
    build_status_json(resp, sizeof(resp), true);
    atomic_store(&s_slot_busy, false);
    send_json(h, "200 OK", resp);
}

bool printer_fw_http(airprint_http_t *h, const char *method, const char *path)
{
    size_t plen = strcspn(path, "?#");
    if (plen != 15 || strncmp(path, "/api/printer-fw", 15) != 0)
        return false;
    if (!strcmp(method, "GET") || !strcmp(method, "HEAD")) {
        char resp[PFW_STATUS_SIZE];
        build_status_json(resp, sizeof(resp), false);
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
