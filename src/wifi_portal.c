#include "wifi_portal.h"
#include "wifi_setup_store.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_http_server.h"
#include "esp_idf_version.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

static httpd_handle_t s_http;
static esp_netif_t *s_sta;
static uint32_t s_ap_ip;
static char s_token[WIFI_SETUP_TOKEN_BYTES + 1];
static char s_ip[16];
static wifi_setup_credentials_t s_next;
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
           (!strcmp(host, WIFI_SETUP_IP) || !strcmp(host, WIFI_SETUP_IP ":80"));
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
    "<title>无线设置 · 打印桥</title><style>"
    "*{box-sizing:border-box}html{min-height:100%;background:#edf4f3}body{margin:0;color:#172f36;"
    "font:16px/1.6 system-ui,sans-serif;background:radial-gradient(ellipse at top,#d4ede5,transparent 58%)}"
    "main{max-width:32rem;margin:auto;padding:clamp(1rem,6vh,4rem) 1rem 2rem}.brand{display:flex;align-items:center;"
    "gap:.6rem;font-weight:750;letter-spacing:.035em}.mark{background:#096654;color:white;border-radius:.8rem;"
    "padding:.35rem .6rem}.chip{margin-left:auto;border:1px solid #abcac0;border-radius:2rem;padding:.15rem .65rem;"
    "font-size:.8rem;color:#175745}section{background:white;border:1px solid #ccddd8;border-radius:1.4rem;"
    "padding:clamp(1.2rem,5vw,2rem);margin:1.25rem 0 .7rem;box-shadow:0 12px 36px #234d3d12}"
    "h1{font-size:1.8rem;line-height:1.25;margin:.2rem 0 .7rem}p{margin:.4rem 0 1rem;color:#465f66}"
    "label{display:block;font-weight:650;margin:.9rem 0 .3rem}input:not([type=hidden]):not([type=radio]),button{width:100%;"
    "font:inherit;min-height:46px;padding:.6rem .8rem;border-radius:.7rem}input,select{border:1px solid #a9bbb8;"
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
static const char shell[] = "</head><body><main><div class=brand><span class=mark aria-hidden=true>EP</span>"
    "局域网打印桥<span class=chip>本地配网</span></div><section>";
static const char foot[] = "</section><footer>打印桥 · 无线设置</footer></main></body></html>";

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
static void escaped_ssid(char out[32*6+1], const char *name)
{
    char *d = out;
    for (; *name; name++) {
        const char *esc = *name == '&' ? "&amp;" : *name == '<' ? "&lt;" : *name == '>' ? "&gt;" :
                          *name == '\x22' ? "&quot;" : *name == 39 ? "&#39;" : NULL;
        if (esc) { size_t n = strlen(esc); memcpy(d,esc,n); d += n; } else *d++ = *name;
    }
    *d = 0;
}
static esp_err_t home(httpd_req_t *r)
{
    if (!local_host(r)) return text(r,"403 Forbidden","请直接打开 http://" WIFI_SETUP_IP "/ 进入配网。");
    bool manual = r->user_ctx != NULL;
    int st = atomic_load(&s_state), scan = atomic_load(&s_scan);
    bool form = st == FORM || st == FAILED;
    bool searching = scan == SCAN_PENDING || scan == SCAN_BUSY;
    if (begin(r,"200 OK",form ? !manual && searching : st != SAVED) != ESP_OK) return ESP_FAIL;
    if (st == SAVED) {
        char ip[200];
        snprintf(ip,sizeof(ip),"<h1>配网成功</h1><p>请切回刚才选择的 Wi-Fi，再打开打印桥。</p><a href='http://%s/'>http://%s/</a>",s_ip,s_ip);
        SEND(ip);
    } else if (!form) {
        SEND("<h1>正在连接路由器</h1><p class=tip>请保持连接配网热点，结果会自动更新。如果热点短暂断开，请重新加入。</p>");
    } else {
        SEND(manual ? "<h1>手动添加网络</h1><p>输入隐藏网络或未列出网络的名称。</p>" :
                      "<h1>连接无线网络</h1><p>选择打印桥要加入的 2.4 GHz Wi-Fi。</p>");
        if (st == FAILED) SEND("<p role=alert>未能连接或保存，原配置未更改。请检查密码和路由器后重试。</p>");
        bool choices = !manual && scan == SCAN_READY && s_networks.count;
        if (manual || choices) {
            SEND("<form action=/configure method=post autocomplete=off>");
            if (token(r) != ESP_OK) return ESP_FAIL;
            if (manual) SEND("<label for=ssid>网络名称</label><input id=ssid name=ssid required maxlength=32 autocapitalize=none spellcheck=false>");
            else {
                SEND("<fieldset><legend>附近网络</legend><div class=nets>");
                for (unsigned i=0; i<s_networks.count; i++) {
                    const setup_network_t *net = &s_networks.rows[i];
                    char safe[32*6+1], row[640]; escaped_ssid(safe,net->ssid);
                    snprintf(row,sizeof(row),"<label class=net><input type=radio name=ssid required value=\"%s\">"
                             "<span class=item><b>%s</b><small>%s · %s</small></span></label>",safe,safe,
                             net->rssi >= -60 ? "信号强" : net->rssi >= -75 ? "信号中" : "信号弱", net->secure ? "加密" : "开放");
                    SEND(row);
                }
                SEND("</div></fieldset>");
            }
            SEND("<label for=pw>Wi-Fi 密码</label><input id=pw name=password type=password maxlength=64 aria-describedby=hint>"
                 "<small id=hint>开放网络无需密码。</small><button>连接并保存</button></form>");
        } else if (searching) SEND("<p class=tip role=status>正在搜索附近网络，请稍候…</p>");
        else SEND(scan == SCAN_ERROR ? "<p class=tip>搜索没有完成，请重新搜索或手动添加。</p>" : "<p class=tip>没有找到可用网络，请靠近路由器或手动添加。</p>");
        SEND("<div class=links>");
        if (manual) SEND("<a href=/>返回附近网络</a>");
        else {
            SEND("<a href=/manual>手动添加 / 隐藏网络</a>");
            if (!searching) {
                SEND("<form action=/rescan method=post>"); if (token(r)!=ESP_OK) return ESP_FAIL;
                SEND("<button class=link>重新搜索</button></form>");
            }
        }
        SEND("</div><hr><a href=/manage>热点管理 · 修改热点密码</a>");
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
        *err = text(r, "403 Forbidden", "请直接打开 http://" WIFI_SETUP_IP "/ 进入配网。");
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

static esp_err_t configure(httpd_req_t *r)
{
    char body[WIFI_SETUP_FORM_MAX];
    esp_err_t err;
    if (!read_form(r, body, sizeof(body), &err))
        return err;
    wifi_setup_credentials_t cfg;
    bool ok = wifi_setup_parse(body, r->content_len, s_token, &cfg);
    wifi_setup_clear(body, sizeof(body));
    if (!ok)
        return text(r, "400 Bad Request", "网络名称或密码格式无效。名称须为 1–32 字节；密码可留空，或输入 8–63 个 ASCII 字符或 64 位十六进制字符。");
    int previous = atomic_load(&s_state);
    if ((previous != FORM && previous != FAILED) || !atomic_compare_exchange_strong(&s_state, &previous, STAGING)) {
        wifi_setup_clear(&cfg, sizeof(cfg));
        return text(r, "409 Conflict", "正在连接无线网络，请返回配网页查看结果。");
    }
    s_next = cfg;
    wifi_setup_clear(&cfg, sizeof(cfg));
    headers(r);
    httpd_resp_set_status(r, "303 See Other");
    httpd_resp_set_hdr(r, "Location", "/");
    err = httpd_resp_send(r, NULL, 0);
    atomic_store(&s_state, QUEUED);
    return err;
}

static esp_err_t manage_page(httpd_req_t *r, const char *status, const char *message)
{
    if (begin(r,status,false) != ESP_OK) return ESP_FAIL;
    SEND("<h1>热点管理</h1>"); if (*message) SEND(message);
    SEND("<p>修改打印桥的配网热点密码，不影响家里的 Wi-Fi。新密码下次开启热点时生效。</p>"
         "<form action=/manage method=post autocomplete=off>");
    if (token(r)!=ESP_OK) return ESP_FAIL;
    SEND("<label>当前热点密码<input name=current type=password required minlength=8 maxlength=63 autocomplete=current-password></label>"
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
        return text(r, "403 Forbidden", "请直接打开 http://" WIFI_SETUP_IP "/ 进入配网。");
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
    if (err == ESP_OK && diff)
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

esp_err_t wifi_portal_start(esp_netif_t *ap, esp_netif_t *sta)
{
    esp_netif_ip_info_t info;
    esp_err_t err = esp_netif_get_ip_info(ap, &info);
    if (err != ESP_OK || info.ip.addr != inet_addr(WIFI_SETUP_IP))
        return ESP_ERR_INVALID_STATE;
    s_ap_ip = info.ip.addr;
    s_sta = sta;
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
    config.open_fn = open_ap_client;
    config.stack_size = 6144;
    config.max_open_sockets = 3;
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
    err = httpd_register_uri_handler(s_http, &index);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &manual);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_http, &refresh);
    if (err == ESP_OK)
        err = httpd_register_uri_handler(s_http, &post);
    if (err == ESP_OK)
        err = httpd_register_uri_handler(s_http, &manager);
    if (err == ESP_OK)
        err = httpd_register_uri_handler(s_http, &manager_post);
    if (err != ESP_OK)
        wifi_portal_stop();
    return err;
}

bool wifi_portal_take(wifi_setup_credentials_t *out)
{
    if (atomic_load(&s_state) != QUEUED)
        return false;
    *out = s_next;
    wifi_setup_clear(&s_next, sizeof(s_next));
    atomic_store(&s_state, TESTING);
    return true;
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
