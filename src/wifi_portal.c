#include "wifi_portal.h"
#include "wifi_setup_store.h"
#include "access_control.h"
#include "admin_auth.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "ota_signature.h"
#include "web_ota.h"

static httpd_handle_t s_http;
static esp_netif_t *s_sta;
static uint32_t s_ap_ip;
static char s_token[WIFI_SETUP_TOKEN_BYTES + 1];
static char s_ip[16];
static wifi_setup_config_t s_next;
static wifi_setup_network_t s_current;
static bool s_has_wifi, s_reuse_wifi, s_physical, s_private_ap;
static char s_default_host[WIFI_SETUP_HOST_MAX + 1], s_default_name[WIFI_SETUP_NAME_MAX + 1];
static atomic_int s_state;
enum { FORM, STAGING, QUEUED, TESTING, FAILED, SAVED };

static esp_err_t open_ap_client(httpd_handle_t server, int fd)
{
    (void)server;
    struct sockaddr_storage local;
    socklen_t len = sizeof(local);
    if (getsockname(fd, (struct sockaddr *)&local, &len))
        return ESP_FAIL;
    uint32_t destination = 0;
    if (local.ss_family == AF_INET)
        destination = ((struct sockaddr_in *)&local)->sin_addr.s_addr;
#if CONFIG_LWIP_IPV6
    if (local.ss_family == AF_INET6) {
        const struct in6_addr *address = &((struct sockaddr_in6 *)&local)->sin6_addr;
        if (IN6_IS_ADDR_V4MAPPED(address))
            memcpy(&destination, ((const uint8_t *)address) + 12, sizeof(destination));
    }
#endif
    if (destination != s_ap_ip)
        return ESP_FAIL;
    // If the router happened to give STA the same IPv4 address as the AP,
    // err on the side of not serving the form at all during that overlap.
    esp_netif_ip_info_t sta;
    if (s_sta && esp_netif_is_netif_up(s_sta) && esp_netif_get_ip_info(s_sta, &sta) == ESP_OK && sta.ip.addr == s_ap_ip)
        return ESP_FAIL;
    return ESP_OK;
}

static bool local_host(httpd_req_t *r)
{
    char host[24];
    return httpd_req_get_hdr_value_str(r, "Host", host, sizeof(host)) == ESP_OK &&
           (!strcmp(host, WIFI_SETUP_IP) || !strcmp(host, WIFI_SETUP_IP ":80") ||
            !strcmp(host, WIFI_SETUP_IP ":8080"));
}

static void headers(httpd_req_t *r)
{
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    httpd_resp_set_hdr(r, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(r, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(r, "Content-Security-Policy",
                      "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'; base-uri 'none'");
}

static esp_err_t text(httpd_req_t *r, const char *status, const char *message)
{
    headers(r);
    httpd_resp_set_status(r, status);
    httpd_resp_set_type(r, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(r, message);
}

// The HTTP task alone requests a refresh and reads published results. Only
// the provisioning task writes while SCAN_PENDING/BUSY: no page references
// the rows in those states. Reopening the form reuses the last snapshot.
enum { SCAN_PENDING, SCAN_BUSY, SCAN_READY, SCAN_ERROR };
static atomic_int s_scan;
static setup_networks_t s_networks;
static int64_t s_refresh_after; // HTTP task only, monotonic microseconds

void wifi_portal_add_network(setup_networks_t *list, const char *ssid, int rssi, bool secure)
{
    size_t n = strnlen(ssid, 33);
    if (!n || n > 32) return;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)ssid[i] < 32 || (unsigned char)ssid[i] == 127) return;
    unsigned k = 0;
    while (k < list->count && strcmp(list->rows[k].ssid, ssid)) k++;
    if (k < list->count) {
        if (rssi <= list->rows[k].rssi) return;
    } else if (k < WIFI_SETUP_MAX_NETWORKS) {
        list->count++;
    } else {
        if (rssi <= list->rows[k-1].rssi) return;
        k--;
    }
    while (k && rssi > list->rows[k-1].rssi) {
        list->rows[k] = list->rows[k-1]; k--;
    }
    memcpy(list->rows[k].ssid, ssid, n+1);
    list->rows[k].rssi = rssi;
    list->rows[k].secure = secure;
}

void wifi_portal_poll_scan(esp_err_t (*scan)(setup_networks_t *))
{
    int state = atomic_load(&s_state), expected = SCAN_PENDING;
    if ((state != FORM && state != FAILED) || !atomic_compare_exchange_strong(&s_scan, &expected, SCAN_BUSY)) return;
    s_networks.count = 0;
    esp_err_t err = scan(&s_networks);
    atomic_store(&s_scan, err == ESP_OK ? SCAN_READY : SCAN_ERROR);
}

// Static CSS and small HTML chunks: no internet, JS, large stack page or
// web-asset filesystem needed. The CSP still disallows all scripts.
static const char head[] = "<!doctype html><html lang=zh-CN><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'><meta name=color-scheme content=light>"
    "<title>无线设置 · OnePrint</title><style>"
    "*{box-sizing:border-box}html{min-height:100%;background:#edf4f3}body{margin:0;color:#172f36;"
    "font:16px/1.6 system-ui,sans-serif;background:radial-gradient(ellipse at top,#d4ede5,transparent 58%)}"
    "main{max-width:32rem;margin:auto;padding:clamp(1rem,6vh,4rem) 1rem 2rem}.brand{display:flex;align-items:center;"
    "gap:.6rem;font-weight:750;letter-spacing:.035em}.mark{background:#096654;color:white;border-radius:.8rem;"
    "padding:.35rem .6rem}.chip{margin-left:auto;border:1px solid #abcac0;border-radius:2rem;padding:.15rem .65rem;"
    "font-size:.8rem;color:#175745}section{background:white;border:1px solid #ccddd8;border-radius:1.4rem;"
    "padding:clamp(1.2rem,5vw,2rem);margin:1.25rem 0 .7rem;box-shadow:0 12px 36px #234d3d12}"
    "h1{font-size:1.8rem;line-height:1.25;margin:.2rem 0 .7rem}p{margin:.4rem 0 1rem;color:#465f66}"
    "label{display:block;font-weight:650;margin:.9rem 0 .3rem}input:not([type=hidden]):not([type=radio]),button{width:100%;"
    "font:inherit;min-height:46px;padding:.6rem .8rem;border-radius:.7rem}summary{cursor:pointer;font-weight:700}select{width:100%;min-height:44px;font:inherit;border-radius:.7rem;padding:.4rem}input,select{border:1px solid #a9bbb8;"
    "background:#fbfdfc;color:inherit}button{border:0;background:#086652;color:white;font-weight:700;cursor:pointer;margin-top:1rem}"
    "a,.link{color:#086652;text-underline-offset:.2em}.link{background:none;width:auto;padding:0;margin:0;font-size:.9rem;"
    "text-decoration:underline}.links{display:flex;gap:1rem;align-items:center;justify-content:space-between;flex-wrap:wrap}"
    ".tip,[role=alert],[role=status]{padding:.7rem .9rem;background:#eef7f3;border-radius:.55rem}"
    "[role=alert]{background:#fff1e5;color:#793b18}:focus-visible{outline:3px solid #238e84;outline-offset:2px}"
    "fieldset{padding:0;border:0;margin:1rem 0;min-width:0}legend{font-weight:700;margin-bottom:.45rem}"
    ".nets{max-height:16rem;overflow-y:auto}.net{margin:0 0 .35rem;position:relative;cursor:pointer}.net input{"
    "position:absolute;left:.85rem;top:50%;transform:translateY(-50%);width:18px;height:18px;margin:0;accent-color:#086652}"
    ".item{display:flex;gap:.65rem;align-items:center;justify-content:space-between;border:1px solid #cadad4;"
    "border-radius:.7rem;padding:.7rem .8rem .7rem 2.65rem;min-height:48px}.net input:checked+.item{background:#e6f5ee;"
    "border-color:#17705b}.net input:focus-visible+.item{outline:2px solid #17705b;outline-offset:-2px}"
    ".item b{white-space:pre-wrap;overflow-wrap:anywhere;min-width:0}.item small{white-space:nowrap;font-size:.74rem;font-weight:500}"
    "hr{border:0;border-top:1px solid #dae5e0;margin:.6rem 0 1rem}"
    "small,footer{color:#52686b}footer{font-size:.8rem;text-align:center}</style>";
static const char shell[] = "</head><body><main><div class=brand><span class=mark aria-hidden=true>OP</span>"
    "OnePrint<span class=chip>本地配网</span></div><section>";
static const char foot[] = "</section><footer>OnePrint · 无线设置</footer></main></body></html>";

static esp_err_t chunk(httpd_req_t *r, const char *s) { return httpd_resp_sendstr_chunk(r, s); }
#define SEND(s) do { if (chunk(r, (s)) != ESP_OK) return ESP_FAIL; } while (0)
static esp_err_t begin(httpd_req_t *r, const char *status, bool refresh)
{
    headers(r);
    httpd_resp_set_status(r, status);
    httpd_resp_set_type(r, "text/html; charset=utf-8");
    SEND(head);
    if (refresh) SEND("<meta http-equiv=refresh content=2>");
    return chunk(r, shell);
}
static esp_err_t end(httpd_req_t *r)
{
    SEND(foot);
    return httpd_resp_send_chunk(r, NULL, 0);
}
static esp_err_t token(httpd_req_t *r)
{
    char field[80];
    snprintf(field,sizeof(field),"<input type=hidden name=token value=%s>",s_token);
    return chunk(r,field);
}
// Escape SSIDs both in visible text and quoted form values.
static void html_escape(char *out, const char *value)
{
    char *d = out;
    for (; *value; ++value) {
        const char *esc = *value == '&' ? "&amp;" : *value == '<' ? "&lt;" : *value == '>' ? "&gt;" :
                          *value == '"' ? "&quot;" : *value == 39 ? "&#39;" : NULL;
        if (esc) { size_t n = strlen(esc); memcpy(d, esc, n); d += n; }
        else *d++ = *value;
    }
    *d = 0;
}

static esp_err_t setup_field(httpd_req_t *r, const char *key, const char *label, const char *value,
                             const char *placeholder, unsigned max, const char *extra)
{
    char field[320], safe[6 * WIFI_SETUP_NAME_MAX + 1];
    snprintf(field, sizeof(field), "<label for=%s>%s</label><input id=%s name=%s maxlength=%u autocapitalize=none spellcheck=false %s value=\"",
             key, label, key, key, max, extra);
    SEND(field);
    html_escape(safe, value); if (*safe) SEND(safe);
    SEND("\" placeholder=\"");
    html_escape(safe, placeholder); if (*safe) SEND(safe);
    SEND("\">");
    return ESP_OK;
}

static esp_err_t network_fields(httpd_req_t *r)
{
    SEND("<label for=mode>IPv4 地址模式</label><select id=mode name=mode>");
    SEND(s_current.static_ip ? "<option value=dhcp>自动获取（DHCP）</option><option value=static selected>静态 IPv4</option>" :
         "<option value=dhcp selected>自动获取（DHCP）</option><option value=static>静态 IPv4</option>");
    SEND("</select><small>以下地址仅在静态模式使用。静态地址须与路由器同网段且未被占用。</small>");
    if (setup_field(r, "ip", "IPv4 地址", s_current.ip, "192.168.1.50", 15, "inputmode=decimal") != ESP_OK ||
        setup_field(r, "mask", "子网掩码", s_current.mask, "255.255.255.0", 15, "inputmode=decimal") != ESP_OK ||
        setup_field(r, "gateway", "默认网关", s_current.gateway, "192.168.1.1", 15, "inputmode=decimal") != ESP_OK ||
        setup_field(r, "dns", "DNS（留空使用网关）", s_current.dns, "", 15, "inputmode=decimal") != ESP_OK ||
        setup_field(r, "name", "设备发现名称（支持中文）", s_current.name, s_default_name, WIFI_SETUP_NAME_MAX, "") != ESP_OK ||
        setup_field(r, "hostname", "局域网主机名（不含 .local）", s_current.hostname, s_default_host, WIFI_SETUP_HOST_MAX, "") != ESP_OK)
        return ESP_FAIL;
    SEND("<small>名称留空使用默认值。发现名称最多 63 字节；主机名只允许字母、数字和连字符，不能以连字符开头或结尾。</small>");
    return ESP_OK;
}

static esp_err_t home(httpd_req_t *r)
{
    if (!local_host(r)) return text(r, "403 Forbidden", "请直接打开 http://" WIFI_SETUP_IP ":8080/ 进入配网。");
    bool manual = r->user_ctx != NULL;
    int st = atomic_load(&s_state), scan = atomic_load(&s_scan);
    bool form = st == FORM || st == FAILED;
    bool searching = scan == SCAN_PENDING || scan == SCAN_BUSY;
    if (begin(r, "200 OK", form ? !manual && searching : st != SAVED) != ESP_OK) return ESP_FAIL;
    if (st == SAVED) {
        char ip[200];
        snprintf(ip, sizeof(ip), "<h1>配网成功</h1><p>请切回刚才选择的 Wi-Fi，再打开打印桥。</p><a href='http://%s/'>http://%s/</a>", s_ip, s_ip);
        SEND(ip);
        SEND("<p>请记下 IP。若换回原 Wi-Fi 后无法打开，可长按 BOOT 约 6 秒重新配网并切回 DHCP。</p>");
    } else if (!form) {
        SEND("<h1>正在连接路由器</h1><p class=tip>请保持连接配网热点，结果会自动更新。如果热点短暂断开，请重新加入。</p>");
    } else {
        SEND(manual ? "<h1>手动添加网络</h1><p>输入隐藏网络或未列出网络的名称。</p>" :
                      "<h1>连接无线网络</h1><p>选择打印桥要加入的 2.4 GHz Wi-Fi。</p>");
        if (st == FAILED) SEND("<p role=alert>未能连接或保存，原配置未更改。请检查 Wi-Fi 密码、地址模式和路由器设置后重试。</p>");
        bool choices = !manual && scan == SCAN_READY && s_networks.count;
        if (manual || choices) {
            SEND("<form action=/configure method=post autocomplete=off>");
            if (token(r) != ESP_OK) return ESP_FAIL;
            if (manual) SEND("<label for=ssid>网络名称</label><input id=ssid name=ssid required maxlength=32 autocapitalize=none spellcheck=false>");
            else {
                SEND("<fieldset><legend>附近网络</legend><div class=nets>");
                for (unsigned i = 0; i < s_networks.count; i++) {
                    const setup_network_t *net = &s_networks.rows[i];
                    char safe[32 * 6 + 1], row[640]; html_escape(safe, net->ssid);
                    snprintf(row, sizeof(row), "<label class=net><input type=radio name=ssid required value=\"%s\"><span class=item><b>%s</b><small>%s · %s</small></span></label>",
                             safe, safe, net->rssi >= -60 ? "信号强" : net->rssi >= -75 ? "信号中" : "信号弱", net->secure ? "加密" : "开放");
                    SEND(row);
                }
                SEND("</div></fieldset>");
            }
            SEND("<label for=pw>Wi-Fi 密码</label><input id=pw name=password type=password maxlength=64 aria-describedby=hint><small id=hint>开放网络无需密码。</small><details><summary>高级：IPv4 与设备名称</summary>");
            if (network_fields(r) != ESP_OK) return ESP_FAIL;
            SEND("</details><button>连接并保存</button></form>");
        } else if (searching) SEND("<p class=tip role=status>正在搜索附近网络，请稍候…</p>");
        else SEND(scan == SCAN_ERROR ? "<p class=tip>搜索没有完成，请重新搜索或手动添加。</p>" : "<p class=tip>没有找到可用网络，请靠近路由器或手动添加。</p>");
        SEND("<div class=links>");
        if (manual) SEND("<a href=/>返回附近网络</a>");
        else {
            SEND("<a href=/manual>手动添加 / 隐藏网络</a>");
            if (!searching) {
                SEND("<form action=/rescan method=post>"); if (token(r) != ESP_OK) return ESP_FAIL;
                SEND("<button class=link>重新搜索</button></form>");
            }
        }
        SEND("</div><hr>");
        if (s_has_wifi) SEND("<p><a href=/network>修改已保存网络的 IP 与设备名称</a></p><p><a href=/access>设备访问控制</a></p>");
        SEND("<a href=/manage>热点管理 · 修改热点密码</a>");
        if (s_physical) SEND("<p><a href=/admin>工作台管理员设置</a></p>");
        SEND("<p><a href=/update>恢复固件（从网页刷签名包）</a></p>");
    }
    return end(r);
}
// The same IP-only Host check and form encoding apply to both POST routes.
// On error, send a response (or close on receive failure) without parsing the body.
static bool read_form(httpd_req_t *r, char *body, size_t cap, esp_err_t *err)
{
    char type[80];
    static const char form[] = "application/x-www-form-urlencoded";
    if (!local_host(r))
        *err = text(r, "403 Forbidden", "请直接打开 http://" WIFI_SETUP_IP ":8080/ 进入配网。");
    else if (r->content_len == 0 || r->content_len > cap)
        *err = text(r, "413 Payload Too Large", "表单大小无效，请返回配网页后重试。");
    else if (httpd_req_get_hdr_value_str(r, "Content-Type", type, sizeof(type)) != ESP_OK ||
             strncasecmp(type, form, sizeof(form) - 1) || (type[sizeof(form) - 1] && type[sizeof(form) - 1] != ';'))
        *err = text(r, "415 Unsupported Media Type", "表单格式不正确，请从配网页重新提交。");
    else {
        size_t used = 0;
        while (used < r->content_len) {
            int n = httpd_req_recv(r, body + used, r->content_len - used);
            if (n <= 0) {
                wifi_setup_clear(body, cap);
                *err = ESP_FAIL;
                return false;
            }
            used += (size_t)n;
        }
        return true;
    }
    return false;
}

static esp_err_t rescan(httpd_req_t *r)
{
    char body[6 + WIFI_SETUP_TOKEN_BYTES];
    esp_err_t err;
    if (!read_form(r, body, sizeof(body), &err)) return err;
    if (r->content_len != sizeof(body) || memcmp(body,"token=",6) || memcmp(body+6,s_token,WIFI_SETUP_TOKEN_BYTES))
        return text(r,"403 Forbidden","请重新打开配网页后再试。");
    int st = atomic_load(&s_state), sc = atomic_load(&s_scan);
    if (st != FORM && st != FAILED) return text(r,"409 Conflict","正在连接无线网络，请稍候。");
    int64_t now = esp_timer_get_time();
    if ((sc == SCAN_READY || sc == SCAN_ERROR) && now >= s_refresh_after) {
        s_refresh_after = now + 5000000;
        atomic_store(&s_scan,SCAN_PENDING);
    }
    headers(r);
    httpd_resp_set_status(r,"303 See Other"); httpd_resp_set_hdr(r,"Location","/");
    return httpd_resp_send(r,NULL,0);
}

static esp_err_t queue_config(httpd_req_t *r, wifi_setup_config_t *cfg, bool reuse_wifi)
{
    int previous = atomic_load(&s_state);
    if ((previous != FORM && previous != FAILED) || !atomic_compare_exchange_strong(&s_state, &previous, STAGING)) {
        wifi_setup_clear(cfg, sizeof(*cfg));
        return text(r, "409 Conflict", "正在连接无线网络，请返回配网页查看结果。");
    }
    s_next = *cfg;
    s_reuse_wifi = reuse_wifi;
    wifi_setup_clear(cfg, sizeof(*cfg));
    headers(r);
    httpd_resp_set_status(r, "303 See Other");
    httpd_resp_set_hdr(r, "Location", "/");
    esp_err_t err = httpd_resp_send(r, NULL, 0);
    if (err != ESP_OK) wifi_setup_clear(&s_next, sizeof(s_next));
    atomic_store(&s_state, err == ESP_OK ? QUEUED : previous);
    return err;
}

static esp_err_t configure(httpd_req_t *r)
{
    char body[WIFI_SETUP_FORM_MAX];
    esp_err_t err;
    if (!read_form(r, body, sizeof(body), &err)) return err;
    wifi_setup_config_t cfg;
    bool ok = wifi_setup_parse(body, r->content_len, s_token, &cfg);
    wifi_setup_clear(body, sizeof(body));
    if (!ok) return text(r, "400 Bad Request", "请检查 Wi-Fi 名称、密码、IPv4 地址与设备名称格式。然后返回配网页重试。");
    return queue_config(r, &cfg, false);
}

static esp_err_t manage_page(httpd_req_t *r, const char *status, const char *message)
{
    if (begin(r,status,false) != ESP_OK) return ESP_FAIL;
    SEND("<h1>热点管理</h1>"); if (*message) SEND(message);
    SEND("<p>修改打印桥的配网热点密码，不影响家里的 Wi-Fi。首次热点默认开放，设置后下次开启热点时使用新密码。</p>"
         "<form action=/manage method=post autocomplete=off>");
    if (token(r)!=ESP_OK) return ESP_FAIL;
    SEND("<label>当前热点密码<input name=current type=password minlength=8 maxlength=63 autocomplete=current-password placeholder=首次设置时留空></label>"
         "<label>新热点密码<input name=replacement type=password required minlength=8 maxlength=63 autocomplete=new-password></label>"
         "<small>8–63 个可打印 ASCII 字符。</small><label>确认新密码<input name=confirm type=password required minlength=8 maxlength=63 autocomplete=new-password></label>"
         "<button>保存热点密码</button></form><a href=/>返回配网</a>");
    return end(r);
}

static bool manage_available(void)
{
    int state = atomic_load(&s_state);
    return state == FORM || state == FAILED;
}

static esp_err_t manage(httpd_req_t *r)
{
    if (!local_host(r))
        return text(r, "403 Forbidden", "请直接打开 http://" WIFI_SETUP_IP ":8080/ 进入配网。");
    if (!manage_available())
        return text(r, "409 Conflict", "请返回配网页查看无线网络连接状态。");
    return manage_page(r, "200 OK", "");
}

static esp_err_t manage_save(httpd_req_t *r)
{
    // POST and /configure run on the same HTTP task, so it cannot start another
    // configuration while changing this setting. No radio reconfiguration here.
    char body[WIFI_SETUP_AP_FORM_MAX];
    esp_err_t err;
    if (!read_form(r, body, sizeof(body), &err))
        return err;
    wifi_setup_ap_change_t change;
    bool parsed = wifi_setup_ap_parse(body, r->content_len, s_token, &change);
    wifi_setup_clear(body, sizeof(body));
    if (!parsed)
        return manage_page(r, "400 Bad Request", "<p role=alert>请检查密码长度和确认密码，或重新打开管理页面。</p>");
    if (!manage_available()) {
        wifi_setup_clear(&change, sizeof(change));
        return text(r, "409 Conflict", "请返回配网页查看无线网络连接状态。");
    }
    char saved[WIFI_SETUP_AP_PASSWORD_SIZE];
    err = wifi_setup_ap_load(saved);
    unsigned diff = 0;
    for (size_t i = 0; i < sizeof(saved); ++i)
        diff |= (unsigned char)saved[i] ^ (unsigned char)change.current[i];
    wifi_setup_clear(saved, sizeof(saved));
    if (err == ESP_OK && s_private_ap && diff)
        err = ESP_ERR_INVALID_ARG;
    else if (err == ESP_OK)
        err = wifi_setup_ap_save(change.replacement);
    wifi_setup_clear(&change, sizeof(change));
    if (err == ESP_ERR_INVALID_ARG)
        return manage_page(r, "403 Forbidden", "<p role=alert>当前热点密码不正确。</p>");
    if (err != ESP_OK)
        return manage_page(r, "500 Internal Server Error", "<p role=alert>保存失败，请重试。</p>");
    return manage_page(r, "200 OK", "<p role=status>已保存，下次开启热点时使用新密码。</p>");
}

static esp_err_t admin_page(httpd_req_t *r, const char *status, const char *message)
{
    if (!local_host(r) || !s_physical || !manage_available())
        return text(r, "403 Forbidden", "仅限现场主动进入的配网模式。");
    if (begin(r, status, false) != ESP_OK) return ESP_FAIL;
    SEND("<h1>工作台管理员</h1>");
    if (*message) SEND(message);
    SEND("<p>启用或重设管理员密码。不影响日常打印扫描。请先修改默认热点密码，重新进入配网并连接私有热点后操作。</p>"
         "<form action=/admin method=post autocomplete=off>");
    if (token(r) != ESP_OK) return ESP_FAIL;
    SEND("<label>当前热点密码<input name=current type=password required maxlength=63></label>"
         "<label>管理员新密码（16–63 个可打印 ASCII 字符）<input name=replacement type=password required minlength=16 maxlength=63 autocomplete=new-password></label>"
         "<label>确认新密码<input name=confirm type=password required minlength=16 maxlength=63 autocomplete=new-password></label>"
         "<button>启用 / 重设管理保护</button></form><a href=/>返回配网</a>");
    return end(r);
}

static esp_err_t admin_get(httpd_req_t *r) { return admin_page(r, "200 OK", ""); }

static esp_err_t admin_save(httpd_req_t *r)
{
    if (!s_physical || !manage_available()) return text(r, "403 Forbidden", "仅限现场主动进入的配网模式。");
    char body[WIFI_SETUP_AP_FORM_MAX];
    esp_err_t err;
    if (!read_form(r, body, sizeof(body), &err)) return err;
    wifi_setup_ap_change_t change = {0};
    bool valid = wifi_setup_ap_parse(body, r->content_len, s_token, &change);
    wifi_setup_clear(body, sizeof(body));
    char saved[WIFI_SETUP_AP_PASSWORD_SIZE];
    err = wifi_setup_ap_load(saved);
    unsigned diff = 0;
    for (size_t i = 0; i < sizeof(saved); ++i) diff |= (unsigned char)saved[i] ^ (unsigned char)change.current[i];
    bool verified = err == ESP_OK && strcmp(saved, WIFI_SETUP_AP_DEFAULT_PASSWORD) && !diff;
    wifi_setup_clear(saved, sizeof(saved));
    if (!valid || !admin_password_valid(change.replacement)) err = ESP_ERR_INVALID_ARG;
    else if (!verified || !s_private_ap) err = ESP_ERR_INVALID_STATE;
    else err = admin_set_password(change.replacement, NULL);
    wifi_setup_clear(&change, sizeof(change));
    if (err == ESP_ERR_INVALID_ARG) return admin_page(r, "400 Bad Request", "<p role=alert>请检查密码格式及确认密码。</p>");
    if (err == ESP_ERR_INVALID_STATE) return admin_page(r, "403 Forbidden", "<p role=alert>请修改默认热点密码并重新进入配网。</p>");
    if (err != ESP_OK) return admin_page(r, "503 Service Unavailable", "<p role=alert>保存失败，请重试。</p>");
    return admin_page(r, "200 OK", "<p role=status>管理保护已启用。返回 Wi-Fi 后使用新密码登录工作台。</p>");
}

static esp_err_t network_page(httpd_req_t *r)
{
    if (!local_host(r)) return text(r, "403 Forbidden", "请直接打开 http://" WIFI_SETUP_IP ":8080/ 进入配网。");
    if (!s_has_wifi) return text(r, "409 Conflict", "还没有保存 Wi-Fi，请先配网。");
    if (!manage_available()) return text(r, "409 Conflict", "正在连接无线网络，请返回配网页查看结果。");
    if (begin(r, "200 OK", false) != ESP_OK) return ESP_FAIL;
    SEND("<h1>IP 与设备名称</h1><p>使用已保存的 Wi-Fi，不需要重新输入密码。</p><form action=/network method=post autocomplete=off>");
    if (token(r) != ESP_OK || network_fields(r) != ESP_OK) return ESP_FAIL;
    SEND("<button>连接并保存</button></form><a href=/>返回配网</a>");
    return end(r);
}

static esp_err_t access_page(httpd_req_t *r, const char *status, const char *message)
{
    if (!local_host(r)) return text(r, "403 Forbidden", "请直接打开 http://" WIFI_SETUP_IP ":8080/ 进入配网。");
    if (!s_has_wifi) return text(r, "409 Conflict", "还没有保存 Wi-Fi，请先配网。");
    if (!manage_available()) return text(r, "409 Conflict", "正在连接无线网络，请返回配网页查看结果。");
    if (begin(r, status, false) != ESP_OK) return ESP_FAIL;
    access_config_t config;
    access_control_get(&config);
    const access_config_t *cfg = &config;
    char field[640], safe[ACCESS_NAME_MAX * 6 + 1], addr[ACCESS_ADDRESS_SIZE];
    SEND("<h1>设备访问控制</h1><p>默认关闭。开启后，只有下方设备可以打印或扫描。支持 IP 或 MAC。MAC 仅限可识别的同一二层网络客户端，不是身份认证。</p>");
    if (message && *message) SEND(message);
    SEND("<form action=/access method=post autocomplete=off>");
    if (token(r) != ESP_OK) return ESP_FAIL;
    SEND("<label>访问控制<select name=enabled><option value=0");
    if (!cfg->enabled) SEND(" selected");
    SEND(">关闭（兼容当前所有设备）</option><option value=1");
    if (cfg->enabled) SEND(" selected");
    SEND(">开启（仅允许已添加设备）</option></select></label>");
    SEND("<p><small>最多 12 条地址。新增时展开空白条目，填写 IPv4、IPv6 或 MAC 地址和备注名称（最多 47 字节），并至少允许一项权限。删除时清空地址和名称，关闭两项权限。</small></p>");
    for (unsigned i = 0; i < ACCESS_MAX_DEVICES; ++i) {
        const access_device_t *d = i < cfg->count ? &cfg->devices[i] : NULL;
        snprintf(field, sizeof(field), "<details%s><summary>地址 %u</summary><fieldset>", d ? " open" : "", i + 1);
        SEND(field);
        if (d && access_address_text(&d->address, addr)) html_escape(safe, addr); else safe[0] = 0;
        snprintf(field, sizeof(field), "<label>IPv4、IPv6 或 MAC 地址<input name=ip%u maxlength=45 value=\"%s\" placeholder=\"192.168.1.25\" autocapitalize=none spellcheck=false></label>", i, safe); SEND(field);
        if (d) html_escape(safe, d->name); else safe[0] = 0;
        snprintf(field, sizeof(field), "<label>设备名称<input name=name%u maxlength=%u value=\"%s\" placeholder=\"我的 iPhone\"></label>", i, ACCESS_NAME_MAX, safe); SEND(field);
        snprintf(field, sizeof(field), "<label>打印权限<select name=print%u><option value=0%s>禁止打印</option><option value=1%s>允许打印</option></select></label>", i, d && (d->permissions & ACCESS_PRINT) ? "" : " selected", d && (d->permissions & ACCESS_PRINT) ? " selected" : ""); SEND(field);
        snprintf(field, sizeof(field), "<label>扫描权限<select name=scan%u><option value=0%s>禁止扫描</option><option value=1%s>允许扫描</option></select></label></fieldset></details>", i, d && (d->permissions & ACCESS_SCAN) ? "" : " selected", d && (d->permissions & ACCESS_SCAN) ? " selected" : ""); SEND(field);
    }
    SEND("<button>保存访问控制</button></form><form action=/resume method=post>");
    if (token(r) != ESP_OK) return ESP_FAIL;
    SEND("<button class=link>返回已保存的 Wi-Fi（不保存本页未提交的修改）</button></form><a href=/>返回配网</a>");
    return end(r);
}

static esp_err_t access_save(httpd_req_t *r)
{
    char *body = malloc(ACCESS_FORM_MAX);
    if (!body) return text(r, "503 Service Unavailable", "内存不足，请稍后重试。");
    esp_err_t err;
    if (!read_form(r, body, ACCESS_FORM_MAX, &err)) {
        free(body);
        return err;
    }
    if (!s_has_wifi || !manage_available()) {
        free(body);
        return text(r, "409 Conflict", "请先配网，或等待当前连接测试结束后重试。");
    }
    access_config_t cfg;
    bool ok = access_control_parse(body, r->content_len, s_token, &cfg);
    free(body);
    if (!ok) return access_page(r, "400 Bad Request", "<p role=alert>请检查地址格式、重复地址、名称和权限；开启时至少添加一台设备。</p>");
    err = access_control_save(&cfg);
    if (err != ESP_OK) return access_page(r, "500 Internal Server Error", "<p role=alert>保存失败，请重试。</p>");
    return access_page(r, "200 OK", "<p role=status>已保存。返回已保存的 Wi-Fi 后，打印和扫描将使用此列表。</p>");
}

static esp_err_t network_save(httpd_req_t *r)
{
    char body[WIFI_SETUP_FORM_MAX];
    esp_err_t err;
    if (!read_form(r, body, sizeof(body), &err)) return err;
    if (!s_has_wifi) { wifi_setup_clear(body, sizeof(body)); return text(r, "409 Conflict", "还没有保存 Wi-Fi，请先配网。"); }
    wifi_setup_config_t cfg = {0};
    if (!wifi_setup_network_parse(body, r->content_len, s_token, &cfg.network)) {
        wifi_setup_clear(body, sizeof(body));
        return text(r, "400 Bad Request", "请检查 IPv4 地址、掩码、同网段网关和名称格式，然后返回重试。");
    }
    wifi_setup_clear(body, sizeof(body));
    return queue_config(r, &cfg, true);
}

static esp_err_t access_get(httpd_req_t *r) { return access_page(r, "200 OK", ""); }

static esp_err_t resume_saved(httpd_req_t *r)
{
    char body[6 + WIFI_SETUP_TOKEN_BYTES];
    esp_err_t err;
    if (!read_form(r, body, sizeof(body), &err)) return err;
    if (r->content_len != sizeof(body) || memcmp(body, "token=", 6) || memcmp(body + 6, s_token, WIFI_SETUP_TOKEN_BYTES))
        return text(r, "403 Forbidden", "请重新打开配网页后再试。");
    if (!s_has_wifi) return text(r, "409 Conflict", "还没有保存 Wi-Fi，请先配网。");
    wifi_setup_config_t cfg = {.network = s_current};
    return queue_config(r, &cfg, true);
}

// ---- Recovery firmware upload (setup portal) ----
// The portal has no print/scan gate, so this uses the recovery installer (any
// signed version, including the running one). It accepts a signed .espota
// package or the 16 MB full image: the app at 0x20000 is streamed out and
// verified, but the bootloader and partition table are never rewritten from
// here (serial flashing covers those).
typedef struct {
    httpd_req_t *req;
    uint8_t prefix[OTA_SIGNED_PREFIX];
    size_t prefix_len, prefix_off, remaining;
} stream_ota_t;

static bool recv_exact(httpd_req_t *r, void *buf, size_t len)
{
    uint8_t *p = buf;
    while (len) {
        int n = httpd_req_recv(r, (char *)p, len);
        if (n <= 0)
            return false;
        p += n;
        len -= n;
    }
    return true;
}

static bool stream_reader(void *ctx, void *buf, size_t len, int64_t deadline)
{
    stream_ota_t *s = ctx;
    uint8_t *p = buf;
    while (len) {
        if (esp_timer_get_time() > deadline)
            return false;
        if (s->prefix_off < s->prefix_len) {
            size_t n = s->prefix_len - s->prefix_off;
            if (n > len)
                n = len;
            memcpy(p, s->prefix + s->prefix_off, n);
            s->prefix_off += n;
            p += n;
            len -= n;
        } else if (s->remaining) {
            size_t n = s->remaining < len ? s->remaining : len;
            int k = httpd_req_recv(s->req, (char *)p, n);
            if (k <= 0)
                return false;
            s->remaining -= (size_t)k;
            p += k;
            len -= (size_t)k;
        } else {
            return false;
        }
    }
    return true;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static esp_err_t firmware_page(httpd_req_t *r)
{
    esp_err_t err = begin(r, "200 OK", false);
    if (err != ESP_OK)
        return err;
    SEND("<h1>恢复固件</h1>");
    SEND("<p role=alert><b>只上传签名包（.espota，约 2.2 MB）。</b>"
         "请勿上传 -full.bin 完整镜像（16 MB）：网页无法校验它，且写入 bootloader/分区表"
         "在断电时会损坏设备。</p>");
    SEND("<p>完整镜像（-full.bin）请用串口 + 官方烧录工具（或 esptool）从 0x0 写入，"
         "服务包「02-官方烧录工具」里已附带。签名包写入备用分区，失败可回滚。</p>");
    SEND("<form method=post action=/update enctype=multipart/form-data>"
         "<label>签名包<input type=file name=firmware accept='.espota' required></label>"
         "<button>上传并重启</button></form>");
    SEND("<p><a href=/>返回配网</a></p>");
    return end(r);
}

static esp_err_t firmware_post(httpd_req_t *r)
{
    const size_t total = r->content_len;
    if (total < 512 || total > 20 * 1024 * 1024)
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "文件大小无效");
    char ct[128];
    if (httpd_req_get_hdr_value_str(r, "Content-Type", ct, sizeof(ct)) != ESP_OK)
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "缺少 Content-Type");
    const char *b = strstr(ct, "boundary=");
    if (!b)
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "不是 multipart 表单");
    char boundary[96];
    snprintf(boundary, sizeof(boundary), "--%s", b + 9);
    size_t bl = strlen(boundary);
    while (bl && boundary[bl - 1] == '"')
        boundary[--bl] = 0;
    // Multipart part headers, terminated by a blank line (bounded).
    char head[512];
    size_t hn = 0;
    bool ready = false;
    while (hn < sizeof(head) - 1) {
        int n = httpd_req_recv(r, head + hn, 1);
        if (n <= 0)
            break;
        hn++;
        if (hn >= 4 && !memcmp(head + hn - 4, "\r\n\r\n", 4)) {
            ready = true;
            break;
        }
    }
    if (!ready)
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "表单格式无效");
    stream_ota_t s = {.req = r};
    uint8_t sniff[4];
    if (!recv_exact(r, sniff, sizeof(sniff)))
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "读取请求失败");
    if (sniff[0] == 0xE9)
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST,
            "这是完整镜像（full.bin）。网页恢复只接受签名包 .espota；完整镜像请用串口或官方烧录工具。");
    memcpy(s.prefix, sniff, sizeof(sniff));
    if (!recv_exact(r, s.prefix + sizeof(sniff), OTA_SIGNED_PREFIX - sizeof(sniff)))
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "读取固件失败");
    uint32_t stated = le32(s.prefix + 40);
    if (stated < 4096 || stated > 8 * 1024 * 1024 || !ota_signed_header_any(s.prefix, stated))
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "签名校验失败：不是有效的 OnePrint 签名固件");
    s.prefix_len = OTA_SIGNED_PREFIX;
    s.remaining = stated;
    const char *err = web_ota_signed_recovery(OTA_SIGNED_PREFIX + stated, stream_reader, NULL, &s);
    if (err) {
        esp_err_t rc = begin(r, "400 Bad Request", false);
        if (rc != ESP_OK)
            return rc;
        SEND("<h1>固件未写入</h1><p>原因：");
        SEND(err);
        SEND("。请确认是 OnePrint 签名包或官方完整镜像。</p>");
        return end(r);
    }
    esp_err_t rc = begin(r, "200 OK", false);
    if (rc != ESP_OK)
        return rc;
    SEND("<h1>固件已写入</h1><p>设备即将重启，请稍候。</p>");
    end(r);
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
    return ESP_OK;
}

esp_err_t wifi_portal_start(esp_netif_t *ap, esp_netif_t *sta, const wifi_setup_network_t *current,
                            bool has_wifi, const char *hostname_default, const char *name_default, bool physical)
{
    s_physical = physical;
    char ap_password[WIFI_SETUP_AP_PASSWORD_SIZE];
    s_private_ap = wifi_setup_ap_load(ap_password) == ESP_OK && strcmp(ap_password, WIFI_SETUP_AP_DEFAULT_PASSWORD);
    wifi_setup_clear(ap_password, sizeof(ap_password));
    esp_netif_ip_info_t info;
    esp_err_t err = esp_netif_get_ip_info(ap, &info);
    if (err != ESP_OK || info.ip.addr != inet_addr(WIFI_SETUP_IP))
        return ESP_ERR_INVALID_STATE;
    s_ap_ip = info.ip.addr;
    s_sta = sta;
    s_current = *current;
    s_has_wifi = has_wifi;
    snprintf(s_default_host, sizeof(s_default_host), "%s", hostname_default);
    snprintf(s_default_name, sizeof(s_default_name), "%s", name_default);
    uint8_t random[WIFI_SETUP_TOKEN_BYTES / 2];
    esp_fill_random(random, sizeof(random));
    const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(random); ++i) {
        s_token[2*i] = hex[random[i] >> 4];
        s_token[2*i+1] = hex[random[i] & 15];
    }
    wifi_setup_clear(random, sizeof(random));
    atomic_store(&s_state, FORM);
    atomic_store(&s_scan, SCAN_PENDING);
    s_refresh_after = 0;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 8080;  // 80 stays free for the main web on the AP
    config.open_fn = open_ap_client;
    config.stack_size = 6144;
    config.max_open_sockets = 3;
    config.max_uri_handlers = 16;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 3;
    config.send_wait_timeout = 3;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 1, 0)
    struct ifreq bind_if = {0};
    err = esp_netif_get_netif_impl_name(ap, bind_if.ifr_name);
    if (err != ESP_OK)
        return err;
    config.if_name = &bind_if;
#endif
    err = httpd_start(&s_http, &config);
    if (err != ESP_OK)
        return err;
    const httpd_uri_t index = {.uri = "/", .method = HTTP_GET, .handler = home};
    static const bool manual_mode = true;
    const httpd_uri_t manual = {.uri = "/manual", .method = HTTP_GET, .handler = home, .user_ctx = (void *)&manual_mode};
    const httpd_uri_t refresh = {.uri = "/rescan", .method = HTTP_POST, .handler = rescan};
    const httpd_uri_t post = {.uri = "/configure", .method = HTTP_POST, .handler = configure};
    const httpd_uri_t manager = {.uri = "/manage", .method = HTTP_GET, .handler = manage};
    const httpd_uri_t manager_post = {.uri = "/manage", .method = HTTP_POST, .handler = manage_save};
    const httpd_uri_t network = {.uri = "/network", .method = HTTP_GET, .handler = network_page};
    const httpd_uri_t network_post = {.uri = "/network", .method = HTTP_POST, .handler = network_save};
    const httpd_uri_t access = {.uri = "/access", .method = HTTP_GET, .handler = access_get};
    const httpd_uri_t access_post = {.uri = "/access", .method = HTTP_POST, .handler = access_save};
    const httpd_uri_t resume = {.uri = "/resume", .method = HTTP_POST, .handler = resume_saved};
    const httpd_uri_t admin = {.uri = "/admin", .method = HTTP_GET, .handler = admin_get};
    const httpd_uri_t admin_post = {.uri = "/admin", .method = HTTP_POST, .handler = admin_save};
    const httpd_uri_t firmware = {.uri = "/update", .method = HTTP_GET, .handler = firmware_page};
    const httpd_uri_t firmware_save = {.uri = "/update", .method = HTTP_POST, .handler = firmware_post};
    err = httpd_register_uri_handler(s_http, &index);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &manual);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &refresh);
    if (err == ESP_OK)
        err = httpd_register_uri_handler(s_http, &post);
    if (err == ESP_OK)
        err = httpd_register_uri_handler(s_http, &manager);
    if (err == ESP_OK)
        err = httpd_register_uri_handler(s_http, &manager_post);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &network);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &network_post);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &access);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &access_post);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &resume);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &admin);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &admin_post);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &firmware);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &firmware_save);
    if (err != ESP_OK)
        wifi_portal_stop();
    return err;
}

bool wifi_portal_take(wifi_setup_config_t *out, bool *reuse_wifi)
{
    if (atomic_load(&s_state) != QUEUED)
        return false;
    *out = s_next;
    *reuse_wifi = s_reuse_wifi;
    wifi_setup_clear(&s_next, sizeof(s_next));
    atomic_store(&s_state, TESTING);
    return true;
}

// Main-web setup page (port 80): queue a manual SSID/password. The validation
// matches the portal form; the provisioning loop performs the trial.
bool wifi_portal_submit_manual(const char *ssid, const char *password)
{
    if (atomic_load(&s_state) == TESTING)
        return false;
    size_t len = ssid ? strlen(ssid) : 0;
    if (len == 0 || len >= sizeof s_next.credentials.ssid)
        return false;
    size_t plen = password ? strlen(password) : 0;
    if (plen >= sizeof s_next.credentials.password || (plen && plen < 8))
        return false;
    wifi_setup_config_t cfg = {.network = s_current};
    snprintf(cfg.credentials.ssid, sizeof cfg.credentials.ssid, "%s", ssid);
    snprintf(cfg.credentials.password, sizeof cfg.credentials.password, "%s", password ? password : "");
    s_next = cfg;
    atomic_store(&s_state, QUEUED);
    return true;
}


const char *wifi_portal_page_head(void) { return head; }
const char *wifi_portal_page_shell(void) { return shell; }
const char *wifi_portal_page_foot(void) { return foot; }
void wifi_portal_escape(char *out, size_t cap, const char *value)
{
    char *d = out;
    for (; *value && (size_t)(d - out) + 7 < cap; ++value) {
        const char *esc = *value == '&' ? "&amp;" : *value == '<' ? "&lt;" : *value == '>' ? "&gt;" :
                          *value == '"' ? "&quot;" : *value == 39 ? "&#39;" : NULL;
        if (esc) { size_t n = strlen(esc); memcpy(d, esc, n); d += n; }
        else *d++ = *value;
    }
    *d = 0;
}

const setup_networks_t *wifi_portal_last_networks(void)
{
    return &s_networks;
}

void wifi_portal_request_scan(void)
{
    atomic_store(&s_scan, SCAN_PENDING);
}

void wifi_portal_result(bool success, const char *ip)
{
    if (success)
        snprintf(s_ip, sizeof(s_ip), "%s", ip);
    atomic_store(&s_state, success ? SAVED : FAILED);
}

esp_err_t wifi_portal_stop(void)
{
    if (!s_http)
        return ESP_OK;
    esp_err_t err = httpd_stop(s_http);
    if (err == ESP_OK) {
        s_http = NULL;
        wifi_setup_clear(s_token, sizeof(s_token));
        wifi_setup_clear(&s_next, sizeof(s_next));
    }
    return err;
}
