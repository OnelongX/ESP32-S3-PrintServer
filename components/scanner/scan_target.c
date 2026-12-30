#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "scan_target.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "events.h"

#ifdef ESP_PLATFORM
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#endif

#ifdef ESP_PLATFORM
#include "esp_log.h"
#define LOGI(...) ESP_LOGI("scan_target", __VA_ARGS__)
#define LOGW(...) ESP_LOGW("scan_target", __VA_ARGS__)
#else
#define LOGI(fmt, ...) fprintf(stderr, "I scan_target: " fmt "\n", ##__VA_ARGS__)
#define LOGW(fmt, ...) fprintf(stderr, "W scan_target: " fmt "\n", ##__VA_ARGS__)
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define NET_PROBE_DEFAULT_MS 2000
#define NET_SND_TIMEOUT_S 5
#define NET_RECV_SLICE_S 1
#define NET_STALL_LIMIT_S 60
#define ESCL_PROBE_MAX_BODY 8192
#define ESCL_MIN_JPEG_BYTES 129

typedef enum {
    PROBE_IDLE = 0,
    PROBE_OK = 1,
    PROBE_FAILED = 2,
} probe_state_t;

static pthread_mutex_t s_cfg_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_op_lock = PTHREAD_MUTEX_INITIALIZER;
static scan_target_config_t s_cfg;
static scan_target_hooks_t s_hooks;
static bool s_initialized;
static probe_state_t s_probe_state;
static char s_probe_model[96];
static char s_probe_err[96];

static bool self_ip_check(const char *host, char *err, size_t err_len);

static void set_err(char *err, size_t err_len, const char *msg)
{
    if (err && err_len)
        snprintf(err, err_len, "%s", msg ? msg : "");
}

static void trim_ws(char *s)
{
    size_t len = strlen(s);
    while (len && isspace((unsigned char)s[len - 1]))
        s[--len] = 0;
    size_t lead = 0;
    while (s[lead] && isspace((unsigned char)s[lead]))
        lead++;
    if (lead)
        memmove(s, s + lead, len - lead + 1);
}

static void normalize_root(char *root, size_t cap)
{
    trim_ws(root);
    if (!root[0]) {
        snprintf(root, cap, "%s", SCAN_TARGET_DEFAULT_ROOT);
        return;
    }
    size_t len = strlen(root);
    while (len > 1 && root[len - 1] == '/')
        root[--len] = 0;
}

void scan_target_defaults(scan_target_config_t *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    out->version = SCAN_TARGET_VERSION;
    out->mode = SCAN_TARGET_USB;
    out->port = SCAN_TARGET_DEFAULT_PORT;
    snprintf(out->root, sizeof(out->root), "%s", SCAN_TARGET_DEFAULT_ROOT);
}

static bool valid_host_syntax(const char *host)
{
    size_t len = strlen(host);
    if (!len || len > 63)
        return false;
    bool label_start = true;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)host[i];
        if (isalnum(c)) {
            label_start = false;
            continue;
        }
        if (c == '-') {
            if (label_start || i + 1 == len || host[i + 1] == '.')
                return false;
            continue;
        }
        if (c == '.') {
            if (label_start || i + 1 == len)
                return false;
            label_start = true;
            continue;
        }
        return false;
    }
    return !label_start;
}

static bool valid_root_path(const char *root)
{
    size_t len = strlen(root);
    if (len < 1 || len > 31 || root[0] != '/')
        return false;
    if (strstr(root, "..") || strstr(root, "//"))
        return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)root[i];
        if (!isalnum(c) && c != '/' && c != '_' && c != '-')
            return false;
    }
    return true;
}

static bool forbidden_ipv4(const struct in_addr *in, bool allow_loopback)
{
    uint32_t ip = ntohl(in->s_addr);
    if (ip == 0 || ip == 0xffffffffu)
        return true;
    if ((ip & 0xf0000000u) == 0xe0000000u) // multicast 224.0.0.0/4
        return true;
    if (!allow_loopback && (ip & 0xff000000u) == 0x7f000000u)
        return true;
    return false;
}

static bool forbidden_addr(const struct sockaddr *sa, socklen_t len, bool allow_loopback, char *err, size_t err_len)
{
    if (sa->sa_family == AF_INET && len >= (socklen_t)sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *in4 = (const struct sockaddr_in *)sa;
        if (forbidden_ipv4(&in4->sin_addr, allow_loopback)) {
            set_err(err, err_len, "disallowed address");
            return true;
        }
        if (s_hooks.is_self_addr && s_hooks.is_self_addr(s_hooks.ctx, sa, len)) {
            set_err(err, err_len, "cannot target bridge itself");
            return true;
        }
        return false;
    }
#ifdef AF_INET6
    if (sa->sa_family == AF_INET6 && len >= (socklen_t)sizeof(struct sockaddr_in6)) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;
        if (IN6_IS_ADDR_UNSPECIFIED(&in6->sin6_addr) || IN6_IS_ADDR_MULTICAST(&in6->sin6_addr) ||
            (!allow_loopback && IN6_IS_ADDR_LOOPBACK(&in6->sin6_addr))) {
            set_err(err, err_len, "disallowed address");
            return true;
        }
        if (IN6_IS_ADDR_V4MAPPED(&in6->sin6_addr)) {
            struct in_addr v4;
            memcpy(&v4.s_addr, &in6->sin6_addr.s6_addr[12], 4);
            if (forbidden_ipv4(&v4, allow_loopback)) {
                set_err(err, err_len, "disallowed address");
                return true;
            }
        }
        if (s_hooks.is_self_addr && s_hooks.is_self_addr(s_hooks.ctx, sa, len)) {
            set_err(err, err_len, "cannot target bridge itself");
            return true;
        }
        return false;
    }
#endif
    return false;
}

bool scan_target_validate(const scan_target_config_t *cfg, bool allow_loopback, char *err, size_t err_len)
{
    set_err(err, err_len, "");
    if (!cfg) {
        set_err(err, err_len, "invalid config");
        return false;
    }
    if (cfg->mode != SCAN_TARGET_USB && cfg->mode != SCAN_TARGET_NET) {
        set_err(err, err_len, "invalid mode");
        return false;
    }
    if (!cfg->port) {
        set_err(err, err_len, "invalid port");
        return false;
    }
    if (!valid_root_path(cfg->root)) {
        set_err(err, err_len, "invalid root path");
        return false;
    }
    if (cfg->host[0]) {
        if (!valid_host_syntax(cfg->host)) {
            set_err(err, err_len, "invalid host");
            return false;
        }
        if (!allow_loopback && (!strcasecmp(cfg->host, "localhost") || !strcasecmp(cfg->host, "localhost.localdomain"))) {
            set_err(err, err_len, "localhost not allowed");
            return false;
        }
        struct in_addr v4;
        if (inet_pton(AF_INET, cfg->host, &v4) == 1 && forbidden_ipv4(&v4, allow_loopback)) {
            set_err(err, err_len, "disallowed ip");
            return false;
        }
    } else if (cfg->mode == SCAN_TARGET_NET) {
        set_err(err, err_len, "host required for network mode");
        return false;
    }
    return true;
}

static void ensure_init(void)
{
    pthread_mutex_lock(&s_cfg_lock);
    if (!s_initialized) {
        scan_target_defaults(&s_cfg);
        s_initialized = true;
    }
    pthread_mutex_unlock(&s_cfg_lock);
}

void scan_target_init(const scan_target_config_t *initial, const scan_target_hooks_t *hooks)
{
    pthread_mutex_lock(&s_cfg_lock);
    s_hooks = hooks ? *hooks : (scan_target_hooks_t){0};
    scan_target_defaults(&s_cfg);
    if (initial) {
        scan_target_config_t cand = *initial;
        cand.version = SCAN_TARGET_VERSION;
        cand.host[sizeof(cand.host) - 1] = 0;
        cand.root[sizeof(cand.root) - 1] = 0;
        if (!cand.port)
            cand.port = SCAN_TARGET_DEFAULT_PORT;
        normalize_root(cand.root, sizeof(cand.root));
        if (scan_target_validate(&cand, s_hooks.allow_loopback, NULL, 0))
            s_cfg = cand;
    }
    s_probe_state = PROBE_IDLE;
    s_probe_model[0] = 0;
    s_probe_err[0] = 0;
    s_initialized = true;
    pthread_mutex_unlock(&s_cfg_lock);
}

void scan_target_get(scan_target_config_t *out)
{
    if (!out)
        return;
    ensure_init();
    pthread_mutex_lock(&s_cfg_lock);
    *out = s_cfg;
    pthread_mutex_unlock(&s_cfg_lock);
}

bool scan_target_is_net(void)
{
    ensure_init();
    pthread_mutex_lock(&s_cfg_lock);
    bool net = s_cfg.mode == SCAN_TARGET_NET && s_cfg.host[0] && s_cfg.port > 0;
    pthread_mutex_unlock(&s_cfg_lock);
    return net;
}

bool net_scan_configured(void)
{
    return scan_target_is_net();
}

void net_scan_detected_model(char *out, size_t n)
{
    if (!out || !n)
        return;
    ensure_init();
    pthread_mutex_lock(&s_cfg_lock);
    snprintf(out, n, "%s", s_probe_model);
    pthread_mutex_unlock(&s_cfg_lock);
}

// ---------------------------------------------------------------------------
// Minimal HTTP/1.x eSCL client helpers

static long long mono_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000LL + tv.tv_usec / 1000;
}

static void join_escl_path(const char *root, const char *suffix, char *out, size_t cap)
{
    if (!root || !root[0] || !strcmp(root, "/"))
        snprintf(out, cap, "%s", suffix);
    else
        snprintf(out, cap, "%s%s", root, suffix);
}

static int connect_host_timeout(const char *host, uint16_t port, int timeout_ms, volatile bool *cancel,
                                char *err, size_t err_len)
{
    set_err(err, err_len, "");
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo hints = {0};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct in_addr v4;
    if (inet_pton(AF_INET, host, &v4) == 1)
        hints.ai_flags |= AI_NUMERICHOST;

    struct addrinfo *res = NULL;
    int gai = getaddrinfo(host, port_str, &hints, &res);
    if (gai != 0 || !res) {
        set_err(err, err_len, "host resolution failed");
        return -1;
    }

    int connected_fd = -1;
    char last_err[96] = "connect failed";
    for (const struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        if (cancel && *cancel) {
            snprintf(last_err, sizeof(last_err), "canceled");
            break;
        }
        if (forbidden_addr(ai->ai_addr, ai->ai_addrlen, s_hooks.allow_loopback, last_err, sizeof(last_err)))
            continue;
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0)
            fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc < 0 && errno != EINPROGRESS) {
            snprintf(last_err, sizeof(last_err), "%s", errno == ECONNREFUSED ? "connection refused" : "connect failed");
            close(fd);
            continue;
        }
        if (rc != 0) {
            long long deadline = mono_ms() + (timeout_ms > 0 ? timeout_ms : NET_PROBE_DEFAULT_MS);
            int sel = 0;
            while (!cancel || !*cancel) {
                long long rem = deadline - mono_ms();
                if (rem <= 0) {
                    sel = 0;
                    break;
                }
                long long slice = rem > 250 ? 250 : rem;
                fd_set wfds;
                FD_ZERO(&wfds);
                FD_SET(fd, &wfds);
                struct timeval tv = {.tv_sec = (long)(slice / 1000), .tv_usec = (long)((slice % 1000) * 1000)};
                sel = select(fd + 1, NULL, &wfds, NULL, &tv);
                if (sel != 0)
                    break;
            }
            if (cancel && *cancel) {
                snprintf(last_err, sizeof(last_err), "canceled");
                close(fd);
                break;
            }
            if (sel <= 0) {
                snprintf(last_err, sizeof(last_err), "%s", sel == 0 ? "connect timeout" : "select failed");
                close(fd);
                continue;
            }
            int soerr = 0;
            socklen_t slen = sizeof(soerr);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) != 0 || soerr != 0) {
                snprintf(last_err, sizeof(last_err), "%s",
                         soerr == ECONNREFUSED ? "connection refused" :
                         soerr == ETIMEDOUT ? "connect timeout" : "connect failed");
                close(fd);
                continue;
            }
        }
        if (flags >= 0)
            fcntl(fd, F_SETFL, flags);
        const struct timeval stv = {.tv_sec = NET_SND_TIMEOUT_S, .tv_usec = 0};
        const struct timeval rtv = {.tv_sec = NET_RECV_SLICE_S, .tv_usec = 0};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
        connected_fd = fd;
        break;
    }
    freeaddrinfo(res);
    if (connected_fd < 0)
        set_err(err, err_len, last_err);
    return connected_fd;
}

static int send_all_buf(int fd, const void *data, size_t len)
{
    const uint8_t *p = data;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int find_header_end(const uint8_t *buf, size_t len, size_t *sep_len)
{
    for (size_t i = 0; i + 1 < len; i++) {
        if (i + 3 < len && buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            *sep_len = 4;
            return (int)i;
        }
        if (buf[i] == '\n' && buf[i + 1] == '\n') {
            *sep_len = 2;
            return (int)i;
        }
    }
    return -1;
}

typedef struct {
    int status;
    bool chunked;
    int64_t content_len;
    char location[192];
} http_resp_meta_t;

static void parse_header_block(char *hdr, http_resp_meta_t *meta)
{
    memset(meta, 0, sizeof(*meta));
    meta->content_len = -1;
    char *save = NULL;
    char *line = strtok_r(hdr, "\n", &save);
    if (!line)
        return;
    size_t ll = strlen(line);
    if (ll && line[ll - 1] == '\r')
        line[--ll] = 0;
    if (!strncasecmp(line, "HTTP/", 5)) {
        const char *sp = strchr(line, ' ');
        if (sp)
            meta->status = atoi(sp + 1);
    }
    while ((line = strtok_r(NULL, "\n", &save)) != NULL) {
        ll = strlen(line);
        if (ll && line[ll - 1] == '\r')
            line[--ll] = 0;
        if (!line[0])
            continue;
        if (!strncasecmp(line, "Transfer-Encoding:", 18)) {
            if (strcasestr(line + 18, "chunked"))
                meta->chunked = true;
        } else if (!strncasecmp(line, "Content-Length:", 15)) {
            meta->content_len = atoll(line + 15);
        } else if (!strncasecmp(line, "Location:", 9)) {
            char v[192];
            snprintf(v, sizeof(v), "%s", line + 9);
            trim_ws(v);
            snprintf(meta->location, sizeof(meta->location), "%s", v);
        }
    }
}

static int http_read_headers(int fd, uint8_t *buf, size_t cap, size_t *body_off, size_t *filled,
                             http_resp_meta_t *meta, int total_wait_ms, volatile bool *cancel,
                             char *err, size_t err_len)
{
    size_t len = 0;
    int hend = -1;
    size_t sep = 0;
    long long deadline = mono_ms() + (total_wait_ms > 0 ? total_wait_ms : 10000);
    while (len + 1 < cap) {
        if (cancel && *cancel) {
            set_err(err, err_len, "canceled");
            return -1;
        }
        hend = find_header_end(buf, len, &sep);
        if (hend >= 0)
            break;
        ssize_t n = recv(fd, buf + len, cap - 1 - len, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (mono_ms() < deadline)
                    continue;
                set_err(err, err_len, "read timeout");
                return -1;
            }
            set_err(err, err_len, "read failed");
            return -1;
        }
        if (n == 0)
            break;
        len += (size_t)n;
    }
    if (hend < 0) {
        set_err(err, err_len, "invalid http response");
        return -1;
    }
    buf[hend] = 0;
    parse_header_block((char *)buf, meta);
    *body_off = (size_t)hend + sep;
    *filled = len;
    return meta->status > 0 ? 0 : -1;
}

static int recv_more(int fd, uint8_t *buf, size_t cap, int stall_limit_s, volatile bool *cancel, bool *timed_out)
{
    long long last_rx = mono_ms();
    *timed_out = false;
    for (;;) {
        if (cancel && *cancel)
            return -2;
        ssize_t n = recv(fd, buf, cap, 0);
        if (n > 0)
            return (int)n;
        if (n == 0)
            return 0;
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (mono_ms() - last_rx < (long long)stall_limit_s * 1000LL)
                continue;
            *timed_out = true;
            return -1;
        }
        return -1;
    }
}

static int http_stream_body(int fd, const http_resp_meta_t *meta, const uint8_t *init, size_t init_len,
                            int stall_limit_s, int (*emit)(void *u, const uint8_t *data, size_t len), void *emit_u,
                            volatile bool *cancel, bool *timed_out)
{
    uint8_t rx[2048];
    size_t pos = 0, len = 0;
    if (init_len > sizeof(rx))
        return -1;
    if (init_len) {
        memcpy(rx, init, init_len);
        len = init_len;
    }

    if (!meta->chunked) {
        int64_t rem = meta->content_len;
        if (pos < len) {
            size_t avail = len - pos;
            if (rem >= 0 && (int64_t)avail > rem)
                avail = (size_t)rem;
            if (avail && emit(emit_u, rx + pos, avail) != 0)
                return -1;
            if (rem >= 0)
                rem -= (int64_t)avail;
        }
        while (rem != 0) {
            size_t ask = sizeof(rx);
            if (rem > 0 && (int64_t)ask > rem)
                ask = (size_t)rem;
            int n = recv_more(fd, rx, ask, stall_limit_s, cancel, timed_out);
            if (n < 0)
                return n;
            if (n == 0)
                break;
            if (emit(emit_u, rx, (size_t)n) != 0)
                return -1;
            if (rem > 0)
                rem -= n;
        }
        return rem > 0 ? -1 : 0;
    }

    // Chunked transfer decoding
    for (;;) {
        char line[64];
        size_t lpos = 0;
        for (;;) {
            while (pos == len) {
                int n = recv_more(fd, rx, sizeof(rx), stall_limit_s, cancel, timed_out);
                if (n <= 0)
                    return n == 0 ? -1 : n;
                pos = 0;
                len = (size_t)n;
            }
            char ch = (char)rx[pos++];
            if (ch == '\n')
                break;
            if (ch != '\r' && lpos + 1 < sizeof(line))
                line[lpos++] = ch;
        }
        line[lpos] = 0;
        char *semi = strchr(line, ';');
        if (semi)
            *semi = 0;
        trim_ws(line);
        if (!line[0])
            continue;
        char *end = NULL;
        errno = 0;
        unsigned long long csize = strtoull(line, &end, 16);
        if (errno || end == line || *end)
            return -1;
        if (csize == 0)
            return 0;

        uint64_t rem = (uint64_t)csize;
        while (rem > 0) {
            if (pos == len) {
                int n = recv_more(fd, rx, sizeof(rx), stall_limit_s, cancel, timed_out);
                if (n <= 0)
                    return n == 0 ? -1 : n;
                pos = 0;
                len = (size_t)n;
            }
            size_t avail = len - pos;
            if ((uint64_t)avail > rem)
                avail = (size_t)rem;
            if (emit(emit_u, rx + pos, avail) != 0)
                return -1;
            pos += avail;
            rem -= avail;
        }
        // Consume CRLF after chunk payload
        for (int cr = 0; cr < 2; cr++) {
            if (pos == len) {
                int n = recv_more(fd, rx, sizeof(rx), stall_limit_s, cancel, timed_out);
                if (n <= 0)
                    return n == 0 ? 0 : n;
                pos = 0;
                len = (size_t)n;
            }
            if (cr == 0 && rx[pos] == '\r') {
                pos++;
            } else if (rx[pos] == '\n') {
                pos++;
                break;
            } else {
                break;
            }
        }
    }
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} probe_acc_t;

static int probe_emit(void *u, const uint8_t *data, size_t len)
{
    probe_acc_t *a = u;
    if (a->len + len < a->cap) {
        memcpy(a->buf + a->len, data, len);
        a->len += len;
        a->buf[a->len] = 0;
    } else if (a->len + 1 < a->cap) {
        size_t take = a->cap - 1 - a->len;
        memcpy(a->buf + a->len, data, take);
        a->len += take;
        a->buf[a->len] = 0;
    }
    return 0;
}

static void xml_tag_get(const char *xml, const char *name, char *out, size_t n)
{
    size_t nl = strlen(name);
    if (!n)
        return;
    out[0] = 0;
    for (const char *p = strstr(xml, name); p; p = strstr(p + 1, name)) {
        if (p[nl] != '>' || p == xml)
            continue;
        const char *q = p - 1;
        if (*q == ':') {
            while (q > xml && q[-1] != '<' && q[-1] != '/' && q[-1] != '>' && q[-1] != ' ')
                q--;
            q--;
        }
        if (q < xml || *q != '<')
            continue;
        const char *v = p + nl + 1, *e = strchr(v, '<');
        size_t vl = e ? (size_t)(e - v) : strlen(v);
        if (vl >= n)
            vl = n - 1;
        memcpy(out, v, vl);
        out[vl] = 0;
        trim_ws(out);
        return;
    }
}

static void host_header_val(const char *host, uint16_t port, char *out, size_t n)
{
    if (port == 80)
        snprintf(out, n, "%s", host);
    else
        snprintf(out, n, "%s:%u", host, (unsigned)port);
}

#ifdef ESP_PLATFORM
static int normalize_job_path(const char *root, const char *loc, char *out, size_t cap);
typedef struct {
    char *body;
    size_t body_cap;
    size_t body_len;
    char location[260];
    int (*emit)(void *u, const uint8_t *data, size_t len);
    void *emit_u;
    bool bad_emit;
} https_escl_ctx_t;

static esp_err_t https_escl_event(esp_http_client_event_t *event)
{
    https_escl_ctx_t *ctx = event->user_data;
    if (!ctx)
        return ESP_OK;
    if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key && event->header_value &&
        !strcasecmp(event->header_key, "Location")) {
        snprintf(ctx->location, sizeof(ctx->location), "%s", event->header_value);
    } else if (event->event_id == HTTP_EVENT_ON_DATA && event->data && event->data_len > 0) {
        if (ctx->emit) {
            if (ctx->emit(ctx->emit_u, event->data, (size_t)event->data_len) < 0)
                ctx->bad_emit = true;
        } else if (ctx->body && ctx->body_cap > 0 && ctx->body_len < ctx->body_cap) {
            size_t n = (size_t)event->data_len;
            if (n > ctx->body_cap - ctx->body_len)
                n = ctx->body_cap - ctx->body_len;
            memcpy(ctx->body + ctx->body_len, event->data, n);
            ctx->body_len += n;
            ctx->body[ctx->body_len] = 0;
        }
    }
    return ESP_OK;
}

static bool resolve_allowed_https_addr(const char *host, uint16_t port, char *addr_lit, size_t cap,
                                       char *err, size_t err_len)
{
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
    struct addrinfo hints = {0};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct in_addr v4;
    if (inet_pton(AF_INET, host, &v4) == 1)
        hints.ai_flags |= AI_NUMERICHOST;
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
        set_err(err, err_len, "host resolution failed");
        return false;
    }
    char last_err[96] = "disallowed address";
    bool found = false;
    for (const struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        if (forbidden_addr(ai->ai_addr, ai->ai_addrlen, s_hooks.allow_loopback, last_err, sizeof(last_err)))
            continue;
        if (ai->ai_family == AF_INET && ai->ai_addrlen >= (socklen_t)sizeof(struct sockaddr_in)) {
            const struct sockaddr_in *in4 = (const struct sockaddr_in *)ai->ai_addr;
            if (inet_ntop(AF_INET, &in4->sin_addr, addr_lit, (socklen_t)cap)) {
                found = true;
                break;
            }
        }
#ifdef AF_INET6
        if (ai->ai_family == AF_INET6 && ai->ai_addrlen >= (socklen_t)sizeof(struct sockaddr_in6)) {
            const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)ai->ai_addr;
            char raw6[64];
            if (inet_ntop(AF_INET6, &in6->sin6_addr, raw6, sizeof(raw6))) {
                int n = snprintf(addr_lit, cap, "[%s]", raw6);
                if (n > 0 && (size_t)n < cap) {
                    found = true;
                    break;
                }
            }
        }
#endif
    }
    freeaddrinfo(res);
    if (!found)
        set_err(err, err_len, last_err);
    return found;
}

static int https_escl_request(const char *host, uint16_t port, const char *path,
                              const char *method, const char *body, https_escl_ctx_t *ctx,
                              int timeout_ms, char *err, size_t err_len)
{
    char resolved[72];
    if (!resolve_allowed_https_addr(host, port, resolved, sizeof(resolved), err, err_len))
        return -1;
    char url[384], hval[80];
    int n = snprintf(url, sizeof(url), "https://%s:%u%s", resolved, (unsigned)port, path);
    if (n <= 0 || (size_t)n >= sizeof(url)) {
        set_err(err, err_len, "HTTPS URL too long");
        return -1;
    }
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = timeout_ms > 0 ? timeout_ms : 10000,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        .disable_auto_redirect = true,
        .keep_alive_enable = false,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .skip_cert_common_name_check = true,
        .event_handler = https_escl_event,
        .user_data = ctx,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        set_err(err, err_len, "HTTPS client allocation failed");
        return -1;
    }
    host_header_val(host, port, hval, sizeof(hval));
    esp_http_client_set_header(client, "Host", hval);
    esp_http_client_set_method(client, !strcasecmp(method, "POST") ? HTTP_METHOD_POST : HTTP_METHOD_GET);
    if (body && esp_http_client_set_post_field(client, body, (int)strlen(body)) != ESP_OK) {
        esp_http_client_cleanup(client);
        set_err(err, err_len, "HTTPS request body failed");
        return -1;
    }
    if (body)
        esp_http_client_set_header(client, "Content-Type", "text/xml; charset=utf-8");
    esp_err_t rc = esp_http_client_perform(client);
    int status = rc == ESP_OK ? esp_http_client_get_status_code(client) : 0;
    esp_http_client_cleanup(client);
    if (rc != ESP_OK || ctx->bad_emit) {
        set_err(err, err_len, "HTTPS eSCL request failed");
        return -1;
    }
    return status;
}

static int net_scan_probe_https(const char *host, uint16_t port, const char *root,
                                char *model, size_t model_len, char *err, size_t err_len)
{
    char path[64];
    join_escl_path(root, "/ScannerCapabilities", path, sizeof(path));
    char *body = calloc(1, ESCL_PROBE_MAX_BODY + 1);
    if (!body) {
        set_err(err, err_len, "HTTPS client allocation failed");
        return -1;
    }
    https_escl_ctx_t ctx = {.body = body, .body_cap = ESCL_PROBE_MAX_BODY};
    int status = https_escl_request(host, port, path, "GET", NULL, &ctx, NET_PROBE_DEFAULT_MS, err, err_len);
    if (status != 200 || !strstr(body, "ScannerCapabilities")) {
        free(body);
        if (!err || !err[0]) set_err(err, err_len, status ? "not an eSCL scanner" : "HTTPS eSCL unavailable");
        return -1;
    }
    if (model && model_len)
        xml_tag_get(body, "MakeAndModel", model, model_len);
    free(body);
    set_err(err, err_len, "");
    return 0;
}

static int net_scan_acquire_https(const scan_target_config_t *cfg, const char *post_path,
                                  const char *xml, int xlen, int (*emit)(void *, const uint8_t *, size_t),
                                  void *emit_u, char *err, size_t err_len)
{
    https_escl_ctx_t post = {0};
    int status = https_escl_request(cfg->host, cfg->port, post_path, "POST", xml, &post, 10000, err, err_len);
    if (status != 201 && status != 200) return status == 503 ? PIXMA_EBUSY : PIXMA_EPROTO;
    char job[260];
    if (normalize_job_path(cfg->root, post.location, job, sizeof(job)) != 0) {
        set_err(err, err_len, "HTTPS eSCL returned an invalid job location");
        return PIXMA_EPROTO;
    }
    char next[280];
    snprintf(next, sizeof(next), "%s/NextDocument", job);
    https_escl_ctx_t doc = {.emit = emit, .emit_u = emit_u};
    status = https_escl_request(cfg->host, cfg->port, next, "GET", NULL, &doc, 60000, err, err_len);
    if (status != 200) return status == 503 ? PIXMA_EBUSY : PIXMA_EPROTO;
    return PIXMA_OK;
}
#endif

static bool self_ip_check(const char *host, char *err, size_t err_len);

int net_scan_probe(const char *host, uint16_t port, const char *root, int timeout_ms,
                   char *model, size_t model_len, char *err, size_t err_len)
{
    set_err(model, model_len, "");
    set_err(err, err_len, "");
    scan_target_config_t check;
    scan_target_defaults(&check);
    check.mode = SCAN_TARGET_NET;
    check.port = port;
    snprintf(check.host, sizeof(check.host), "%s", host ? host : "");
    snprintf(check.root, sizeof(check.root), "%s", root && root[0] ? root : SCAN_TARGET_DEFAULT_ROOT);
    normalize_root(check.root, sizeof(check.root));
    if (!scan_target_validate(&check, s_hooks.allow_loopback, err, err_len))
        return -1;
    if (self_ip_check(check.host, err, err_len))
        return -1;

#ifdef ESP_PLATFORM
    if (check.port == 443)
        return net_scan_probe_https(check.host, check.port, check.root, model, model_len, err, err_len);
#endif

    int wait_ms = timeout_ms > 0 ? timeout_ms : NET_PROBE_DEFAULT_MS;
    int fd = connect_host_timeout(check.host, check.port, wait_ms, NULL, err, err_len);
    if (fd < 0)
        return -1;

    char path[64], hval[80], req[256];
    join_escl_path(check.root, "/ScannerCapabilities", path, sizeof(path));
    host_header_val(check.host, check.port, hval, sizeof(hval));
    int rlen = snprintf(req, sizeof(req),
                        "GET %s HTTP/1.1\r\nHost: %s\r\nAccept: text/xml, application/xml\r\nConnection: close\r\n\r\n",
                        path, hval);
    if (rlen <= 0 || (size_t)rlen >= sizeof(req) || send_all_buf(fd, req, (size_t)rlen) != 0) {
        close(fd);
        set_err(err, err_len, "connect failed");
        return -1;
    }

    uint8_t hbuf[2048];
    size_t body_off = 0, filled = 0;
    http_resp_meta_t meta;
    if (http_read_headers(fd, hbuf, sizeof(hbuf), &body_off, &filled, &meta, wait_ms, NULL, err, err_len) != 0) {
        close(fd);
        return -1;
    }
    if (meta.status == 301 || meta.status == 302 || meta.status == 307 || meta.status == 308) {
        close(fd);
        if (!strncasecmp(meta.location, "https://", 8))
            set_err(err, err_len, "https required");
        else
            set_err(err, err_len, "not an eSCL scanner");
        return -1;
    }
    if (meta.status != 200) {
        close(fd);
        char msg[32];
        snprintf(msg, sizeof(msg), "http %d", meta.status);
        set_err(err, err_len, meta.status == 404 ? "not an eSCL scanner" : msg);
        return -1;
    }

    char *xml = malloc(ESCL_PROBE_MAX_BODY + 1);
    if (!xml) {
        close(fd);
        set_err(err, err_len, "connect failed");
        return -1;
    }
    xml[0] = 0;
    probe_acc_t acc = {.buf = xml, .len = 0, .cap = ESCL_PROBE_MAX_BODY + 1};
    bool timed_out = false;
    int brc = http_stream_body(fd, &meta, hbuf + body_off, filled - body_off,
                               (wait_ms + 999) / 1000, probe_emit, &acc, NULL, &timed_out);
    close(fd);
    if (brc != 0 && acc.len == 0) {
        free(xml);
        set_err(err, err_len, timed_out ? "connect timeout" : "not an eSCL scanner");
        return -1;
    }
    if (!strstr(xml, "ScannerCapabilities")) {
        free(xml);
        set_err(err, err_len, "not an eSCL scanner");
        return -1;
    }
    if (model && model_len)
        xml_tag_get(xml, "MakeAndModel", model, model_len);
    free(xml);
    set_err(err, err_len, "");
    return 0;
}

typedef struct {
    int (*emit)(void *u, const uint8_t *data, size_t len);
    void *emit_u;
    size_t total;
    uint8_t first[2];
    bool bad_magic;
} jpeg_sink_t;

static int jpeg_stream_emit(void *u, const uint8_t *data, size_t len)
{
    jpeg_sink_t *s = u;
    if (!len)
        return 0;
    for (size_t i = 0; i < len && s->total + i < 2; i++)
        s->first[s->total + i] = data[i];
    if (s->total < 2 && s->total + len >= 2) {
        if (s->first[0] != 0xff || s->first[1] != 0xd8) {
            s->bad_magic = true;
            return -1;
        }
    }
    s->total += len;
    return s->emit(s->emit_u, data, len);
}

static int normalize_job_path(const char *root, const char *loc, char *out, size_t cap)
{
    if (!loc || !loc[0])
        return -1;
    const char *p = loc;
    if (!strncasecmp(p, "https://", 8))
        return -1;
    if (!strncasecmp(p, "http://", 7)) {
        p = strchr(p + 7, '/');
        if (!p)
            return -1;
    }
    if (p[0] == '/') {
        snprintf(out, cap, "%s", p);
    } else {
        char pfx[64];
        join_escl_path(root, "/ScanJobs/", pfx, sizeof(pfx));
        snprintf(out, cap, "%s%s", pfx, p);
    }
    size_t len = strlen(out);
    while (len > 1 && out[len - 1] == '/')
        out[--len] = 0;
    return len > 1 ? 0 : -1;
}

static void send_best_effort_delete(const scan_target_config_t *cfg, const char *job_path)
{
    int fd = connect_host_timeout(cfg->host, cfg->port, 1000, NULL, NULL, 0);
    if (fd < 0)
        return;
    char hval[80], req[512];
    host_header_val(cfg->host, cfg->port, hval, sizeof(hval));
    int n = snprintf(req, sizeof(req), "DELETE %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", job_path, hval);
    if (n > 0 && (size_t)n < sizeof(req))
        (void)send_all_buf(fd, req, (size_t)n);
    close(fd);
}

static bool sleep_cancellable_ms(int ms, volatile bool *cancel)
{
    for (int rem = ms; rem > 0; rem -= 50) {
        if (cancel && *cancel)
            return false;
        int step = rem > 50 ? 50 : rem;
        usleep((useconds_t)step * 1000u);
    }
    return !(cancel && *cancel);
}

static bool is_scan_wake_retryable_err(const char *err)
{
    return err && (!strcmp(err, "connect timeout") || !strcmp(err, "connection refused") ||
                   !strcmp(err, "connect failed"));
}

static int connect_host_wake(const char *host, uint16_t port, volatile bool *cancel, char *err, size_t err_len)
{
    static const int wake_timeouts_ms[4] = {3000, 3500, 3500, 4000};
    static const int refused_backoff_ms[3] = {1000, 1500, 2000};
    static const int timeout_backoff_ms[3] = {400, 600, 800};
    char local_err[96] = "";
    for (int attempt = 0; attempt < 4; attempt++) {
        int fd = connect_host_timeout(host, port, wake_timeouts_ms[attempt], cancel, local_err, sizeof(local_err));
        if (fd >= 0) {
            set_err(err, err_len, "");
            return fd;
        }
        if (attempt >= 3 || !is_scan_wake_retryable_err(local_err) || (cancel && *cancel))
            break;
        LOGI("waking scanner %s:%u (%s), retry %d/3", host, (unsigned)port, local_err, attempt + 1);
        int backoff = !strcmp(local_err, "connect timeout") ? timeout_backoff_ms[attempt] : refused_backoff_ms[attempt];
        if (!sleep_cancellable_ms(backoff, cancel)) {
            snprintf(local_err, sizeof(local_err), "canceled");
            break;
        }
    }
    set_err(err, err_len, local_err);
    return -1;
}

int net_scan_acquire_jpeg(const pixma_params_t *params, bool gray,
                          int (*emit)(void *u, const uint8_t *data, size_t len), void *emit_u,
                          void (*phase)(void *u, const char *name), void *phase_u,
                          volatile bool *cancel)
{
    if (!params || !emit || params->dpi <= 0 || params->w <= 0 || params->h <= 0)
        return PIXMA_EINVAL;
    scan_target_config_t cfg;
    scan_target_get(&cfg);
    if (cfg.mode != SCAN_TARGET_NET || !cfg.host[0] || !cfg.port)
        return PIXMA_EIO;

    int x300 = (params->x * 300) / params->dpi;
    int y300 = (params->y * 300) / params->dpi;
    int w300 = (params->w * 300 + params->dpi / 2) / params->dpi;
    int h300 = (params->h * 300 + params->dpi / 2) / params->dpi;
    if (w300 < 1) w300 = 1;
    if (h300 < 1) h300 = 1;

    if (phase) phase(phase_u, "escl_post");

    char xml[768];
    int xlen = snprintf(xml, sizeof(xml),
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n"
        "<scan:ScanSettings xmlns:scan=\"http://schemas.hp.com/imaging/escl/2011/05/03\" "
        "xmlns:pwg=\"http://www.pwg.org/schemas/2010/12/sm\">\r\n"
        "<pwg:Version>2.0</pwg:Version>\r\n"
        "<pwg:ScanRegions><pwg:ScanRegion>\r\n"
        "<pwg:ContentRegionUnits>escl:ThreeHundredthsOfInches</pwg:ContentRegionUnits>\r\n"
        "<pwg:XOffset>%d</pwg:XOffset><pwg:YOffset>%d</pwg:YOffset>\r\n"
        "<pwg:Width>%d</pwg:Width><pwg:Height>%d</pwg:Height>\r\n"
        "</pwg:ScanRegion></pwg:ScanRegions>\r\n"
        "<pwg:InputSource>%s</pwg:InputSource>\r\n"
        "<scan:ColorMode>%s</scan:ColorMode>\r\n"
        "<pwg:DocumentFormat>image/jpeg</pwg:DocumentFormat>\r\n"
        "<scan:XResolution>%d</scan:XResolution><scan:YResolution>%d</scan:YResolution>\r\n"
        "</scan:ScanSettings>\r\n",
        x300, y300, w300, h300, params->adf ? "Feeder" : "Platen",
        gray ? "Grayscale8" : "RGB24", params->dpi, params->dpi);
    if (xlen <= 0 || (size_t)xlen >= sizeof(xml))
        return PIXMA_EINVAL;

#ifdef ESP_PLATFORM
    if (cfg.port == 443) {
        char https_post_path[64];
        join_escl_path(cfg.root, "/ScanJobs", https_post_path, sizeof(https_post_path));
        int rc = PIXMA_EIO;
        jpeg_sink_t js = {.emit = emit, .emit_u = emit_u};
        for (int attempt = 0; attempt < 3; attempt++) {
            js = (jpeg_sink_t){.emit = emit, .emit_u = emit_u};
            rc = net_scan_acquire_https(&cfg, https_post_path,
                                        xml, xlen, jpeg_stream_emit, &js, NULL, 0);
            if (rc == PIXMA_OK || js.total > 0 || js.bad_magic ||
                (rc != PIXMA_EIO && rc != PIXMA_ETIMEDOUT) || attempt >= 2)
                break;
            LOGI("waking HTTPS scanner %s:443 (rc=%d), retry %d/2", cfg.host, rc, attempt + 1);
            if (!sleep_cancellable_ms(1000, cancel))
                return PIXMA_ECANCELED;
        }
        if (rc != PIXMA_OK || js.bad_magic || js.total < ESCL_MIN_JPEG_BYTES)
            return rc == PIXMA_OK ? PIXMA_EPROTO : rc;
        return PIXMA_OK;
    }
#endif

    char err[96] = "";
    char post_path[64], hval[80], req[512];
    join_escl_path(cfg.root, "/ScanJobs", post_path, sizeof(post_path));
    host_header_val(cfg.host, cfg.port, hval, sizeof(hval));
    int rlen = snprintf(req, sizeof(req),
                        "POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: text/xml; charset=utf-8\r\n"
                        "Content-Length: %d\r\nConnection: close\r\n\r\n",
                        post_path, hval, xlen);
    if (rlen <= 0 || (size_t)rlen >= sizeof(req)) {
        if (phase) phase(phase_u, NULL);
        return PIXMA_EINVAL;
    }

    uint8_t hbuf[2048];
    size_t body_off = 0, filled = 0;
    http_resp_meta_t meta = {0};
    for (int post_attempt = 0; post_attempt < 3; post_attempt++) {
        int fd = post_attempt == 0
                     ? connect_host_wake(cfg.host, cfg.port, cancel, err, sizeof(err))
                     : connect_host_timeout(cfg.host, cfg.port, 4000, cancel, err, sizeof(err));
        if (fd < 0) {
            if (cancel && *cancel) return PIXMA_ECANCELED;
            if (phase) phase(phase_u, NULL);
            return !strcmp(err, "connect timeout") ? PIXMA_ETIMEDOUT : PIXMA_EIO;
        }
        if (send_all_buf(fd, req, (size_t)rlen) != 0 || send_all_buf(fd, xml, (size_t)xlen) != 0) {
            close(fd);
            if (phase) phase(phase_u, NULL);
            return (cancel && *cancel) ? PIXMA_ECANCELED : PIXMA_EIO;
        }
        body_off = filled = 0;
        memset(&meta, 0, sizeof(meta));
        if (http_read_headers(fd, hbuf, sizeof(hbuf), &body_off, &filled, &meta, 5000, cancel, err, sizeof(err)) != 0) {
            close(fd);
            if (cancel && *cancel) return PIXMA_ECANCELED;
            if (phase) phase(phase_u, NULL);
            return !strcmp(err, "read timeout") ? PIXMA_ETIMEDOUT : PIXMA_EPROTO;
        }
        close(fd);
        if (meta.status == 503 && post_attempt < 2) {
            LOGI("scanner %s:%u warming up (HTTP 503), retry %d/2", cfg.host, (unsigned)cfg.port, post_attempt + 1);
            if (!sleep_cancellable_ms(1000, cancel))
                return PIXMA_ECANCELED;
            continue;
        }
        break;
    }

    if (meta.status == 503) {
        if (phase) phase(phase_u, NULL);
        return PIXMA_EBUSY;
    }
    if (meta.status != 201 && meta.status != 200) {
        if (phase) phase(phase_u, NULL);
        return PIXMA_EPROTO;
    }

    char job_path[260], doc_path[280];
    if (normalize_job_path(cfg.root, meta.location, job_path, sizeof(job_path)) != 0) {
        if (phase) phase(phase_u, NULL);
        return PIXMA_EPROTO;
    }
    snprintf(doc_path, sizeof(doc_path), "%s/NextDocument", job_path);

    if (phase) phase(phase_u, "escl_read");

    int doc_fd = -1;
    http_resp_meta_t doc_meta = {0};
    for (int attempt = 0; attempt < 5; attempt++) {
        if (cancel && *cancel) {
            send_best_effort_delete(&cfg, job_path);
            return PIXMA_ECANCELED;
        }
        doc_fd = connect_host_timeout(cfg.host, cfg.port, 4000, cancel, err, sizeof(err));
        if (doc_fd < 0) {
            if (cancel && *cancel) {
                send_best_effort_delete(&cfg, job_path);
                return PIXMA_ECANCELED;
            }
            if (phase) phase(phase_u, NULL);
            return !strcmp(err, "connect timeout") ? PIXMA_ETIMEDOUT : PIXMA_EIO;
        }
        rlen = snprintf(req, sizeof(req),
                        "GET %s HTTP/1.1\r\nHost: %s\r\nAccept: image/jpeg\r\nConnection: close\r\n\r\n",
                        doc_path, hval);
        if (rlen <= 0 || (size_t)rlen >= sizeof(req) || send_all_buf(doc_fd, req, (size_t)rlen) != 0) {
            close(doc_fd);
            if (phase) phase(phase_u, NULL);
            return (cancel && *cancel) ? PIXMA_ECANCELED : PIXMA_EIO;
        }
        body_off = filled = 0;
        if (http_read_headers(doc_fd, hbuf, sizeof(hbuf), &body_off, &filled, &doc_meta, 10000, cancel, err, sizeof(err)) != 0) {
            close(doc_fd);
            if (cancel && *cancel) {
                send_best_effort_delete(&cfg, job_path);
                return PIXMA_ECANCELED;
            }
            if (phase) phase(phase_u, NULL);
            return !strcmp(err, "read timeout") ? PIXMA_ETIMEDOUT : PIXMA_EPROTO;
        }
        if (doc_meta.status == 503 && attempt < 4) {
            close(doc_fd);
            doc_fd = -1;
            if (!sleep_cancellable_ms(500, cancel)) {
                send_best_effort_delete(&cfg, job_path);
                return PIXMA_ECANCELED;
            }
            continue;
        }
        break;
    }

    if (doc_fd < 0 || doc_meta.status != 200) {
        if (doc_fd >= 0) close(doc_fd);
        if (doc_meta.status == 503) {
            if (phase) phase(phase_u, NULL);
            return PIXMA_EBUSY;
        }
        if (phase) phase(phase_u, NULL);
        return PIXMA_EPROTO;
    }

    jpeg_sink_t js = {.emit = emit, .emit_u = emit_u};
    bool timed_out = false;
    int rc = http_stream_body(doc_fd, &doc_meta, hbuf + body_off, filled - body_off,
                              NET_STALL_LIMIT_S, jpeg_stream_emit, &js, cancel, &timed_out);
    close(doc_fd);

    if (cancel && *cancel) {
        send_best_effort_delete(&cfg, job_path);
        return PIXMA_ECANCELED;
    }
    if (rc != 0 || js.bad_magic || js.total < ESCL_MIN_JPEG_BYTES) {
        send_best_effort_delete(&cfg, job_path);
        if (phase) phase(phase_u, NULL);
        if (timed_out) return PIXMA_ETIMEDOUT;
        if (js.bad_magic || (rc == 0 && js.total < ESCL_MIN_JPEG_BYTES)) return PIXMA_EPROTO;
        return PIXMA_EIO;
    }
    return PIXMA_OK;
}

// ---------------------------------------------------------------------------
// JSON & HTTP endpoints

static const char *probe_name(probe_state_t p)
{
    return p == PROBE_OK ? "ok" : p == PROBE_FAILED ? "failed" : "idle";
}

int scan_target_status_json(void *ctx, char *buf, size_t n)
{
    (void)ctx;
    ensure_init();
    scan_target_config_t cfg;
    probe_state_t pstate;
    char model[96], perr[96];
    pthread_mutex_lock(&s_cfg_lock);
    cfg = s_cfg;
    pstate = s_probe_state;
    snprintf(model, sizeof(model), "%s", s_probe_model);
    snprintf(perr, sizeof(perr), "%s", s_probe_err);
    pthread_mutex_unlock(&s_cfg_lock);

    size_t p = 0;
#define PUT(...) (p += (size_t)snprintf(buf + p, p < n ? n - p : 0, __VA_ARGS__))
#define STR(s) (p = events_json_str(buf, p, n, (s)))
    PUT("{\"mode\":\"%s\",\"host\":", cfg.mode == SCAN_TARGET_NET ? "net" : "usb");
    STR(cfg.host);
    PUT(",\"port\":%u,\"root\":", (unsigned)cfg.port);
    STR(cfg.root);
    PUT(",\"probe\":\"%s\",\"model\":", probe_name(pstate));
    STR(model);
    PUT(",\"error\":");
    STR(perr);
    PUT("}");
#undef PUT
#undef STR
    return p < n ? (int)p : -1;
}

static const char *skip_ws(const char *p)
{
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    return p;
}

static bool parse_json_str(const char **pp, char *out, size_t cap)
{
    const char *p = skip_ws(*pp);
    if (*p != '"')
        return false;
    p++;
    size_t len = 0;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\') {
            char esc = *p++;
            if (!esc)
                return false;
            c = esc == 'n' ? '\n' : esc == 'r' ? '\r' : esc == 't' ? '\t' : (unsigned char)esc;
        } else if (c < 0x20) {
            return false;
        }
        if (out) {
            if (len + 1 >= cap)
                return false;
            out[len++] = (char)c;
        }
    }
    if (*p != '"')
        return false;
    if (out)
        out[len] = 0;
    *pp = p + 1;
    return true;
}

static const char *skip_json_val(const char *p)
{
    p = skip_ws(p);
    if (*p == '"')
        return parse_json_str(&p, NULL, 0) ? p : NULL;
    if (*p == '{' || *p == '[') {
        int depth = 1;
        char open = *p++, close = open == '{' ? '}' : ']';
        while (*p && depth > 0) {
            if (*p == '"') {
                p = parse_json_str(&p, NULL, 0) ? p : "";
                if (!*p && depth > 0)
                    return NULL;
            } else {
                if (*p == open) depth++;
                else if (*p == close) depth--;
                p++;
            }
        }
        return depth == 0 ? p : NULL;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p))
        p++;
    return p;
}

typedef struct {
    bool has_mode, has_host, has_port, has_root;
    char mode[16];
    char host[64];
    long port;
    char root[32];
} parsed_req_t;

static bool parse_target_json(const char *body, parsed_req_t *out)
{
    memset(out, 0, sizeof(*out));
    const char *p = skip_ws(body);
    if (!*p)
        return true;
    if (*p != '{')
        return false;
    p = skip_ws(p + 1);
    if (*p == '}')
        return !*skip_ws(p + 1);
    for (;;) {
        char key[32];
        if (!parse_json_str(&p, key, sizeof(key)))
            return false;
        p = skip_ws(p);
        if (*p != ':')
            return false;
        p = skip_ws(p + 1);
        if (!strcmp(key, "mode")) {
            if (!parse_json_str(&p, out->mode, sizeof(out->mode)))
                return false;
            out->has_mode = true;
        } else if (!strcmp(key, "host")) {
            if (!parse_json_str(&p, out->host, sizeof(out->host)))
                return false;
            out->has_host = true;
        } else if (!strcmp(key, "root")) {
            if (!parse_json_str(&p, out->root, sizeof(out->root)))
                return false;
            out->has_root = true;
        } else if (!strcmp(key, "port")) {
            char *end = NULL;
            if (*p != '-' && !isdigit((unsigned char)*p))
                return false;
            errno = 0;
            long v = strtol(p, &end, 10);
            if (errno || end == p)
                return false;
            out->port = v;
            out->has_port = true;
            p = end;
        } else {
            p = skip_json_val(p);
            if (!p)
                return false;
        }
        p = skip_ws(p);
        if (*p == ',') {
            p = skip_ws(p + 1);
            continue;
        }
        if (*p == '}')
            return !*skip_ws(p + 1);
        return false;
    }
}

static void send_json_error(airprint_http_t *h, const char *status, const char *err)
{
    char buf[192];
    size_t p = 0;
    p += (size_t)snprintf(buf + p, sizeof(buf) - p, "{\"ok\":false,\"error\":");
    p = events_json_str(buf, p, sizeof(buf), err);
    if (p + 2 <= sizeof(buf)) {
        buf[p++] = '}';
        buf[p] = 0;
    }
    airprint_http_send_ex(h, status, "application/json", "Cache-Control: no-store\r\n", buf, strlen(buf));
}

static int read_limited_body(airprint_http_t *h, char *buf, size_t max_bytes)
{
    size_t got = 0;
    while (got <= max_bytes) {
        int n = airprint_http_read_some(h, buf + got, max_bytes + 1 - got);
        if (n < 0)
            return -1;
        if (n == 0)
            break;
        got += (size_t)n;
    }
    if (got > max_bytes)
        return -2;
    buf[got] = 0;
    return (int)got;
}

static bool has_auth(airprint_http_t *h)
{
    if (s_hooks.authorize && !s_hooks.authorize(s_hooks.ctx, airprint_http_auth_token(h))) {
        static const char unauth[] = "{\"ok\":false,\"error\":\"Unauthorized\"}";
        airprint_http_send_ex(h, "401 Unauthorized", "application/json",
                              "WWW-Authenticate: Bearer realm=\"ESPPrint\"\r\nCache-Control: no-store\r\n",
                              unauth, sizeof(unauth) - 1);
        return false;
    }
    return true;
}

static bool self_ip_check(const char *host, char *err, size_t err_len)
{
    if (!s_hooks.is_self_addr)
        return false;
    struct addrinfo hints = {0};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct in_addr v4;
    if (inet_pton(AF_INET, host, &v4) == 1)
        hints.ai_flags |= AI_NUMERICHOST;
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res)
        return false;
    bool is_self = false;
    for (const struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        if (s_hooks.is_self_addr(s_hooks.ctx, ai->ai_addr, ai->ai_addrlen)) {
            is_self = true;
            set_err(err, err_len, "cannot target bridge itself");
            break;
        }
    }
    freeaddrinfo(res);
    return is_self;
}

static void record_probe_for(const scan_target_config_t *target, bool ok, const char *model, const char *err)
{
    pthread_mutex_lock(&s_cfg_lock);
    if (s_cfg.mode == SCAN_TARGET_NET && s_cfg.port == target->port &&
        !strcmp(s_cfg.host, target->host) && !strcmp(s_cfg.root, target->root)) {
        s_probe_state = ok ? PROBE_OK : PROBE_FAILED;
        snprintf(s_probe_model, sizeof(s_probe_model), "%s", model ? model : "");
        snprintf(s_probe_err, sizeof(s_probe_err), "%s", err ? err : "");
    }
    pthread_mutex_unlock(&s_cfg_lock);
    events_poke();
}

static void handle_get_target(airprint_http_t *h)
{
    char buf[512];
    int n = scan_target_status_json(NULL, buf, sizeof(buf));
    if (n < 2) {
        send_json_error(h, "503 Service Unavailable", "status too large");
        return;
    }
    airprint_http_send_ex(h, "200 OK", "application/json",
                          "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n", buf, (size_t)n);
}

static void handle_post_target(airprint_http_t *h)
{
    if (!has_auth(h))
        return;
    char body[514];
    int blen = read_limited_body(h, body, 512);
    if (blen == -2) {
        airprint_http_close_after_response(h);
        send_json_error(h, "413 Payload Too Large", "body too large");
        return;
    }
    if (blen < 0) {
        send_json_error(h, "400 Bad Request", "invalid body");
        return;
    }
    parsed_req_t req;
    if (!parse_target_json(body, &req)) {
        send_json_error(h, "400 Bad Request", "malformed json");
        return;
    }

    pthread_mutex_lock(&s_op_lock);
    if (s_hooks.is_busy && s_hooks.is_busy(s_hooks.ctx)) {
        pthread_mutex_unlock(&s_op_lock);
        send_json_error(h, "409 Conflict", "scan job active");
        return;
    }

    scan_target_config_t next;
    scan_target_get(&next);
    if (req.has_mode) {
        if (!strcmp(req.mode, "usb"))
            next.mode = SCAN_TARGET_USB;
        else if (!strcmp(req.mode, "net"))
            next.mode = SCAN_TARGET_NET;
        else {
            pthread_mutex_unlock(&s_op_lock);
            send_json_error(h, "400 Bad Request", "invalid mode");
            return;
        }
    }
    if (req.has_host) {
        trim_ws(req.host);
        snprintf(next.host, sizeof(next.host), "%s", req.host);
    }
    if (req.has_port) {
        if (req.port < 1 || req.port > 65535) {
            pthread_mutex_unlock(&s_op_lock);
            send_json_error(h, "400 Bad Request", "invalid port");
            return;
        }
        next.port = (uint16_t)req.port;
    } else if (!next.port) {
        next.port = SCAN_TARGET_DEFAULT_PORT;
    }
    if (req.has_root) {
        snprintf(next.root, sizeof(next.root), "%s", req.root);
        normalize_root(next.root, sizeof(next.root));
    } else if (!next.root[0]) {
        snprintf(next.root, sizeof(next.root), "%s", SCAN_TARGET_DEFAULT_ROOT);
    }

    char err[96] = "";
    if (!scan_target_validate(&next, s_hooks.allow_loopback, err, sizeof(err))) {
        pthread_mutex_unlock(&s_op_lock);
        send_json_error(h, "400 Bad Request", err);
        return;
    }
    if (next.mode == SCAN_TARGET_NET && self_ip_check(next.host, err, sizeof(err))) {
        pthread_mutex_unlock(&s_op_lock);
        send_json_error(h, "400 Bad Request", err);
        return;
    }
    if (s_hooks.save && s_hooks.save(s_hooks.ctx, &next) < 0) {
        pthread_mutex_unlock(&s_op_lock);
        send_json_error(h, "500 Internal Server Error", "failed to persist config");
        return;
    }

    pthread_mutex_lock(&s_cfg_lock);
    s_cfg = next;
    s_probe_state = PROBE_IDLE;
    s_probe_model[0] = 0;
    s_probe_err[0] = 0;
    pthread_mutex_unlock(&s_cfg_lock);

    if (s_hooks.on_change)
        s_hooks.on_change(s_hooks.ctx);
    events_poke();

    if (next.mode == SCAN_TARGET_NET) {
        char pmodel[96] = "", perr[96] = "";
        bool ok = net_scan_probe(next.host, next.port, next.root, NET_PROBE_DEFAULT_MS,
                                 pmodel, sizeof(pmodel), perr, sizeof(perr)) == 0;
        pthread_mutex_lock(&s_cfg_lock);
        s_probe_state = ok ? PROBE_OK : PROBE_FAILED;
        snprintf(s_probe_model, sizeof(s_probe_model), "%s", pmodel);
        snprintf(s_probe_err, sizeof(s_probe_err), "%s", perr);
        pthread_mutex_unlock(&s_cfg_lock);
        events_poke();
    }

    char resp[512];
    int rn = scan_target_status_json(NULL, resp, sizeof(resp));
    pthread_mutex_unlock(&s_op_lock);
    if (rn < 2) {
        send_json_error(h, "500 Internal Server Error", "encode error");
        return;
    }
    airprint_http_send_ex(h, "200 OK", "application/json", "Cache-Control: no-store\r\n", resp, (size_t)rn);
}

static void handle_post_test(airprint_http_t *h)
{
    if (!has_auth(h))
        return;
    char body[514];
    int blen = read_limited_body(h, body, 512);
    if (blen == -2) {
        airprint_http_close_after_response(h);
        send_json_error(h, "413 Payload Too Large", "body too large");
        return;
    }
    if (blen < 0) {
        send_json_error(h, "400 Bad Request", "invalid body");
        return;
    }
    parsed_req_t req;
    if (!parse_target_json(body, &req)) {
        send_json_error(h, "400 Bad Request", "malformed json");
        return;
    }
    scan_target_config_t cur;
    scan_target_get(&cur);
    char host[64], root[32];
    snprintf(host, sizeof(host), "%s", req.has_host ? req.host : cur.host);
    trim_ws(host);
    snprintf(root, sizeof(root), "%s", req.has_root ? req.root : cur.root);
    normalize_root(root, sizeof(root));
    uint16_t port = cur.port ? cur.port : SCAN_TARGET_DEFAULT_PORT;
    if (req.has_port) {
        if (req.port < 1 || req.port > 65535) {
            send_json_error(h, "400 Bad Request", "invalid port");
            return;
        }
        port = (uint16_t)req.port;
    }
    char err[96] = "", model[96] = "";
    bool ok = net_scan_probe(host, port, root, NET_PROBE_DEFAULT_MS, model, sizeof(model), err, sizeof(err)) == 0;
    if (!ok && is_scan_wake_retryable_err(err)) {
        usleep(600000u);
        ok = net_scan_probe(host, port, root, 2400, model, sizeof(model), err, sizeof(err)) == 0;
    }
    if (!ok && (!strcmp(err, "host required for network mode") || !strcmp(err, "invalid host") ||
                !strcmp(err, "invalid root path") || !strcmp(err, "localhost not allowed") ||
                !strcmp(err, "disallowed ip") || !strcmp(err, "disallowed address") ||
                !strcmp(err, "cannot target bridge itself"))) {
        send_json_error(h, "400 Bad Request", err);
        return;
    }
    scan_target_config_t tested = cur;
    tested.mode = SCAN_TARGET_NET;
    tested.port = port;
    snprintf(tested.host, sizeof(tested.host), "%s", host);
    snprintf(tested.root, sizeof(tested.root), "%s", root);
    record_probe_for(&tested, ok, model, err);

    char resp[512];
    size_t p = 0;
#define PUT(...) (p += (size_t)snprintf(resp + p, p < sizeof(resp) ? sizeof(resp) - p : 0, __VA_ARGS__))
#define STR(s) (p = events_json_str(resp, p, sizeof(resp), (s)))
    PUT("{\"ok\":%s,\"host\":", ok ? "true" : "false");
    STR(host);
    PUT(",\"port\":%u,\"root\":", (unsigned)port);
    STR(root);
    PUT(",\"model\":");
    STR(model);
    PUT(",\"error\":");
    STR(err);
    PUT("}");
#undef PUT
#undef STR
    if (p >= sizeof(resp)) {
        send_json_error(h, "500 Internal Server Error", "response truncated");
        return;
    }
    airprint_http_send_ex(h, "200 OK", "application/json", "Cache-Control: no-store\r\n", resp, p);
}

bool scan_target_http(airprint_http_t *h, const char *method, const char *path)
{
    if (!strcmp(path, "/api/scan-target")) {
        if (!strcmp(method, "GET") || !strcmp(method, "HEAD"))
            handle_get_target(h);
        else if (!strcmp(method, "POST"))
            handle_post_target(h);
        else
            airprint_http_send_ex(h, "405 Method Not Allowed", "text/plain", "Allow: GET, HEAD, POST\r\n", "", 0);
        return true;
    }
    if (!strcmp(path, "/api/scan-target/test")) {
        if (!strcmp(method, "POST"))
            handle_post_test(h);
        else
            airprint_http_send_ex(h, "405 Method Not Allowed", "text/plain", "Allow: POST\r\n", "", 0);
        return true;
    }
    return false;
}
