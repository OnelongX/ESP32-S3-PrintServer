#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "printer_target.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdatomic.h>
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
#include "esp_log.h"
#define LOGI(...) ESP_LOGI("target", __VA_ARGS__)
#define LOGW(...) ESP_LOGW("target", __VA_ARGS__)
#else
#define LOGI(fmt, ...) fprintf(stderr, "I target: " fmt "\n", ##__VA_ARGS__)
#define LOGW(fmt, ...) fprintf(stderr, "W target: " fmt "\n", ##__VA_ARGS__)
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define NET_CONNECT_TIMEOUT_MS 4000
#define NET_PROBE_DEFAULT_MS 1500
#define NET_SND_TIMEOUT_S 15
#define NET_TX_BUF_SIZE 4096

typedef enum {
    PROBE_IDLE = 0,
    PROBE_OK = 1,
    PROBE_FAILED = 2,
} probe_state_t;

static pthread_mutex_t s_cfg_lock = PTHREAD_MUTEX_INITIALIZER;
static printer_target_config_t s_cfg;
static printer_target_hooks_t s_hooks;
static bool s_initialized;
static probe_state_t s_probe_state;
static char s_probe_err[96];

static pthread_mutex_t s_op_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_fd_lock = PTHREAD_MUTEX_INITIALIZER;
static int s_active_fd = -1;
static atomic_bool s_job_active;
static atomic_bool s_canceled;
static atomic_bool s_maintenance;
static uint8_t s_tx_buf[NET_TX_BUF_SIZE];
static size_t s_tx_used;

static void set_err(char *err, size_t err_len, const char *msg)
{
    if (err && err_len)
        snprintf(err, err_len, "%s", msg ? msg : "");
}

void printer_target_defaults(printer_target_config_t *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    out->version = PRINTER_TARGET_VERSION;
    out->mode = PRINTER_TARGET_USB;
    out->port = PRINTER_TARGET_DEFAULT_PORT;
    snprintf(out->driver_id, sizeof(out->driver_id), "%s", PRINTER_TARGET_DEFAULT_DRIVER);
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

static bool forbidden_ipv4(const struct in_addr *in, bool allow_loopback)
{
    uint32_t ip = ntohl(in->s_addr);
    if (ip == 0 || ip == 0xffffffffu)
        return true;
    if ((ip & 0xf0000000u) == 0xe0000000u) // multicast 224.0.0.0/4
        return true;
    if (!allow_loopback && (ip & 0xff000000u) == 0x7f000000u) // 127.0.0.0/8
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

bool printer_target_validate(const printer_target_config_t *cfg, bool allow_loopback, char *err, size_t err_len)
{
    set_err(err, err_len, "");
    if (!cfg) {
        set_err(err, err_len, "invalid config");
        return false;
    }
    if (cfg->mode != PRINTER_TARGET_USB && cfg->mode != PRINTER_TARGET_NET) {
        set_err(err, err_len, "invalid mode");
        return false;
    }
    if (!cfg->port) {
        set_err(err, err_len, "invalid port");
        return false;
    }
    if (!cfg->driver_id[0] || !printer_driver_find(cfg->driver_id)) {
        set_err(err, err_len, "unknown printer driver");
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
    } else if (cfg->mode == PRINTER_TARGET_NET) {
        set_err(err, err_len, "host required for network mode");
        return false;
    }
    return true;
}

static void ensure_init(void)
{
    pthread_mutex_lock(&s_cfg_lock);
    if (!s_initialized) {
        printer_target_defaults(&s_cfg);
        s_initialized = true;
    }
    pthread_mutex_unlock(&s_cfg_lock);
}

void printer_target_init(const printer_target_config_t *initial, const printer_target_hooks_t *hooks)
{
    pthread_mutex_lock(&s_cfg_lock);
    s_hooks = hooks ? *hooks : (printer_target_hooks_t){0};
    printer_target_defaults(&s_cfg);
    if (initial) {
        printer_target_config_t cand = *initial;
        cand.version = PRINTER_TARGET_VERSION;
        cand.host[sizeof(cand.host) - 1] = 0;
        cand.driver_id[sizeof(cand.driver_id) - 1] = 0;
        if (!cand.port)
            cand.port = PRINTER_TARGET_DEFAULT_PORT;
        if (!cand.driver_id[0])
            snprintf(cand.driver_id, sizeof(cand.driver_id), "%s", PRINTER_TARGET_DEFAULT_DRIVER);
        if (printer_target_validate(&cand, s_hooks.allow_loopback, NULL, 0))
            s_cfg = cand;
    }
    s_probe_state = PROBE_IDLE;
    s_probe_err[0] = 0;
    s_initialized = true;
    pthread_mutex_unlock(&s_cfg_lock);
}

void printer_target_get(printer_target_config_t *out)
{
    if (!out)
        return;
    ensure_init();
    pthread_mutex_lock(&s_cfg_lock);
    *out = s_cfg;
    pthread_mutex_unlock(&s_cfg_lock);
}

bool printer_target_is_net(void)
{
    ensure_init();
    pthread_mutex_lock(&s_cfg_lock);
    bool net = s_cfg.mode == PRINTER_TARGET_NET && s_cfg.host[0] && s_cfg.port > 0;
    pthread_mutex_unlock(&s_cfg_lock);
    return net;
}

const printer_driver_t *printer_target_driver(void)
{
    ensure_init();
    pthread_mutex_lock(&s_cfg_lock);
    const printer_driver_t *drv = s_cfg.mode == PRINTER_TARGET_NET ? printer_driver_find(s_cfg.driver_id) : NULL;
    pthread_mutex_unlock(&s_cfg_lock);
    return drv;
}

bool net_printer_configured(void)
{
    return printer_target_is_net();
}

bool net_printer_job_active(void)
{
    return atomic_load(&s_job_active);
}

bool net_printer_maintenance_begin(void)
{
    if (pthread_mutex_trylock(&s_job_lock) != 0)
        return false;
    bool already = atomic_exchange(&s_maintenance, true);
    pthread_mutex_unlock(&s_job_lock);
    return !already;
}

void net_printer_maintenance_end(void)
{
    pthread_mutex_lock(&s_job_lock);
    atomic_store(&s_maintenance, false);
    pthread_mutex_unlock(&s_job_lock);
}

static int connect_host_timeout(const char *host, uint16_t port, int timeout_ms, char *err, size_t err_len)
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
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);
            struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
            rc = select(fd + 1, NULL, &wfds, NULL, &tv);
            if (rc <= 0) {
                snprintf(last_err, sizeof(last_err), "%s", rc == 0 ? "connect timeout" : "select failed");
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
        connected_fd = fd;
        break;
    }
    freeaddrinfo(res);
    if (connected_fd < 0)
        set_err(err, err_len, last_err);
    return connected_fd;
}

int net_printer_probe(const char *host, uint16_t port, int timeout_ms, char *err, size_t err_len)
{
    printer_target_config_t check;
    printer_target_defaults(&check);
    check.mode = PRINTER_TARGET_NET;
    check.port = port;
    snprintf(check.host, sizeof(check.host), "%s", host ? host : "");
    if (!printer_target_validate(&check, s_hooks.allow_loopback, err, err_len))
        return -1;
    int fd = connect_host_timeout(check.host, check.port, timeout_ms > 0 ? timeout_ms : NET_PROBE_DEFAULT_MS, err, err_len);
    if (fd < 0)
        return -1;
    close(fd);
    set_err(err, err_len, "");
    return 0;
}

static void record_probe_for(const printer_target_config_t *target, bool ok, const char *err)
{
    pthread_mutex_lock(&s_cfg_lock);
    if (s_cfg.mode == PRINTER_TARGET_NET && s_cfg.port == target->port && !strcmp(s_cfg.host, target->host)) {
        s_probe_state = ok ? PROBE_OK : PROBE_FAILED;
        snprintf(s_probe_err, sizeof(s_probe_err), "%s", err ? err : "");
    }
    pthread_mutex_unlock(&s_cfg_lock);
    events_poke();
}

int net_printer_job_begin(void)
{
    if (pthread_mutex_trylock(&s_job_lock) != 0)
        return -1;
    if (atomic_load(&s_maintenance)) {
        pthread_mutex_unlock(&s_job_lock);
        return -1;
    }
    printer_target_config_t cfg;
    printer_target_get(&cfg);
    if (cfg.mode != PRINTER_TARGET_NET || !cfg.host[0] || !cfg.port) {
        pthread_mutex_unlock(&s_job_lock);
        return -1;
    }
    char err[96] = "";
    int fd = connect_host_timeout(cfg.host, cfg.port, NET_CONNECT_TIMEOUT_MS, err, sizeof(err));
    if (fd < 0) {
        LOGW("connect %s:%u failed: %s", cfg.host, (unsigned)cfg.port, err);
        record_probe_for(&cfg, false, err);
        pthread_mutex_unlock(&s_job_lock);
        return -1;
    }
    struct timeval tv = {.tv_sec = NET_SND_TIMEOUT_S};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    pthread_mutex_lock(&s_fd_lock);
    s_active_fd = fd;
    pthread_mutex_unlock(&s_fd_lock);
    s_tx_used = 0;
    atomic_store(&s_canceled, false);
    atomic_store(&s_job_active, true);
    record_probe_for(&cfg, true, "");
    LOGI("connected to %s:%u (%s)", cfg.host, (unsigned)cfg.port, cfg.driver_id);
    return 0;
}

static int send_raw_all(const uint8_t *data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        if (atomic_load(&s_canceled))
            return -1;
        pthread_mutex_lock(&s_fd_lock);
        int fd = s_active_fd;
        pthread_mutex_unlock(&s_fd_lock);
        if (fd < 0)
            return -1;
        ssize_t n = send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR && !atomic_load(&s_canceled))
                continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

int net_printer_flush(void)
{
    if (!atomic_load(&s_job_active) || atomic_load(&s_canceled))
        return -1;
    if (!s_tx_used)
        return 0;
    size_t n = s_tx_used;
    s_tx_used = 0;
    return send_raw_all(s_tx_buf, n);
}

int net_printer_write(const uint8_t *data, size_t len)
{
    if (!atomic_load(&s_job_active) || atomic_load(&s_canceled))
        return -1;
    while (len) {
        if (s_tx_used == sizeof(s_tx_buf) && net_printer_flush() < 0)
            return -1;
        size_t take = sizeof(s_tx_buf) - s_tx_used;
        if (take > len)
            take = len;
        memcpy(s_tx_buf + s_tx_used, data, take);
        s_tx_used += take;
        data += take;
        len -= take;
    }
    return 0;
}

void net_printer_cancel(void)
{
    atomic_store(&s_canceled, true);
    pthread_mutex_lock(&s_fd_lock);
    if (s_active_fd >= 0)
        shutdown(s_active_fd, SHUT_RDWR);
    pthread_mutex_unlock(&s_fd_lock);
}

void net_printer_job_end(bool abort_job)
{
    if (!abort_job && !atomic_load(&s_canceled)) {
        if (net_printer_flush() < 0)
            abort_job = true;
    }
    s_tx_used = 0;

    pthread_mutex_lock(&s_fd_lock);
    int fd = s_active_fd;
    s_active_fd = -1;
    pthread_mutex_unlock(&s_fd_lock);

    if (fd >= 0) {
        if (abort_job || atomic_load(&s_canceled)) {
            const struct linger rst = {.l_onoff = 1, .l_linger = 0};
            setsockopt(fd, SOL_SOCKET, SO_LINGER, &rst, sizeof(rst));
        } else {
            shutdown(fd, SHUT_WR);
            struct timeval tv = {.tv_sec = 0, .tv_usec = 100000};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            uint8_t sink[128];
            while (recv(fd, sink, sizeof(sink), 0) > 0)
                ;
        }
        close(fd);
    }
    atomic_store(&s_job_active, false);
    atomic_store(&s_canceled, false);
    pthread_mutex_unlock(&s_job_lock);
}

// ---------------------------------------------------------------------------
// JSON & HTTP endpoints

static const char *probe_name(probe_state_t p)
{
    return p == PROBE_OK ? "ok" : p == PROBE_FAILED ? "failed" : "idle";
}

int printer_target_status_json(void *ctx, char *buf, size_t n)
{
    (void)ctx;
    ensure_init();
    printer_target_config_t cfg;
    probe_state_t pstate;
    char perr[96];
    pthread_mutex_lock(&s_cfg_lock);
    cfg = s_cfg;
    pstate = s_probe_state;
    snprintf(perr, sizeof(perr), "%s", s_probe_err);
    pthread_mutex_unlock(&s_cfg_lock);

    size_t p = 0;
#define PUT(...) (p += (size_t)snprintf(buf + p, p < n ? n - p : 0, __VA_ARGS__))
#define STR(s) (p = events_json_str(buf, p, n, (s)))
    PUT("{\"mode\":\"%s\",\"host\":", cfg.mode == PRINTER_TARGET_NET ? "net" : "usb");
    STR(cfg.host);
    PUT(",\"port\":%u,\"driver\":", (unsigned)cfg.port);
    STR(cfg.driver_id);
    PUT(",\"probe\":\"%s\",\"error\":", probe_name(pstate));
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
    bool has_mode, has_host, has_port, has_driver;
    char mode[16];
    char host[64];
    long port;
    char driver[32];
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
        } else if (!strcmp(key, "driver")) {
            if (!parse_json_str(&p, out->driver, sizeof(out->driver)))
                return false;
            out->has_driver = true;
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

static void handle_get_target(airprint_http_t *h)
{
    static const char *const featured[] = {
        "generic-pcl5e", "generic-pclxl", "generic-pclxl-color", "generic-ps", "generic-pclm",
        "generic-brlaser", "thermal-tspl", "thermal-escpos-80", "thermal-escpos-58",
        "brother-mfc7360", "brother-mfc7470d", "canon-mg2500",
    };
    size_t cap = 6144;
    char *buf = malloc(cap);
    if (!buf) {
        send_json_error(h, "503 Service Unavailable", "out of memory");
        return;
    }
    int n = printer_target_status_json(NULL, buf, cap);
    if (n < 2) {
        free(buf);
        send_json_error(h, "503 Service Unavailable", "status too large");
        return;
    }
    size_t p = (size_t)(n - 1); // overwrite trailing '}'
#define PUT(...) (p += (size_t)snprintf(buf + p, p < cap ? cap - p : 0, __VA_ARGS__))
#define STR(s) (p = events_json_str(buf, p, cap, (s)))
    PUT(",\"drivers\":[");
    bool first = true;
    for (size_t fi = 0; fi < sizeof(featured) / sizeof(featured[0]); fi++) {
        const printer_driver_t *d = printer_driver_find(featured[fi]);
        if (!d)
            continue;
        PUT("%s{\"id\":", first ? "" : ",");
        first = false;
        STR(d->id);
        PUT(",\"model\":");
        STR(d->make_model);
        PUT(",\"color\":%s}", d->color ? "true" : "false");
    }
    for (int i = 0; printer_drivers[i] && p < cap - 160; i++) {
        const printer_driver_t *d = printer_drivers[i];
        bool seen = false;
        for (size_t fi = 0; fi < sizeof(featured) / sizeof(featured[0]); fi++)
            if (!strcmp(d->id, featured[fi]))
                seen = true;
        if (seen)
            continue;
        PUT("%s{\"id\":", first ? "" : ",");
        first = false;
        STR(d->id);
        PUT(",\"model\":");
        STR(d->make_model);
        PUT(",\"color\":%s}", d->color ? "true" : "false");
    }
    PUT("]}");
#undef PUT
#undef STR
    if (p >= cap) {
        free(buf);
        send_json_error(h, "503 Service Unavailable", "response truncated");
        return;
    }
    airprint_http_send_ex(h, "200 OK", "application/json",
                          "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n", buf, p);
    free(buf);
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
        send_json_error(h, "409 Conflict", "printer or scan job active");
        return;
    }

    printer_target_config_t next;
    printer_target_get(&next);
    if (req.has_mode) {
        if (!strcmp(req.mode, "usb"))
            next.mode = PRINTER_TARGET_USB;
        else if (!strcmp(req.mode, "net"))
            next.mode = PRINTER_TARGET_NET;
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
        next.port = PRINTER_TARGET_DEFAULT_PORT;
    }
    if (req.has_driver) {
        trim_ws(req.driver);
        snprintf(next.driver_id, sizeof(next.driver_id), "%s", req.driver);
    } else if (!next.driver_id[0]) {
        snprintf(next.driver_id, sizeof(next.driver_id), "%s", PRINTER_TARGET_DEFAULT_DRIVER);
    }

    char err[96] = "";
    if (!printer_target_validate(&next, s_hooks.allow_loopback, err, sizeof(err))) {
        pthread_mutex_unlock(&s_op_lock);
        send_json_error(h, "400 Bad Request", err);
        return;
    }
    if (next.mode == PRINTER_TARGET_NET && self_ip_check(next.host, err, sizeof(err))) {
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
    s_probe_err[0] = 0;
    pthread_mutex_unlock(&s_cfg_lock);

    if (s_hooks.on_change)
        s_hooks.on_change(s_hooks.ctx);
    events_poke();

    if (next.mode == PRINTER_TARGET_NET) {
        char perr[96] = "";
        bool ok = net_printer_probe(next.host, next.port, NET_PROBE_DEFAULT_MS, perr, sizeof(perr)) == 0;
        pthread_mutex_lock(&s_cfg_lock);
        s_probe_state = ok ? PROBE_OK : PROBE_FAILED;
        snprintf(s_probe_err, sizeof(s_probe_err), "%s", perr);
        pthread_mutex_unlock(&s_cfg_lock);
        events_poke();
    }

    char resp[384];
    int rn = printer_target_status_json(NULL, resp, sizeof(resp));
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
    printer_target_config_t cur;
    printer_target_get(&cur);
    char host[64];
    snprintf(host, sizeof(host), "%s", req.has_host ? req.host : cur.host);
    trim_ws(host);
    uint16_t port = cur.port ? cur.port : PRINTER_TARGET_DEFAULT_PORT;
    if (req.has_port) {
        if (req.port < 1 || req.port > 65535) {
            send_json_error(h, "400 Bad Request", "invalid port");
            return;
        }
        port = (uint16_t)req.port;
    }
    char err[96] = "";
    bool ok = net_printer_probe(host, port, NET_PROBE_DEFAULT_MS, err, sizeof(err)) == 0;
    if (!ok && (!strcmp(err, "host required for network mode") || !strcmp(err, "invalid host") ||
                !strcmp(err, "localhost not allowed") || !strcmp(err, "disallowed ip") ||
                !strcmp(err, "disallowed address") || !strcmp(err, "cannot target bridge itself"))) {
        send_json_error(h, "400 Bad Request", err);
        return;
    }
    printer_target_config_t tested = cur;
    tested.mode = PRINTER_TARGET_NET;
    tested.port = port;
    snprintf(tested.host, sizeof(tested.host), "%s", host);
    record_probe_for(&tested, ok, err);

    char resp[256];
    size_t p = 0;
#define PUT(...) (p += (size_t)snprintf(resp + p, p < sizeof(resp) ? sizeof(resp) - p : 0, __VA_ARGS__))
#define STR(s) (p = events_json_str(resp, p, sizeof(resp), (s)))
    PUT("{\"ok\":%s,\"host\":", ok ? "true" : "false");
    STR(host);
    PUT(",\"port\":%u,\"error\":", (unsigned)port);
    STR(err);
    PUT("}");
#undef PUT
#undef STR
    airprint_http_send_ex(h, "200 OK", "application/json", "Cache-Control: no-store\r\n", resp, p);
}

bool printer_target_http(airprint_http_t *h, const char *method, const char *path)
{
    if (!strcmp(path, "/api/printer-target")) {
        if (!strcmp(method, "GET") || !strcmp(method, "HEAD"))
            handle_get_target(h);
        else if (!strcmp(method, "POST"))
            handle_post_target(h);
        else
            airprint_http_send_ex(h, "405 Method Not Allowed", "text/plain", "Allow: GET, HEAD, POST\r\n", "", 0);
        return true;
    }
    if (!strcmp(path, "/api/printer-target/test")) {
        if (!strcmp(method, "POST"))
            handle_post_test(h);
        else
            airprint_http_send_ex(h, "405 Method Not Allowed", "text/plain", "Allow: POST\r\n", "", 0);
        return true;
    }
    return false;
}
