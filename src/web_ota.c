#include "web_ota.h"
#include "local_config.h"
#include "ota_signature.h"
#include "ota_page_csp.h"
#include "psa/crypto.h"

#ifndef LAN_TOKEN
#define LAN_TOKEN ""
#endif

#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_heap_caps.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_pthread.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "status_led.h"

#define UPLOAD_SLICE 4096
#define CODE_LEN 8
#define CODE_LIFETIME_US (120 * INT64_C(1000000))
// A cloud OTA downloads a 2.2 MB image over the internet; 90 s only allows
// about 25 KB/s and times out on slow cross-border links. Keep a bound, but
// one that also works with a CDN-less origin.
#define UPLOAD_LIMIT_US (300 * INT64_C(1000000))
#define IMAGE_DESC_OFFSET (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))

// The linker places this immediately after esp_app_desc_t. Require the same
// hardware profile so S3/QEMU/WROOM32 images cannot be cross-flashed via OTA.
#ifdef PRINTSERVER_QEMU_SELFTEST
#define IMAGE_PROFILE "ESPPRINT/QEMU/1"
#define EXPECTED_CHIP_ID ESP_CHIP_ID_ESP32S3
#define EXPECTED_BOARD_LABEL "ESP32-S3"
#elif defined(CONFIG_IDF_TARGET_ESP32)
#define IMAGE_PROFILE "ESPPRINT/WROOM32/1"
#define EXPECTED_CHIP_ID ESP_CHIP_ID_ESP32
#define EXPECTED_BOARD_LABEL "ESP32-WROOM-32"
#else
#define IMAGE_PROFILE "ESPPRINT/N16R8/1"
#define EXPECTED_CHIP_ID ESP_CHIP_ID_ESP32S3
#define EXPECTED_BOARD_LABEL "ESP32-S3"
#endif
static const char s_profile[] __attribute__((section(".rodata_custom_desc"), aligned(4))) = IMAGE_PROFILE;

static const char *TAG = "web_ota";
static bool (*s_enter)(void);
static void (*s_leave)(void);
static atomic_bool s_busy;
static atomic_uint s_worker_failures;
static atomic_int s_verify_state;
static const char *s_slot;

unsigned web_ota_worker_failures(void) { return atomic_load(&s_worker_failures); }

// Only the internal-stack boot and confirmation tasks read OTA flash metadata.
// Upload authorization still verifies the running partition independently.
void web_ota_refresh_status(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    int value = ESP_OTA_IMG_UNDEFINED;
    if (run && esp_ota_get_state_partition(run, &state) == ESP_OK) value = state;
    atomic_store(&s_verify_state, value);
}
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_code;
static int64_t s_expires;
static unsigned s_attempts;

void web_ota_init(bool (*enter)(void), void (*leave)(void))
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    s_slot = run ? run->label : "unknown";
    web_ota_refresh_status();
    s_enter = enter;
    s_leave = leave;
}

bool web_ota_busy(void)
{
    return atomic_load(&s_busy);
}

bool web_ota_arm(void)
{
    if (!s_enter || !airprint_web_listening()) return false;
    uint32_t code = esp_random() % 100000000;
    int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_mux);
    bool ok = !web_ota_busy();
    if (ok) {
        s_code = code;
        s_expires = now + CODE_LIFETIME_US;
        s_attempts = 5;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (ok) {
        // Local UART only, not the debug log hook, HTTP, or NVS.
        printf("OTA one-time code: %08" PRIu32 " (valid for 120 seconds)\n", code);
        fflush(stdout);
    }
    return ok;
}

bool web_ota_armed(void)
{
    int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_mux);
    bool ok = s_attempts && now < s_expires;
    taskEXIT_CRITICAL(&s_mux);
    return ok;
}

static bool authorize(const uint8_t *digits)
{
    uint32_t code = 0;
    bool numeric = true;
    for (size_t i = 0; i < CODE_LEN; ++i) {
        numeric &= digits[i] >= '0' && digits[i] <= '9';
        code = code * 10 + (uint32_t)(digits[i] - '0');
    }
    int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_mux);
    bool ok = false;
    if (!web_ota_busy() && s_attempts && now < s_expires) {
        --s_attempts;
        if (numeric && code == s_code && !atomic_exchange(&s_busy, true)) {
            s_attempts = 0;
            ok = true;
        }
        if (!s_attempts) s_code = 0;
    }
    taskEXIT_CRITICAL(&s_mux);
    return ok;
}

static void reply(airprint_http_t *h, const char *status, const char *message)
{
    airprint_http_close_after_response(h);
    airprint_http_send_ex(h, status, "text/plain; charset=utf-8", "Cache-Control: no-store\r\n", message, strlen(message));
}

static void status(airprint_http_t *h)
{
    int state = atomic_load(&s_verify_state);
    const char *verify = state == ESP_OTA_IMG_VALID ? "valid" :
                         state == ESP_OTA_IMG_PENDING_VERIFY ? "pending" : "unknown";
    char body[96];
    snprintf(body, sizeof(body), "%.*s\n%s\n%s\n%s\n", (int)sizeof(esp_app_get_description()->version),
             esp_app_get_description()->version, s_slot, verify,
             web_ota_busy() ? "uploading" : web_ota_armed() ? "armed" : "locked");
    reply(h, "200 OK", body);
}

static bool read_exact(airprint_http_t *h, void *buf, size_t len, int64_t deadline)
{
    size_t got = 0;
    while (got < len && esp_timer_get_time() < deadline) {
        int n = airprint_http_read_some(h, (uint8_t *)buf + got, len - got);
        if (n <= 0) return false;
        got += (size_t)n;
    }
    return got == len && esp_timer_get_time() < deadline;
}

static bool check_image(const uint8_t *p)
{
    esp_image_header_t ih;
    esp_app_desc_t desc;
    memcpy(&ih, p, sizeof(ih));
    memcpy(&desc, p + IMAGE_DESC_OFFSET, sizeof(desc));
    const volatile char *running_profile = s_profile;  // Keep the descriptor in the binary.
    for (size_t i = 0; i < sizeof(s_profile); ++i)
        if (p[IMAGE_DESC_OFFSET + sizeof(desc) + i] != (uint8_t)running_profile[i]) return false;
    return ih.magic == ESP_IMAGE_HEADER_MAGIC && ih.chip_id == EXPECTED_CHIP_ID && ih.hash_appended &&
           desc.magic_word == ESP_APP_DESC_MAGIC_WORD &&
           !strncmp(desc.project_name, esp_app_get_description()->project_name, sizeof(desc.project_name));
}

typedef bool (*ota_reader_t)(void *, void *, size_t, int64_t);
static atomic_bool s_force_released;
void web_ota_force_release(void)
{
    if (!atomic_load(&s_busy)) return;
    atomic_store(&s_force_released, true);
    if (s_leave) s_leave();
    atomic_store(&s_busy, false);
}
static const char *install(const esp_partition_t *part, size_t size, bool signed_pkg,
                           const uint8_t auth[OTA_SIGNED_PREFIX], int64_t deadline,
                           ota_reader_t reader, bool (*finish)(void *), void *ctx)
{
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    esp_err_t err = ESP_ERR_NO_MEM;
    esp_ota_handle_t ota = 0;
    bool open = false;
    const char *message = "设备内存不足。";
    uint8_t *buf = malloc(UPLOAD_SLICE);
    if (!buf) goto done;
    message = "上传超时或连接中断。";
    err = ESP_ERR_TIMEOUT;
    if (!reader(ctx, buf, UPLOAD_SLICE, deadline)) goto done;
    message = "镜像不匹配。请选择本项目当前板型的 " EXPECTED_BOARD_LABEL " 应用镜像，不要使用合并版或仿真版。";
    err = ESP_ERR_OTA_VALIDATE_FAILED;
    if (!check_image(buf) || (signed_pkg && memcmp(auth+8,
            buf+IMAGE_DESC_OFFSET+offsetof(esp_app_desc_t,version),32))) goto done;
    // Erase as we go, rather than stalling the connection while erasing 4 MiB.
    message = "无法写入备用 OTA 分区。";
    if (signed_pkg && psa_hash_setup(&hash,PSA_ALG_SHA_256)!=PSA_SUCCESS) {
        err=ESP_FAIL; goto done;
    }
    err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
    if (err != ESP_OK) goto done;
    open = true;
    for (size_t pos = 0; pos < size;) {
        size_t n = size - pos < UPLOAD_SLICE ? size - pos : UPLOAD_SLICE;
        if (pos && !reader(ctx, buf, n, deadline)) {
            message = "上传超时或连接中断。";
            err = ESP_ERR_TIMEOUT;
            goto done;
        }
        // Verify the actual incoming content, independently of the bootloader's
        // debugger-dependent verification settings. Exclude only the ESP hash trailer.
        if (signed_pkg && pos<size-32) {
            size_t take=n<size-32-pos ? n : size-32-pos;
            if (psa_hash_update(&hash,buf,take)!=PSA_SUCCESS) { err=ESP_FAIL; goto done; }
        }
        err = esp_ota_write(ota, buf, n);
        if (err != ESP_OK) goto done;
        pos += n;
    }
    if (esp_timer_get_time() >= deadline) {
        message = "上传超时，请重新解锁后再试。";
        err = ESP_ERR_TIMEOUT;
        goto done;
    }
    if (signed_pkg) {
        uint8_t digest[32]; size_t written=0;
        if (psa_hash_finish(&hash,digest,sizeof(digest),&written)!=PSA_SUCCESS || written!=32 ||
            memcmp(digest,auth+44,32)) {
            err=ESP_ERR_OTA_VALIDATE_FAILED; message="镜像与签名摘要不一致，已拒绝。"; goto done;
        }
    }
    err = esp_ota_end(ota);
    open = false;
    message = "镜像校验失败，当前固件未切换。";
    if (err != ESP_OK) goto done;
    // IDF validates against the entire slot. Also require the exact received
    // length so old unwritten flash can't supply a truncated image's tail.
    esp_image_metadata_t meta;
    const esp_partition_pos_t uploaded = {.offset = part->address, .size = (uint32_t)size};
    err = esp_image_get_metadata(&uploaded, &meta);
    if (err != ESP_OK || meta.image_len != size || (signed_pkg && memcmp(meta.image_digest,auth+44,32))) {
        err = ESP_ERR_OTA_VALIDATE_FAILED;
        goto done;
    }
    message = "无法设置新启动分区。";
    if (finish && !finish(ctx)) { err = ESP_ERR_OTA_VALIDATE_FAILED; goto done; }
    err = esp_ota_set_boot_partition(part);
    if (err != ESP_OK) goto done;
    free(buf);
    return NULL; // Gate remains held until reboot.
done:
    if (signed_pkg) psa_hash_abort(&hash);
    if (open) esp_ota_abort(ota);
    free(buf);
    // A watchdog may already have reopened the gate; never release it twice.
    if (!atomic_exchange(&s_force_released, false)) s_leave();
    status_led_report_error();
    atomic_store(&s_busy, false);
    ESP_LOGW(TAG, "upload refused or failed: %s", esp_err_to_name(err));
    return message;
}

static bool local_read(void *ctx, void *buf, size_t len, int64_t deadline)
{
    return read_exact(ctx, buf, len, deadline);
}

const char *web_ota_signed_stream(size_t total, ota_reader_t reader, bool (*finish)(void *), void *ctx)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (!s_enter || !part || !run || part->address == run->address ||
        total < OTA_SIGNED_PREFIX + UPLOAD_SLICE || total > part->size + OTA_SIGNED_PREFIX ||
        esp_ota_get_state_partition(run, &state) != ESP_OK || state != ESP_OTA_IMG_VALID)
        return "not_ready";
    int64_t deadline = esp_timer_get_time() + UPLOAD_LIMIT_US;
    uint8_t auth[OTA_SIGNED_PREFIX];
    if (!reader(ctx, auth, sizeof auth, deadline) ||
        !ota_signed_header(auth, total - sizeof auth, esp_app_get_description()->version)) return "signature_or_version";
    if (atomic_exchange(&s_busy, true)) return "busy";
    if (!s_enter()) { atomic_store(&s_busy, false); return "busy"; }
    return install(part, total - sizeof auth, true, auth, deadline, reader, finish, ctx);
}

// Recovery portal upload: any signed release, including the running version.
const char *web_ota_signed_recovery(size_t total, ota_reader_t reader, bool (*finish)(void *), void *ctx)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (!part || !run || part->address == run->address ||
        total < OTA_SIGNED_PREFIX + UPLOAD_SLICE || total > part->size + OTA_SIGNED_PREFIX)
        return "not_ready";
    int64_t deadline = esp_timer_get_time() + UPLOAD_LIMIT_US;
    uint8_t auth[OTA_SIGNED_PREFIX];
    if (!reader(ctx, auth, sizeof auth, deadline) || !ota_signed_header_any(auth, total - sizeof auth))
        return "signature";
    if (atomic_exchange(&s_busy, true)) return "busy";
    if (s_enter) {
        if (!s_enter()) { atomic_store(&s_busy, false); return "busy"; }
    } else {
        // No print/scan gate is mounted in the setup portal; skip s_leave.
        atomic_store(&s_force_released, true);
    }
    return install(part, total - sizeof auth, true, auth, deadline, reader, finish, ctx);
}

// A physically issued, single-use code may authorize a local cloud enrollment.
bool web_ota_consume_code(const uint8_t digits[8])
{
    if (!authorize(digits)) return false;
    atomic_store(&s_busy, false);
    return true;
}

static void update(airprint_http_t *h, bool signed_pkg)
{
    if (LAN_TOKEN[0] && !airprint_token_matches(LAN_TOKEN, airprint_http_auth_token(h))) {
        airprint_http_close_after_response(h);
        static const char unauth[] = "访问口令无效或未提供。";
        airprint_http_send_ex(h, "401 Unauthorized", "text/plain; charset=utf-8",
                              "WWW-Authenticate: Bearer realm=\"ESPPrint\"\r\nCache-Control: no-store\r\n",
                              unauth, sizeof(unauth) - 1);
        return;
    }
    if (strcmp(airprint_http_content_type(h), "application/octet-stream")) {
        reply(h, "415 Unsupported Media Type", "请使用固件更新网页上传应用镜像。");
        return;
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    int64_t total = airprint_http_body_length(h);
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (!part || !run || part->address == run->address) {
        reply(h, "503 Service Unavailable", "没有可用的备用 OTA 分区。");
        return;
    }
    const size_t prefix = signed_pkg ? OTA_SIGNED_PREFIX : CODE_LEN;
    if (total < (int64_t)prefix + UPLOAD_SLICE || total > (int64_t)part->size + (int64_t)prefix) {
        reply(h, "400 Bad Request", "文件大小不正确。请选择应用 .bin，而不是整片合并镜像。");
        return;
    }
    if (!signed_pkg && !web_ota_armed()) {
        reply(h, "403 Forbidden", "更新未解锁，请在板子上长按 BOOT 获取一次性验证码。");
        return;
    }
    int64_t deadline = esp_timer_get_time() + UPLOAD_LIMIT_US;
    uint8_t auth[OTA_SIGNED_PREFIX];
    if (!read_exact(h, auth, prefix, deadline)) {
        reply(h,"400 Bad Request","更新请求不完整。"); return;
    }
    if (signed_pkg) {
        esp_ota_img_states_t state;
        if (esp_ota_get_state_partition(run,&state)!=ESP_OK || state!=ESP_OTA_IMG_VALID) {
            reply(h,"409 Conflict","请先等待当前固件完成启动确认。"); return;
        }
        if (!ota_signed_header(auth,(uint32_t)(total-prefix),esp_app_get_description()->version)) {
            reply(h,"403 Forbidden","签名或版本不匹配：仅接受本设备信任的、更高版本的签名包。"); return;
        }
        if (atomic_exchange(&s_busy,true)) { reply(h,"409 Conflict","设备正在更新。"); return; }
    } else if (!authorize(auth)) {
        reply(h, "403 Forbidden", "验证码错误、已过期或已使用。");
        return;
    }
    if (!s_enter()) {
        atomic_store(&s_busy, false);
        reply(h, "409 Conflict", "打印或扫描正在进行，请等待完成后重新解锁。");
        return;
    }
    const char *error = install(part, (size_t)(total-prefix), signed_pkg, auth, deadline, local_read, NULL, h);
    if (error) { reply(h, "400 Bad Request", error); return; }
    reply(h, "202 Accepted", "固件校验通过，正在重启并检查新版。");
    vTaskDelay(pdMS_TO_TICKS(1100));
    esp_restart();
}

// Self-contained UI, independent of the workbench and other requests.
extern const uint8_t ota_page_start[] asm("_binary_ota_page_html_start");
extern const uint8_t ota_page_end[] asm("_binary_ota_page_html_end");

static void update_page(airprint_http_t *h)
{
    airprint_http_send_ex(h, "200 OK", "text/html; charset=utf-8",
        "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
        "Content-Security-Policy: " OTA_PAGE_CSP "\r\n",
        ota_page_start, (size_t)(ota_page_end - ota_page_start));
}

static bool web_ota_dispatch(airprint_http_t *h, const char *method, const char *path)
{
    if (!s_enter) return false;
    if ((!strcmp(method, "GET") || !strcmp(method, "HEAD")) && !strcmp(path, "/update")) {
        update_page(h);
        return true;
    }
    if (!strcmp(method, "POST") && (!strcmp(path, "/update") || !strcmp(path, "/update/signed"))) {
        update(h, !strcmp(path, "/update/signed"));
        return true;
    }
    return false;
}

// OTA upload touches flash (esp_ota_*). Run the endpoint body on an
// internal stack so a PSRAM connection thread never freezes the cache while
// running on its own external-RAM stack.
typedef struct {
    airprint_http_t *h;
    const char *method;
    const char *path;
    bool handled;
} ota_dispatch_t;

static void *ota_dispatch_thread(void *arg)
{
    ota_dispatch_t *d = arg;
    d->handled = web_ota_dispatch(d->h, d->method, d->path);
    return NULL;
}

bool web_ota_http(airprint_http_t *h, const char *method, const char *path)
{
    if (!s_enter) return false;
    if (!strcmp(method, "GET") && !strcmp(path, "/update/status")) {
        status(h);
        return true;
    }
    if (strcmp(path, "/update") && strcmp(path, "/update/signed"))
        return false;
    // On PSRAM-less targets the caller connection stack is already in internal RAM.
    if (!heap_caps_get_total_size(MALLOC_CAP_SPIRAM))
        return web_ota_dispatch(h, method, path);
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.stack_alloc_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    pthread_attr_t attr;
    if (esp_pthread_set_cfg(&cfg) != ESP_OK || pthread_attr_init(&attr) != 0)
        goto unavailable;
    ota_dispatch_t d = {.h = h, .method = method, .path = path, .handled = false};
    pthread_t th;
    bool created = pthread_attr_setstacksize(&attr, 8 * 1024) == 0 &&
                   pthread_create(&th, &attr, ota_dispatch_thread, &d) == 0;
    pthread_attr_destroy(&attr);
    if (created) {
        pthread_join(th, NULL);
        return d.handled;
    }
unavailable:
    atomic_fetch_add(&s_worker_failures, 1);
    ESP_LOGW(TAG, "OTA worker unavailable, largest internal block %u",
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    reply(h, "503 Service Unavailable", "OTA worker unavailable");
    return true;
}
