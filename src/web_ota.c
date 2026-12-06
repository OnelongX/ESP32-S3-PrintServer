#include "web_ota.h"
#include "local_config.h"
#include "ota_signature.h"
#include "psa/crypto.h"

#ifndef LAN_TOKEN
#define LAN_TOKEN ""
#endif

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "status_led.h"

#define UPLOAD_SLICE 4096
#define CODE_LEN 8
#define CODE_LIFETIME_US (120 * INT64_C(1000000))
#define UPLOAD_LIMIT_US (90 * INT64_C(1000000))
#define IMAGE_DESC_OFFSET (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))

// The ESP32-S3 linker places this immediately after esp_app_desc_t. Require
// the same hardware profile so QEMU images cannot be installed on a real board.
#ifdef PRINTSERVER_QEMU_SELFTEST
#define IMAGE_PROFILE "ESPPRINT/QEMU/1"
#else
#define IMAGE_PROFILE "ESPPRINT/N16R8/1"
#endif
static const char s_profile[] __attribute__((section(".rodata_custom_desc"), aligned(4))) = IMAGE_PROFILE;

static const char *TAG = "web_ota";
static bool (*s_enter)(void);
static void (*s_leave)(void);
static atomic_bool s_busy;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_code;
static int64_t s_expires;
static unsigned s_attempts;

void web_ota_init(bool (*enter)(void), void (*leave)(void))
{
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
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    const char *verify = "unknown";
    if (run && esp_ota_get_state_partition(run, &state) == ESP_OK) {
        if (state == ESP_OTA_IMG_PENDING_VERIFY) verify = "pending";
        if (state == ESP_OTA_IMG_VALID) verify = "valid";
    }
    char body[96];
    snprintf(body, sizeof(body), "%.*s\n%s\n%s\n%s\n", (int)sizeof(esp_app_get_description()->version),
             esp_app_get_description()->version, run ? run->label : "unknown", verify,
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
    return ih.magic == ESP_IMAGE_HEADER_MAGIC && ih.chip_id == ESP_CHIP_ID_ESP32S3 && ih.hash_appended &&
           desc.magic_word == ESP_APP_DESC_MAGIC_WORD &&
           !strncmp(desc.project_name, esp_app_get_description()->project_name, sizeof(desc.project_name));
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
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    esp_err_t err = ESP_ERR_NO_MEM;
    esp_ota_handle_t ota = 0;
    bool open = false;
    const char *message = "设备内存不足。";
    uint8_t *buf = malloc(UPLOAD_SLICE);
    size_t size = (size_t)(total - prefix);
    if (!buf) goto done;
    message = "上传超时或连接中断。";
    err = ESP_ERR_TIMEOUT;
    if (!read_exact(h, buf, UPLOAD_SLICE, deadline)) goto done;
    message = "镜像不匹配。请选择本项目当前板型的 ESP32-S3 应用镜像，不要使用合并版或仿真版。";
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
        if (pos && !read_exact(h, buf, n, deadline)) {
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
    err = esp_ota_set_boot_partition(part);
    if (err != ESP_OK) goto done;
    free(buf);
    ESP_LOGI(TAG, "validated %u bytes in %s; rebooting", (unsigned)size, part->label);
    reply(h, "202 Accepted", "固件校验通过，正在重启并检查新版。");
    vTaskDelay(pdMS_TO_TICKS(1100));
    esp_restart();
    return;
done:
    if (signed_pkg) psa_hash_abort(&hash);
    if (open) esp_ota_abort(ota);
    free(buf);
    s_leave();
    status_led_report_error();
    atomic_store(&s_busy, false);
    ESP_LOGW(TAG, "upload refused or failed: %s", esp_err_to_name(err));
    reply(h, "400 Bad Request", message);
}

static const char page[] =
    "<!doctype html><html lang=zh-CN><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'><title>固件更新 · OnePrint</title>"
    "<style>body{font:1rem system-ui;max-width:34rem;margin:2rem auto;padding:0 1rem}"
    "label{display:block;margin:1rem 0}input,button{display:block;font:inherit;margin-top:.35rem}"
    "progress{width:100%;margin:1rem 0}[hidden]{display:none!important}</style>"
    "<h1>OnePrint · 固件更新</h1><p id=current>正在读取版本…</p>"
    "<p>推荐：选择更高版本的 .espota 签名包，无需串口、按键或验证码。请保持供电。备用方式（裸 .bin）：打开本地串口（115200），长按 BOOT 约 3 秒后松开，查看一次性验证码。"
    "不要长按至 6 秒（那会进入 Wi-Fi 配网）。更新时请不要断电。</p>"
    "<p>仅在可信局域网内使用。裸镜像请选择实机版 <code>usb_host_probe.bin</code>，不要选择合并镜像或 QEMU 文件。</p>"
    "<p><button id=check type=button>检查官方更新</button><button id=install type=button hidden>下载并安装</button></p>"
    "<form id=upload><label>仅裸 .bin 需要 8 位验证码<input id=code type=password inputmode=numeric maxlength=8 pattern='[0-9]{8}' autocomplete=off></label>"
    "<label>固件文件<input id=image type=file accept='.espota,.bin,application/octet-stream' required></label>"
    "<button id=go type=submit disabled>上传并更新</button></form>"
    "<progress id=bar hidden max=100></progress><p id=result role=status></p><p><a href=/>返回设备主页</a></p>"
    "<script src=/update.js defer></script></html>";

static const char script[] =
    "const $=id=>document.getElementById(id);let locked=false, previous='', expected='', offer=null;"
    "async function state(){const r=await fetch('/update/status',{cache:'no-store',signal:AbortSignal.timeout(4500)});"
    "if(!r.ok)throw Error();return (await r.text()).trim().split('\\n')}"
    "function signed(){return /\\.espota$/i.test($('image').files[0]?.name||'')}function show(s){$('current').textContent='固件：'+s[0]+' · 分区 '+s[1]+' · '+({valid:'已确认',pending:'等待确认'}[s[2]]||'未确认')+' · '+({armed:'裸镜像已解锁',uploading:'正在更新',locked:'签名包可更新，裸镜像未解锁'}[s[3]]||'更新状态未知');"
    "if(!locked)$('go').disabled=(!signed()&&s[3]!=='armed')||s[2]==='pending'||s[3]==='uploading'}"
    "setInterval(async()=>{if(!locked)try{show(await state())}catch{}},1200);state().then(show).catch(()=>{});"
    "/* Online OTA helpers */"
    "const official='https://oneprint.cloud', target='esp32s3-n16r8';"
    "function numbers(v){const m=typeof v==='string'&&v.length<32&&/^(\\d+)\\.(\\d+)\\.(\\d+)(?:-[A-Za-z0-9.-]+)?$/.exec(v);if(!m||m.slice(1).some(n=>+n>65535))throw Error();return m.slice(1).map(Number)}"
    "async function onlineBytes(url,max,exact,ms){"
    "const r=await fetch(url,{credentials:'omit',redirect:'error',referrerPolicy:'no-referrer',signal:AbortSignal.timeout(ms)});"
    "const n=Number(r.headers.get('content-length'));if(!r.ok||!Number.isInteger(n)||n<1||n>max||exact&&n!==exact||!r.body)throw Error();"
    "const out=new Uint8Array(n), reader=r.body.getReader();let at=0,ok=false;"
    "try{for(;;){const {done,value}=await reader.read();if(done)break;if(value.length>n-at)throw Error();out.set(value,at);at+=value.length}if(at!==n)throw Error();ok=true;return out}finally{if(!ok)await reader.cancel().catch(()=>{});reader.releaseLock()}}"
    "async function onlineCheck(current){const meta=JSON.parse(new TextDecoder().decode(await onlineBytes(official+'/api/v1/ota/'+target+'/stable.json',1024,0,8000)));"
    "if(meta.schema!==1||meta.target!==target||meta.channel!=='stable')throw Error();const r=meta.release;if(r===null)return null;"
    "if(!r||!Number.isInteger(r.size)||r.size<4236||r.size>4194444||typeof r.sha256!=='string'||!/^[a-f0-9]{64}$/.test(r.sha256)||r.url!==official+'/ota/v1/'+target+'/'+r.sha256+'.espota')throw Error();"
    "const a=numbers(r.version),b=numbers(current), i=a.findIndex((n,j)=>n!==b[j]);return i>=0&&a[i]>b[i]?r:null}"
    "async function onlinePackage(r){const data=await onlineBytes(r.url,4194444,r.size,60000),dec=new TextDecoder();"
    "if(dec.decode(data.subarray(0,8))!=='ESPSIGN1'||dec.decode(data.subarray(8,40)).split('\\0')[0]!==r.version)throw Error();return data}"
    "/* End online OTA helpers */"
    "const wait=ms=>new Promise(r=>setTimeout(r,ms));"
    "async function reboot(){for(let i=0;i<70;i++){await wait(3000);try{const s=await state();show(s);"
    "if(s[1]!==previous&&s[2]==='valid'&&(!expected||expected===s[0])){$('result').textContent='更新完成：'+s[0];locked=false;show(s);return}"
    "if(s[1]!==previous)$('result').textContent='新版已启动，等待设备确认…';}catch{}}"
    "$('result').textContent='未确认更新成功。设备可能已回滚；请刷新查看当前版本。';locked=false;}"
    "$('upload').onsubmit=async e=>{e.preventDefault();if(locked)return;const f=$('image').files[0];"
    "const pkg=signed(),code=$('code').value;if(!f||!pkg&&!/^\\d{8}$/.test(code))return;"
    "let s;try{s=await state()}catch{$('result').textContent='设备离线';return}"
    "if(locked||(!signed()&&s[3]!=='armed')||s[2]==='pending'||s[3]==='uploading')return;previous=s[1];"
    "if(!confirm('确认上传并重启设备？'))return;locked=true;$('go').disabled=true;$('code').value='';"
    "$('bar').hidden=false;$('bar').value=0;$('result').textContent='正在上传…';"
    "expected='';sendPackage(pkg?f:new Blob([code,f]),pkg);};"
    "function sendPackage(body,pkg){$('bar').hidden=false;$('bar').value=0;const sendPkg=(tok,retry=true)=>{const x=new XMLHttpRequest();x.open('POST',pkg?'/update/signed':'/update');x.timeout=115000;"
    "x.setRequestHeader('Content-Type','application/octet-stream');if(tok)x.setRequestHeader('X-Print-Token',tok);"
    "x.upload.onprogress=e=>{if(e.lengthComputable)$('bar').value=Math.round(e.loaded/e.total*100)};"
    "x.onload=()=>{if(x.status===401&&retry){const t=prompt('此设备已启用局域网访问口令，请输入口令：');if(t&&t.trim()){localStorage.setItem('lanToken',t.trim());sendPkg(t.trim(),false);return}};$('result').textContent=/[一-龥]/.test(x.responseText)?x.responseText:'更新请求失败（HTTP '+x.status+'）';if(x.status===202)reboot();else locked=false};"
    "x.onerror=x.ontimeout=()=>{$('result').textContent='连接中断，刷新查看设备状态后再试。';locked=false};"
    "x.send(body);};sendPkg(localStorage.getItem('lanToken')||'');}"
    "$('check').onclick=async()=>{if(locked)return;locked=true;offer=null;$('install').hidden=true;$('go').disabled=true;$('result').textContent='正在检查官方更新…';"
    "try{const s=await state();offer=await onlineCheck(s[0]);$('install').hidden=!offer;$('result').textContent=offer?'可用版本：'+offer.version:'当前无可用的稳定版更新。'}catch{$('result').textContent='检查失败，请确认浏览器可访问 oneprint.cloud。'}finally{locked=false}};"
    "$('install').onclick=async()=>{if(locked||!offer)return;locked=true;$('go').disabled=true;const r=offer;"
    "try{const s=await state();if(s[2]!=='valid'||s[3]==='uploading')throw Error();if(!confirm('确认下载并安装 '+r.version+'？更新会重启设备。')){locked=false;return;}"
    "previous=s[1];expected=r.version;$('result').textContent='正在下载已签名更新包…';const data=await onlinePackage(r);$('result').textContent='正在发送到设备并验证签名…';sendPackage(data,true);}"
    "catch{$('result').textContent='无法下载更新，或设备还未就绪。';locked=false}};";

bool web_ota_http(airprint_http_t *h, const char *method, const char *path)
{
    if (!s_enter) return false;
    if (!strcmp(method, "GET")) {
        if (!strcmp(path, "/update/status")) {
            status(h);
            return true;
        }
        if (!strcmp(path, "/update") || !strcmp(path, "/update.js")) {
            bool js = !strcmp(path, "/update.js");
            airprint_http_send_ex(h, "200 OK", js ? "text/javascript; charset=utf-8" : "text/html; charset=utf-8",
                "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
                "Content-Security-Policy: default-src 'self'; connect-src 'self' https://oneprint.cloud; style-src 'unsafe-inline'; frame-ancestors 'none'; form-action 'none'; base-uri 'none'\r\n",
                js ? script : page, js ? sizeof(script) - 1 : sizeof(page) - 1);
            return true;
        }
    }
    if (!strcmp(method, "POST") && (!strcmp(path, "/update") || !strcmp(path, "/update/signed"))) {
        update(h, !strcmp(path, "/update/signed"));
        return true;
    }
    return false;
}
