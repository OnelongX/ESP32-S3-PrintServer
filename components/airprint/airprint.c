// AirPrint / IPP Everywhere server. One thread per HTTP connection; a single
// job prints at a time and is streamed straight from the socket to the
// printer (raster line -> Canon raster -> printer), so documents of any size
// fit in a few tens of KB.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE     // strcasestr
#endif
#include "airprint.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "events.h"
#include "icon_png.h"
#include "ipp.h"
#include "mem.h"
#ifndef AIRPRINT_NO_PDF
#include "pdf.h"
#else
enum { PDF_OK = 0, PDF_ERR_MEMORY = -1, PDF_ERR_FORMAT = -2 };
#endif
#include "printer_driver.h"
#include "raster.h"

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_pthread.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define LOGI(...) ESP_LOGI("airprint", __VA_ARGS__)
#define LOGW(...) ESP_LOGW("airprint", __VA_ARGS__)
#else
#define LOGI(fmt, ...) fprintf(stderr, "I airprint: " fmt "\n", ##__VA_ARGS__)
#define LOGW(fmt, ...) fprintf(stderr, "W airprint: " fmt "\n", ##__VA_ARGS__)
#endif

// iOS keeps several keep-alive connections open while it watches a job.
// On PSRAM-less targets (520 KB SRAM), bound concurrent 16 KB connection stacks.
#define MAX_CONNECTIONS 12
#define MAX_CONNECTIONS_NO_PSRAM 5
#ifdef ESP_PLATFORM
#define CONN_STACK_SIZE (16 * 1024)     // IPP + raster + driver + USB/Wi-Fi calls share this stack
#define LISTEN_STACK_SIZE (4 * 1024)
#else
#define CONN_STACK_SIZE (512 * 1024)    // host build runs with sanitizers
#define LISTEN_STACK_SIZE (256 * 1024)
#endif
#ifdef ESP_PLATFORM
// Connection stacks are allocated from PSRAM (esp_pthread_set_cfg in the
// listen thread); never let them fall back into fragmented internal RAM.

_Static_assert(CONN_STACK_SIZE >= 16 * 1024, "HTTP/IPP connection stack too small");
_Static_assert(LISTEN_STACK_SIZE >= 4 * 1024, "listener stack too small");
#endif
// A PDF is parsed as a whole before its first page can print, so it is spooled
// in memory and rendered on a thread of its own: the parser, FreeType and the
// JPEG decoder need far more stack than a connection thread has.
#ifdef ESP_PLATFORM
#define PDF_STACK_SIZE (64 * 1024)
#else
#define PDF_STACK_SIZE (512 * 1024)
#endif
// pdf_open looks for %PDF- in the first 1024 bytes; sniff the same window.
#define PDF_SNIFF_BYTES 1024

#define IDLE_TIMEOUT_S 15
#define MAX_JOBS 10
#define MULTIPLE_OP_TIMEOUT_S 60

#define MAX_PAPERS 8         // of a driver, in the IPP attributes

enum {
    JOB_PENDING = 3,
    JOB_HELD = 4,
    JOB_PROCESSING = 5,
    JOB_CANCELED = 7,
    JOB_ABORTED = 8,
    JOB_COMPLETED = 9,
};

typedef struct {
    int id;
    uint32_t queue;
    uint32_t system_serial;
    bool opening, closing, waiting_usb;
    bool reply_pending, reply_failed;
    size_t buffered;             // accepted PDF bytes held until job_finish
    int page_count;
    int render_dpi;              // PDF only, captured at Create-Job / Print-Job
    int state;
    char name[64];
    char user[32];
    char host[64];              // job-originating-host-name
    char format[64];
    const char *reason;         // job-state-reasons keyword
    time_t created, processing, completed;
    int32_t created_at, processing_at, completed_at;  // IPP uptime, immune to SNTP changes
    int impressions;
    int sides;                  // 0 one-sided, 1 two-sided-long-edge, 2 two-sided-short-edge
    int sheets;                  // media sheets: two pages share one in a two-sided job
    int64_t bytes;
    // Metadata only: retained with the recent job for read-only diagnosis.
    const char *diagnostic;
    int64_t body_remaining;
    atomic_uint bytes_out;
    int socket_errno;
    int raster_result;
    bool driver_end_ok;
    bool input_failed, write_failed;
    atomic_int line, height, width, dpi;  // progress of the page being printed (read without the lock)
    atomic_bool cancel;
} job_t;

// sides-supported and the job's "sides" attribute, in printer_io_t.sides order.
static const char *const SIDES[] = {"one-sided", "two-sided-long-edge", "two-sided-short-edge", NULL};

static const airprint_config_t *s_cfg;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static job_t s_jobs[MAX_JOBS];      // ring of recent jobs
static int s_next_id = 1;
static job_t *s_active;             // pending or processing job
static job_t *s_waiting;            // one extra PDF, sharing the document budget
static pthread_cond_t s_ready = PTHREAD_COND_INITIALIZER;
static atomic_bool s_print_pending;
static time_t s_start;
static int64_t s_start_us;
static int32_t printer_uptime(void);

bool airprint_jobs_pending(void)
{
    return atomic_load(&s_print_pending);
}
static int s_connections;
static atomic_bool s_web_listening, s_ipp_listening;

// ===========================================================================
// notifications (RFC 3995): ippget pull method only

#define MAX_SUBS 6
#define MAX_SUB_EVENTS 8
#define NOTIFY_USER_DATA_MAX 63

enum {
    EV_JOB_CREATED = 1u << 0,
    EV_JOB_COMPLETED = 1u << 1,
    EV_JOB_STOPPED = 1u << 2,
    EV_JOB_STATE_CHANGED = 1u << 3,
    EV_PRINTER_STATE_CHANGED = 1u << 4,
};

// Only events the device actually raises are advertised.
static const struct { uint32_t bit; const char *name; } s_events[] = {
    {EV_JOB_CREATED, "job-created"},
    {EV_JOB_COMPLETED, "job-completed"},
    {EV_JOB_STOPPED, "job-stopped"},
    {EV_JOB_STATE_CHANGED, "job-state-changed"},
    {EV_PRINTER_STATE_CHANGED, "printer-state-changed"},
};
#define N_EVENTS (sizeof(s_events) / sizeof(s_events[0]))

typedef struct {
    int seq;
    uint32_t event;
    int job_id;                 // 0 for a printer event
    int state;                  // job-state or printer-state when it was raised
    char reason[32];
    char text[48];
} notify_event_t;

typedef struct {
    bool used;
    int id;
    uint32_t queue;
    int job_id;                 // 0 = printer subscription
    char owner[32];
    char recipient[160];        // a generated printer URI is up to 159 bytes
    uint8_t user_data[NOTIFY_USER_DATA_MAX];
    int user_data_len;
    uint32_t events;
    int lease;                  // seconds, 0 = never expires
    time_t expires;             // 0 = no expiry
    int next_seq;               // next notify-sequence-number, starts at 1
    int nev;
    notify_event_t ev[MAX_SUB_EVENTS];
} sub_t;

static sub_t s_subs[MAX_SUBS];
static int s_next_sub_id = 1;
static struct { bool seen; uint32_t queue; int state; char reason[32]; } s_pstate[4];

static uint32_t event_bit(const char *name)
{
    for (size_t i = 0; i < N_EVENTS; i++)
        if (!strcmp(s_events[i].name, name))
            return s_events[i].bit;
    return 0;
}

static const char *event_name(uint32_t bit)
{
    for (size_t i = 0; i < N_EVENTS; i++)
        if (s_events[i].bit == bit)
            return s_events[i].name;
    return "unknown";
}

// s_lock held
static void subs_expire(void)
{
    time_t now = printer_uptime();
    for (int i = 0; i < MAX_SUBS; i++)
        if (s_subs[i].used && s_subs[i].expires && now >= s_subs[i].expires)
            s_subs[i].used = false;
}

// s_lock held
static sub_t *sub_find(int id)
{
    for (int i = 0; i < MAX_SUBS; i++)
        if (s_subs[i].used && s_subs[i].id == id)
            return &s_subs[i];
    return NULL;
}

// s_lock held; the oldest event is dropped once the ring is full
static void notify_emit(uint32_t event, uint32_t queue, int job_id, int state,
                        const char *reason, const char *text)
{
    for (int i = 0; i < MAX_SUBS; i++) {
        sub_t *s = &s_subs[i];
        if (!s->used || s->queue != queue || !(s->events & event))
            continue;
        if (s->job_id && s->job_id != job_id)
            continue;
        if (s->nev == MAX_SUB_EVENTS) {
            memmove(s->ev, s->ev + 1, sizeof(s->ev) - sizeof(s->ev[0]));
            s->nev--;
        }
        notify_event_t *e = &s->ev[s->nev++];
        e->seq = s->next_seq++;
        e->event = event;
        e->job_id = job_id;
        e->state = state;
        snprintf(e->reason, sizeof(e->reason), "%s", reason ? reason : "none");
        snprintf(e->text, sizeof(e->text), "%s", text ? text : "");
    }
}

// printer-state as reported to clients, per queue
static int printer_state_for(const airprint_status_t *st, uint32_t queue)
{
    if (!st->connected)
        return 5;
    return st->busy || (s_active && s_active->queue == queue && s_active->state == JOB_PROCESSING) ? 4 : 3;
}

static const char *printer_reason_for(const airprint_status_t *st)
{
    if (!st->connected)
        return "offline-report";
    return st->nreasons > 0 ? st->reasons[0] : "none";
}

// s_lock held; raises printer-state-changed once the observed state moved
static void notify_printer_state(const airprint_status_t *st, uint32_t queue)
{
    int state = printer_state_for(st, queue);
    const char *reason = printer_reason_for(st);
    int slot = -1, free_slot = -1;
    for (int i = 0; i < (int)(sizeof(s_pstate) / sizeof(s_pstate[0])); i++) {
        if (s_pstate[i].seen && s_pstate[i].queue == queue) { slot = i; break; }
        if (!s_pstate[i].seen && free_slot < 0) free_slot = i;
    }
    if (slot < 0) {
        if (free_slot < 0)
            return;
        s_pstate[free_slot].seen = true;
        s_pstate[free_slot].queue = queue;
        s_pstate[free_slot].state = state;
        snprintf(s_pstate[free_slot].reason, sizeof(s_pstate[free_slot].reason), "%s", reason);
        return;     // the first observation is not a change
    }
    if (s_pstate[slot].state == state && !strcmp(s_pstate[slot].reason, reason))
        return;
    s_pstate[slot].state = state;
    snprintf(s_pstate[slot].reason, sizeof(s_pstate[slot].reason), "%s", reason);
    notify_emit(EV_PRINTER_STATE_CHANGED, queue, 0, state, reason, "printer state changed");
}

// ===========================================================================
// HTTP connection

struct airprint_http {
    int fd;
    uint8_t buf[2048];
    size_t pos, len;
    // request
    char method[8];
    char path[128];
    char host[96];
    char origin[112];
    char if_none_match[48];
    char auth_token[64], cups_ticket[33];
    char admin_session[65];
    struct sockaddr_storage peer;
    socklen_t peer_len;
    char content_type[48];
    bool length_valid, transfer_encoding;
    bool sec_cross_site;
    bool keep_alive;
    bool web_listener;
    bool http10;                // HTTP/1.0 client: no chunked responses
    bool chunked_out;           // streaming response uses chunked encoding
    // body
    bool chunked;
    int64_t remaining;          // Content-Length mode: bytes left; chunked: bytes left in chunk
    bool body_eof;
    bool body_broken;           // confirmed terminal error before backend open
    bool body_too_large;        // the document does not fit: answer 413, read no more
    bool in_chunks;             // a chunk was read: CRLF precedes the next size line
    bool detached;              // the socket was handed over (airprint_http_detach)
};
typedef struct airprint_http conn_t;

static int conn_fill(conn_t *c)
{
    if (c->pos < c->len)
        return 0;
    ssize_t n = recv(c->fd, c->buf, sizeof(c->buf), 0);
    if (n <= 0) {
        if (n == 0) errno = 0; // clean TCP EOF while a declared body remains
        return -1;
    }
    c->pos = 0;
    c->len = (size_t)n;
    return 0;
}

static int read_line(conn_t *c, char *out, size_t out_len)
{
    size_t n = 0;
    bool overflow = false;
    for (;;) {
        if (conn_fill(c))
            return -1;
        char ch = (char)c->buf[c->pos++];
        if (ch == '\n')
            break;
        if (ch != '\r') {
            if (n < out_len - 1) out[n++] = ch;
            else overflow = true;
            if (!ch) overflow = true;
        }
    }
    out[n] = 0;
    return overflow ? -2 : (int)n;
}

// Sends in pieces through a stack buffer: the source may be in PSRAM, and
// one huge send() call has been seen to fail on lwIP.
static int send_all(int fd, const void *data, size_t len)
{
    const uint8_t *p = data;
    uint8_t chunk[512];  // bound stack use during nested IPP responses
    while (len) {
        size_t piece = len < sizeof(chunk) ? len : sizeof(chunk);
        memcpy(chunk, p, piece);
        size_t off = 0;
        while (off < piece) {
            ssize_t n = send(fd, chunk + off, piece - off, 0);
            if (n <= 0) {
                LOGW("send failed after %u bytes (errno %d)", (unsigned)(p - (const uint8_t *)data + off), errno);
                return -1;
            }
            off += (size_t)n;
        }
        p += piece;
        len -= piece;
    }
    return 0;
}

// True when the final transfer coding of a Transfer-Encoding value is
// "chunked"; any other coding leaves the body length undeterminable.
static bool te_ends_chunked(const char *v)
{
    size_t n = strlen(v);
    while (n && (v[n - 1] == ' ' || v[n - 1] == '\t'))
        n--;
    if (n < 7 || strncasecmp(v + n - 7, "chunked", 7))
        return false;
    return n == 7 || v[n - 8] == ' ' || v[n - 8] == '\t' || v[n - 8] == ',';
}

// Reads up to n body bytes; 0 at end of body, < 0 on error.
static int body_read(conn_t *c, uint8_t *out, size_t n)
{
    if (c->body_eof)
        return 0;
    if (c->chunked && c->remaining == 0) {
        char line[256];   // room for a chunk extension
        if (c->in_chunks && read_line(c, line, sizeof(line)) < 0)   // CRLF after chunk data
            return -1;
        if (read_line(c, line, sizeof(line)) < 0)
            return -1;
        // chunk-size [ chunk-ext ]: a malformed size line is a broken body, not
        // the terminating chunk.
        char *end;
        errno = 0;
        long long size = strtoll(line, &end, 16);
        while (*end == ' ' || *end == '\t')
            end++;
        if (end == line || errno || size < 0 || (*end && *end != ';'))
            return -1;
        c->in_chunks = true;
        if (size == 0) {
            while (read_line(c, line, sizeof(line)) > 0)   // trailers until empty line
                ;
            c->body_eof = true;
            return 0;
        }
        c->remaining = size;
    }
    if (c->remaining <= 0) {
        c->body_eof = true;
        return 0;
    }
    if (conn_fill(c))
        return -1;
    size_t take = c->len - c->pos;
    if (take > n)
        take = n;
    if ((int64_t)take > c->remaining)
        take = (size_t)c->remaining;
    memcpy(out, c->buf + c->pos, take);
    c->pos += take;
    c->remaining -= (int64_t)take;
    if (!c->chunked && c->remaining == 0)
        c->body_eof = true;
    return (int)take;
}

// exact read for the IPP parser
static int body_read_exact(void *ctx, uint8_t *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        int k = body_read(ctx, buf + got, n - got);
        if (k <= 0)
            return -1;
        got += (size_t)k;
    }
    return (int)n;
}

static int64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static int32_t printer_uptime(void)
{
    return (int32_t)((now_us() - s_start_us) / 1000000) + 1;
}

typedef struct {
    conn_t *c;
    job_t *job;
    int64_t wait_us;            // time spent waiting for document data
    int socket_errno;           // 0 for premature EOF; errno for socket failure
    bool input_failed;
    uint8_t *head;              // body bytes read ahead, replayed before the rest
    size_t head_len, head_pos, head_cap;
} doc_reader_t;

static int doc_body_read(doc_reader_t *d, uint8_t *buf, size_t n)
{
    int64_t t0 = now_us();
    int k = body_read(d->c, buf, n);
    if (k < 0) {
        d->socket_errno = errno;
        d->input_failed = true;
    }
    d->wait_us += now_us() - t0;
    if (k > 0) {
        pthread_mutex_lock(&s_lock);
        d->job->bytes += k;
        pthread_mutex_unlock(&s_lock);
    }
    return k;
}

// The document stream: what was read ahead first, then the socket.
static int doc_read(void *ctx, uint8_t *buf, size_t n)
{
    doc_reader_t *d = ctx;
    if (d->head_pos < d->head_len) {
        size_t take = d->head_len - d->head_pos;
        if (take > n)
            take = n;
        memcpy(buf, d->head + d->head_pos, take);
        d->head_pos += take;
        return (int)take;
    }
    return doc_body_read(d, buf, n);
}

// Reads the first bytes of the body ahead, to tell a PDF from a raster stream
// when the client only said application/octet-stream. Never fails: a short body
// simply leaves a short head.
static void doc_peek(doc_reader_t *d, size_t want)
{
    if (want > d->head_cap) {
        uint8_t *nb = realloc(d->head, want);
        if (!nb) {
            d->head_pos = 0;
            return;
        }
        d->head = nb;
        d->head_cap = want;
    }
    while (d->head_len < want) {
        int k = doc_body_read(d, d->head + d->head_len, want - d->head_len);
        if (k <= 0)
            break;
        d->head_len += (size_t)k;
    }
    d->head_pos = 0;
}

static void doc_reader_free(doc_reader_t *d)
{
    free(d->head);
    d->head = NULL;
    d->head_len = d->head_pos = d->head_cap = 0;
}

#ifndef AIRPRINT_NO_PDF
static bool head_is_raster(const doc_reader_t *d)
{
    if (!d->head)
        return false;
    if (d->head_len >= 4 && !memcmp(d->head, "RaS2", 4))
        return true;
    if (d->head_len >= 8 && !memcmp(d->head, "UNIRAST\0", 8))
        return true;
    return false;
}

// %PDF- anywhere in the sniffed window, like pdf_open itself.
static bool head_is_pdf(const doc_reader_t *d)
{
    if (!d->head)
        return false;
    for (size_t i = 0; i + 5 <= d->head_len; i++)
        if (!memcmp(d->head + i, "%PDF-", 5))
            return true;
    return false;
}
#endif

// Discards the rest of the request body. Clients only read the response once
// they have sent the whole body; closing with unread data would reset the
// connection and lose the response (libcups then retries the whole job).
static void drain_body(conn_t *c)
{
    if (c->body_broken) {
        c->keep_alive = false;
        return;
    }
    uint8_t tmp[512];
    while (body_read(c, tmp, sizeof(tmp)) > 0)
        ;
    if (!c->body_eof)
        c->keep_alive = false;
}

static bool send_http_ex(conn_t *c, const char *status, const char *type, const char *extra_headers,
                         const void *body, size_t len)
{
    char hdr[512];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n%sConnection: %s\r\n\r\n", status,
                     type, (unsigned)len, extra_headers ? extra_headers : "", c->keep_alive ? "keep-alive" : "close");
    if (n >= (int)sizeof(hdr)) {
        c->keep_alive = false;
        return false;
    }
    return send_all(c->fd, hdr, n) == 0 &&
           (!len || !strcmp(c->method, "HEAD") || send_all(c->fd, body, len) == 0);
}

static bool send_http(conn_t *c, const char *status, const char *type, const void *body, size_t len)
{
    return send_http_ex(c, status, type, NULL, body, len);
}

void airprint_http_send(airprint_http_t *c, const char *status, const char *type, const void *body, size_t len)
{
    send_http(c, status, type, body, len);
}

void airprint_http_send_ex(airprint_http_t *c, const char *status, const char *type, const char *extra_headers,
                           const void *body, size_t len)
{
    send_http_ex(c, status, type, extra_headers, body, len);
}

int airprint_http_read_body(airprint_http_t *c, void *buf, size_t max)
{
    size_t got = 0;
    while (got < max) {
        int k = body_read(c, (uint8_t *)buf + got, max - got);
        if (k < 0)
            return -1;
        if (k == 0)
            break;
        got += (size_t)k;
    }
    return (int)got;
}

int64_t airprint_http_body_length(airprint_http_t *c)
{
    return c->length_valid && !c->transfer_encoding ? c->remaining : -1;
}

int airprint_http_read_some(airprint_http_t *c, void *buf, size_t max)
{
    return body_read(c, buf, max);
}

const char *airprint_http_content_type(airprint_http_t *c)
{
    return c->content_type;
}

void airprint_http_close_after_response(airprint_http_t *c)
{
    c->keep_alive = false;
    c->body_eof = true;           // do not drain a rejected upload
}

bool airprint_http_peer_sockaddr(airprint_http_t *h, struct sockaddr_storage *out)
{
    if (!h || !out) return false;
    *out = h->peer;
    return h->peer_len != 0;
}

bool airprint_http_local_sockaddr(airprint_http_t *h, struct sockaddr_storage *out)
{
    socklen_t len = sizeof(*out);
    return getsockname(h->fd, (struct sockaddr *)out, &len) == 0;
}

bool airprint_ipp_listening(void)
{
    return atomic_load(&s_ipp_listening);
}

bool airprint_web_listening(void)
{
    return atomic_load(&s_web_listening);
}

const char *airprint_http_host(airprint_http_t *c)
{
    return c->host;
}

const char *airprint_http_if_none_match(airprint_http_t *c)
{
    return c->if_none_match;
}

const char *airprint_http_cups_ticket(airprint_http_t *c)
{
    return c->cups_ticket;
}

const char *airprint_http_auth_token(airprint_http_t *c)
{
    return c->auth_token;
}

const char *airprint_http_admin_session(airprint_http_t *c)
{
    return c->admin_session;
}

static bool authority_matches_host(const char *auth, const char *host)
{
    if (!auth || !*auth || !host || !*host)
        return false;
    if (!strcasecmp(auth, host))
        return true;
    size_t al = strlen(auth), hl = strlen(host);
    if (al > 3 && !memcmp(auth + al - 3, ":80", 3) && al - 3 == hl && !strncasecmp(auth, host, hl))
        return true;
    if (hl > 3 && !memcmp(host + hl - 3, ":80", 3) && hl - 3 == al && !strncasecmp(auth, host, al))
        return true;
    return false;
}

bool airprint_http_cross_site(airprint_http_t *c)
{
    if (!c)
        return false;
    if (c->sec_cross_site)
        return true;
    if (c->origin[0]) {
        const char *auth = NULL;
        if (!strncasecmp(c->origin, "http://", 7))
            auth = c->origin + 7;
        else if (!strncasecmp(c->origin, "https://", 8))
            auth = c->origin + 8;
        else
            return true;
        if (!authority_matches_host(auth, c->host))
            return true;
    }
    return false;
}

bool airprint_token_matches(const char *expected, const char *actual)
{
    if (!expected || !expected[0])
        return true;
    if (!actual || !actual[0])
        return false;
    size_t el = strlen(expected), al = strlen(actual);
    size_t max = el > al ? el : al;
    unsigned diff = (unsigned)(el ^ al);
    for (size_t i = 0; i < max; i++) {
        unsigned a = i < el ? (unsigned char)expected[i] : 0;
        unsigned b = i < al ? (unsigned char)actual[i] : 0;
        diff |= a ^ b;
    }
    return diff == 0;
}

int airprint_http_stream_begin(airprint_http_t *c, const char *type, const char *extra_headers)
{
    // a client that stops reading must not block the sender forever
    struct timeval tv = {.tv_sec = 30};
    setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    c->chunked_out = !c->http10;
    if (!c->chunked_out)
        c->keep_alive = false;      // the end of the body is the end of the connection
    char hdr[512];
    int n = snprintf(hdr, sizeof(hdr), "HTTP/1.1 200 OK\r\nContent-Type: %s\r\n%s%sConnection: %s\r\n\r\n", type,
                     c->chunked_out ? "Transfer-Encoding: chunked\r\n" : "", extra_headers ? extra_headers : "",
                     c->keep_alive ? "keep-alive" : "close");
    if (n >= (int)sizeof(hdr) || send_all(c->fd, hdr, (size_t)n) < 0) {
        c->keep_alive = false;
        return -1;
    }
    return 0;
}

int airprint_http_stream_write(airprint_http_t *c, const void *data, size_t len)
{
    if (!len)
        return 0;
    if (c->chunked_out) {
        char size[16];
        int n = snprintf(size, sizeof(size), "%x\r\n", (unsigned)len);
        if (send_all(c->fd, size, (size_t)n) < 0 || send_all(c->fd, data, len) < 0 || send_all(c->fd, "\r\n", 2) < 0) {
            c->keep_alive = false;
            return -1;
        }
        return 0;
    }
    if (send_all(c->fd, data, len) < 0) {
        c->keep_alive = false;
        return -1;
    }
    return 0;
}

int airprint_http_detach(airprint_http_t *c)
{
    c->detached = true;
    c->keep_alive = false;
    return c->fd;
}

void airprint_http_stream_abort(airprint_http_t *c)
{
    c->keep_alive = false;
}

int airprint_http_stream_end(airprint_http_t *c)
{
    struct timeval tv = {0};
    setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (c->chunked_out && send_all(c->fd, "0\r\n\r\n", 5) < 0) {
        c->keep_alive = false;
        return -1;
    }
    return 0;
}

// ===========================================================================
// printer attributes

typedef struct {
    const ipp_request_t *req;
    int idx;                    // requested-attributes index, -1 = all
    bool all;
} filter_t;

static void filter_init(filter_t *f, const ipp_request_t *req)
{
    f->req = req;
    f->idx = ipp_find_index(req, IPP_TAG_OPERATION, "requested-attributes");
    f->all = f->idx < 0;
    for (int i = f->idx; i >= 0 && i < req->nattrs && (i == f->idx || req->attrs[i].name_len == 0); i++) {
        const ipp_attr_t *a = &req->attrs[i];
        bool job_query = req->op == IPP_OP_GET_JOB_ATTRIBUTES || req->op == IPP_OP_GET_JOBS;
        if (ipp_attr_is(a, "all") || ipp_attr_is(a, "printer-description") || ipp_attr_is(a, "job-template") ||
            (job_query && ipp_attr_is(a, "job-description")))
            f->all = true;
    }
}

static bool want(const filter_t *f, const char *name)
{
    bool explicit_only = strcmp(name, "media-col-database") == 0;
    if (f->all && !explicit_only)
        return true;
    for (int i = f->idx; i >= 0 && i < f->req->nattrs && (i == f->idx || f->req->attrs[i].name_len == 0); i++)
        if (ipp_attr_is(&f->req->attrs[i], name))
            return true;
    return false;
}

static void sanitize_uri_host(const char *in, char *out, size_t n)
{
    if (!in || !in[0]) {
        snprintf(out, n, "localhost");
        return;
    }
    // Strip IPv6 zone IDs (%wlan0 / %25wlan0) inside bracketed literals so
    // clients calling httpSeparateURI() accept printer-uri-supported.
    if (in[0] == '[') {
        const char *close = strchr(in, ']');
        const char *pct = close ? memchr(in, '%', (size_t)(close - in)) : NULL;
        if (pct && close) {
            size_t head = (size_t)(pct - in);
            size_t tail = strlen(close);
            if (head + tail + 1 <= n) {
                memcpy(out, in, head);
                memcpy(out + head, close, tail + 1);
                return;
            }
        }
    }
    snprintf(out, n, "%s", in);
}

static void uri_for(const conn_t *c, char *out, size_t n, const char *scheme, const char *path)
{
    char host[sizeof(c->host)];
    sanitize_uri_host(c->host, host, sizeof(host));
    snprintf(out, n, "%s://%s%s", scheme, host, path);
}

static void media_size(ipp_out_t *o, const char *member, int x, int y)
{
    if (member)
        ipp_out_member(o, member);
    ipp_out_coll_begin(o, NULL);
    ipp_out_member(o, "x-dimension");
    ipp_out_int(o, IPP_TAG_INTEGER, NULL, x);
    ipp_out_member(o, "y-dimension");
    ipp_out_int(o, IPP_TAG_INTEGER, NULL, y);
    ipp_out_coll_end(o);
}

// one media-col value: name == NULL adds another value to the attribute
static void media_col(ipp_out_t *o, const printer_driver_t *d, const char *name, const char *key, int x, int y)
{
    ipp_out_coll_begin(o, name);
    ipp_out_member(o, "media-key");
    ipp_out_str(o, IPP_TAG_KEYWORD, NULL, key);
    media_size(o, "media-size", x, y);
    ipp_out_member(o, "media-size-name");
    ipp_out_str(o, IPP_TAG_KEYWORD, NULL, key);
    ipp_out_member(o, "media-left-margin");
    ipp_out_int(o, IPP_TAG_INTEGER, NULL, d->margin_left);
    ipp_out_member(o, "media-right-margin");
    ipp_out_int(o, IPP_TAG_INTEGER, NULL, d->margin_right);
    ipp_out_member(o, "media-top-margin");
    ipp_out_int(o, IPP_TAG_INTEGER, NULL, d->margin_top);
    ipp_out_member(o, "media-bottom-margin");
    ipp_out_int(o, IPP_TAG_INTEGER, NULL, d->margin_bottom);
    ipp_out_member(o, "media-source");
    ipp_out_str(o, IPP_TAG_KEYWORD, NULL, "auto");
    ipp_out_member(o, "media-type");
    ipp_out_str(o, IPP_TAG_KEYWORD, NULL, "stationery");
    ipp_out_coll_end(o);
}

// media-col-database / -ready: one value per paper of the driver
static void media_cols(ipp_out_t *o, const printer_driver_t *d, const char *name)
{
    for (int i = 0; i < d->npapers; i++)
        media_col(o, d, i ? NULL : name, d->papers[i].pwg, d->papers[i].width, d->papers[i].height);
}

// the papers' names, NULL-terminated
static const char **media_names(const printer_driver_t *d, const char *names[MAX_PAPERS + 1])
{
    int n = 0;
    for (; n < d->npapers && n < MAX_PAPERS; n++)
        names[n] = d->papers[n].pwg;
    names[n] = NULL;
    return names;
}

static void resolutions(ipp_out_t *o, const printer_driver_t *d, const char *name)
{
    for (int i = 0; i < d->nresolutions; i++)
        ipp_out_res(o, i ? NULL : name, d->resolutions[i], d->resolutions[i]);
}

static void get_status_for(const airprint_config_t *cfg, airprint_status_t *st)
{
    memset(st, 0, sizeof(*st));
    if (cfg->get_status)
        cfg->get_status(cfg->ctx, st);
    else
        st->connected = true;
}

// printer-state from the job table and the printer
static int printer_state(const airprint_status_t *st)
{
    if (!st->connected)
        return 5;   // stopped
    return (s_active && s_active->state == JOB_PROCESSING) || st->busy ? 4 : 3;
}

#define QUEUE_PREFIX "/ipp/queues/"

static void queue_path(char *out, size_t n, uint32_t queue, int job_id)
{
    int len = queue ? snprintf(out, n, QUEUE_PREFIX "%lu", (unsigned long)queue)
                    : snprintf(out, n, "/ipp/print");
    if (job_id && len >= 0 && (size_t)len < n)
        snprintf(out + len, n - (size_t)len, "/%d", job_id);
}

static bool path_number(const char **p, uint32_t limit, uint32_t *out)
{
    const char *s = *p;
    uint32_t x = 0;
    if (*s < '1' || *s > '9') return false;
    while (*s >= '0' && *s <= '9') {
        unsigned digit = *s++ - '0';
        if (x > (limit - digit) / 10) return false;
        x = x * 10 + digit;
    }
    *p = s;
    *out = x;
    return true;
}

static bool parse_queue_path(const char *path, uint32_t *queue, uint32_t *job)
{
    *queue = *job = 0;
    if (!strcmp(path, "/") || !strcmp(path, "/ipp") || !strcmp(path, "/ipp/") ||
        !strcmp(path, "/ipp/print/") || !strcmp(path, "/ipp/printer/"))
        return true;
    if (!strncmp(path, QUEUE_PREFIX, sizeof(QUEUE_PREFIX) - 1)) {
        path += sizeof(QUEUE_PREFIX) - 1;
        if (!path_number(&path, UINT32_MAX, queue)) return false;
    } else if (!strncmp(path, "/ipp/printer", 12) && (!path[12] || path[12] == '/')) {
        path += 12;
    } else if (!strncmp(path, "/ipp/print", 10) && (!path[10] || path[10] == '/')) {
        path += 10;
    } else return false;
    return !*path || (*path++ == '/' && path_number(&path, INT32_MAX, job) && !*path);
}

// Explicit queues require the same destination in the request and its URI.
// Keep the legacy default URI handling for existing AirPrint/CUPS clients.
static bool uri_names_explicit_queue(const ipp_attr_t *attr)
{
    if (!attr) return false;
    char uri[256];
    ipp_attr_str(attr, uri, sizeof(uri));
    const char *sep = strstr(uri, "://");
    const char *path = sep ? strchr(sep + 3, '/') : uri;
    return path && !strncmp(path, QUEUE_PREFIX, sizeof(QUEUE_PREFIX) - 1);
}

static bool explicit_uri_matches(const ipp_attr_t *attr, uint32_t queue, uint32_t *job)
{
    char uri[256];
    if (attr->tag != IPP_TAG_URI || attr->value_len >= sizeof(uri)) return false;
    ipp_attr_str(attr, uri, sizeof(uri));
    if (strlen(uri) != attr->value_len) return false;
    const char *host = !strncmp(uri, "ipp://", 6) ? uri + 6 :
                       !strncmp(uri, "ipps://", 7) ? uri + 7 :
                       !strncmp(uri, "http://", 7) ? uri + 7 : NULL;
    const char *path = host ? strchr(host, '/') : NULL;
    uint32_t uri_queue;
    return path && path != host && parse_queue_path(path, &uri_queue, job) && uri_queue == queue;
}

static bool pdf_enabled(const airprint_config_t *cfg);

static const printer_paper_t s_system_papers[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
};

static const printer_driver_t *effective_driver(const airprint_config_t *cfg, uint32_t queue,
                                                printer_driver_t *scratch)
{
    const printer_driver_t *drv = cfg ? cfg->driver : NULL;
    if (!drv || queue || !cfg->system_active || !cfg->system_active())
        return drv;
    *scratch = *drv;
    scratch->papers = s_system_papers;
    scratch->npapers = 1;
    scratch->resolutions[0] = 300;
    scratch->resolutions[1] = 600;
    scratch->nresolutions = 2;
    scratch->duplex = DUPLEX_NONE;
    scratch->margin_left = 0;
    scratch->margin_right = 0;
    scratch->margin_top = 0;
    scratch->margin_bottom = 0;
    if (cfg->make_model && drv->make_model && strcmp(cfg->make_model, drv->make_model) != 0)
        scratch->color = true;
    return scratch;
}

static void add_printer_attrs(ipp_out_t *o, const conn_t *c, const filter_t *f,
                              const airprint_config_t *cfg, uint32_t queue)
{
    printer_driver_t sys_drv;
    const printer_driver_t *drv = effective_driver(cfg, queue, &sys_drv);
    const bool system = !queue && cfg->system_active && cfg->system_active();
    const char *printer_id = system ? NULL : cfg->printer_id;
    const char *papers[MAX_PAPERS + 1];
    airprint_status_t st;
    get_status_for(cfg, &st);
    notify_printer_state(&st, queue);
    time_t now = time(NULL);
    char uri[160], path[48];
    queue_path(path, sizeof(path), queue, 0);

#define W(name) want(f, name)
    if (W("charset-configured"))
        ipp_out_str(o, IPP_TAG_CHARSET, "charset-configured", "utf-8");
    if (W("charset-supported"))
        ipp_out_strs(o, IPP_TAG_CHARSET, "charset-supported", (const char *[]){"us-ascii", "utf-8", NULL});
    if (W("color-supported"))
        ipp_out_bool(o, "color-supported", drv->color);
    if (W("compression-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "compression-supported", "none");
    if (W("copies-default"))
        ipp_out_int(o, IPP_TAG_INTEGER, "copies-default", 1);
    if (W("copies-supported"))
        ipp_out_range(o, "copies-supported", 1, 1);
    if (W("document-format-default"))
        // Keep application/pdf unadvertised so Android / HyperOS / Mopria
        // rasterize on the phone (avoiding multi-MB PDFs and missing CJK
        // fonts), while still accepting and auto-sniffing %PDF- payloads.
        ipp_out_str(o, IPP_TAG_MIMETYPE, "document-format-default", "image/pwg-raster");
    if (W("document-format-supported"))
        ipp_out_strs(o, IPP_TAG_MIMETYPE, "document-format-supported",
                     (const char *[]){"application/octet-stream", "image/pwg-raster", "image/urf", NULL});
    if (W("finishings-default"))
        ipp_out_int(o, IPP_TAG_ENUM, "finishings-default", 3);
    if (W("finishings-supported"))
        ipp_out_int(o, IPP_TAG_ENUM, "finishings-supported", 3);
    if (W("generated-natural-language-supported"))
        ipp_out_str(o, IPP_TAG_LANGUAGE, "generated-natural-language-supported", "en");
    if (W("identify-actions-default"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "identify-actions-default", "flash");
    if (W("identify-actions-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "identify-actions-supported", "flash");
    if (W("ipp-features-supported"))
        ipp_out_strs(o, IPP_TAG_KEYWORD, "ipp-features-supported",
                     (const char *[]){"airprint-1.4", "ipp-everywhere", NULL});
    if (W("ipp-versions-supported"))
        ipp_out_strs(o, IPP_TAG_KEYWORD, "ipp-versions-supported",
                     (const char *[]){"1.0", "1.1", "2.0", "2.1", NULL});
    if (W("job-creation-attributes-supported"))
        // Only job-name is stored and echoed back. Job template attributes are
        // not applied to the raster pipeline, so they stay unadvertised; a
        // request that carries them anyway is validated against the advertised
        // values and rejected when it asks for anything else
        // (check_job_template).
        ipp_out_strs(o, IPP_TAG_KEYWORD, "job-creation-attributes-supported",
                     (const char *[]){"job-name", NULL});
    if (W("job-ids-supported"))
        ipp_out_bool(o, "job-ids-supported", true);
    if (W("media-bottom-margin-supported"))
        ipp_out_int(o, IPP_TAG_INTEGER, "media-bottom-margin-supported", drv->margin_bottom);
    if (W("media-left-margin-supported"))
        ipp_out_int(o, IPP_TAG_INTEGER, "media-left-margin-supported", drv->margin_left);
    if (W("media-right-margin-supported"))
        ipp_out_int(o, IPP_TAG_INTEGER, "media-right-margin-supported", drv->margin_right);
    if (W("media-top-margin-supported"))
        ipp_out_int(o, IPP_TAG_INTEGER, "media-top-margin-supported", drv->margin_top);
    if (W("media-col-database"))
        media_cols(o, drv, "media-col-database");
    if (W("media-col-default"))
        media_col(o, drv, "media-col-default", drv->papers[0].pwg, drv->papers[0].width, drv->papers[0].height);
    if (W("media-col-ready"))
        media_cols(o, drv, "media-col-ready");
    if (W("media-col-supported"))
        ipp_out_strs(o, IPP_TAG_KEYWORD, "media-col-supported",
                     (const char *[]){"media-bottom-margin", "media-left-margin", "media-right-margin", "media-size",
                                      "media-size-name", "media-source", "media-top-margin", "media-type", NULL});
    if (W("media-default"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "media-default", drv->papers[0].pwg);
    if (W("media-ready"))
        ipp_out_strs(o, IPP_TAG_KEYWORD, "media-ready", media_names(drv, papers));
    if (W("media-size-supported")) {
        for (int i = 0; i < drv->npapers; i++) {
            ipp_out_coll_begin(o, i ? NULL : "media-size-supported");
            ipp_out_member(o, "x-dimension");
            ipp_out_int(o, IPP_TAG_INTEGER, NULL, drv->papers[i].width);
            ipp_out_member(o, "y-dimension");
            ipp_out_int(o, IPP_TAG_INTEGER, NULL, drv->papers[i].height);
            ipp_out_coll_end(o);
        }
    }
    if (W("media-source-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "media-source-supported", "auto");
    if (W("media-supported"))
        ipp_out_strs(o, IPP_TAG_KEYWORD, "media-supported", media_names(drv, papers));
    if (W("media-type-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "media-type-supported", "stationery");
    if (W("multiple-document-handling-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "multiple-document-handling-supported",
                    "separate-documents-uncollated-copies");
    if (W("multiple-document-jobs-supported"))
        ipp_out_bool(o, "multiple-document-jobs-supported", false);
    if (W("multiple-operation-time-out"))
        ipp_out_int(o, IPP_TAG_INTEGER, "multiple-operation-time-out", MULTIPLE_OP_TIMEOUT_S);
    if (W("multiple-operation-time-out-action"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "multiple-operation-time-out-action", "abort-job");
    if (W("natural-language-configured"))
        ipp_out_str(o, IPP_TAG_LANGUAGE, "natural-language-configured", "en");
    if (W("operations-supported")) {
        static const int ops[] = {IPP_OP_PRINT_JOB, IPP_OP_VALIDATE_JOB, IPP_OP_CREATE_JOB, IPP_OP_SEND_DOCUMENT,
                                  IPP_OP_CANCEL_JOB, IPP_OP_GET_JOB_ATTRIBUTES, IPP_OP_GET_JOBS,
                                  IPP_OP_GET_PRINTER_ATTRIBUTES, IPP_OP_CANCEL_MY_JOBS, IPP_OP_CLOSE_JOB,
                                  IPP_OP_IDENTIFY_PRINTER,
                                  IPP_OP_CREATE_PRINTER_SUBSCRIPTIONS, IPP_OP_CREATE_JOB_SUBSCRIPTIONS,
                                  IPP_OP_GET_SUBSCRIPTION_ATTRIBUTES, IPP_OP_GET_SUBSCRIPTIONS,
                                  IPP_OP_RENEW_SUBSCRIPTION, IPP_OP_CANCEL_SUBSCRIPTION,
                                  IPP_OP_GET_NOTIFICATIONS};
        for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
            ipp_out_int(o, IPP_TAG_ENUM, i == 0 ? "operations-supported" : NULL, ops[i]);
    }
    if (W("orientation-requested-default"))
        ipp_out_int(o, IPP_TAG_ENUM, "orientation-requested-default", 3);
    if (W("orientation-requested-supported"))
        ipp_out_int(o, IPP_TAG_ENUM, "orientation-requested-supported", 3);
    if (W("output-bin-default"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "output-bin-default", "face-up");
    if (W("output-bin-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "output-bin-supported", "face-up");
    if (W("page-ranges-supported"))
        ipp_out_bool(o, "page-ranges-supported", false);
    if (W("pages-per-minute"))
        ipp_out_int(o, IPP_TAG_INTEGER, "pages-per-minute", 8);
    if (drv->color && W("pages-per-minute-color"))
        ipp_out_int(o, IPP_TAG_INTEGER, "pages-per-minute-color", 4);
    if (W("pdl-override-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "pdl-override-supported", "attempted");
    if (W("preferred-attributes-supported"))
        ipp_out_bool(o, "preferred-attributes-supported", false);
    if (W("print-color-mode-default"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "print-color-mode-default", drv->color ? "color" : "monochrome");
    if (W("print-color-mode-supported")) {
        if (drv->color)
            ipp_out_strs(o, IPP_TAG_KEYWORD, "print-color-mode-supported",
                         (const char *[]){"auto", "color", "monochrome", NULL});
        else
            ipp_out_str(o, IPP_TAG_KEYWORD, "print-color-mode-supported", "monochrome");
    }
    if (W("print-content-optimize-default"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "print-content-optimize-default", "auto");
    if (W("print-content-optimize-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "print-content-optimize-supported", "auto");
    if (W("print-quality-default"))
        ipp_out_int(o, IPP_TAG_ENUM, "print-quality-default", 4);
    if (W("print-quality-supported")) {
        ipp_out_int(o, IPP_TAG_ENUM, "print-quality-supported", 3);
        ipp_out_int(o, IPP_TAG_ENUM, NULL, 4);
        ipp_out_int(o, IPP_TAG_ENUM, NULL, 5);
    }
    if (W("print-rendering-intent-default"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "print-rendering-intent-default", "auto");
    if (W("print-rendering-intent-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "print-rendering-intent-supported", "auto");
    if (W("printer-config-change-date-time"))
        ipp_out_date(o, "printer-config-change-date-time", s_start);
    if (W("printer-config-change-time"))
        ipp_out_int(o, IPP_TAG_INTEGER, "printer-config-change-time", 0);
    if (W("printer-current-time"))
        ipp_out_date(o, "printer-current-time", now);
    if (W("printer-device-id"))
        ipp_out_str(o, IPP_TAG_TEXT, "printer-device-id", cfg->device_id);
    if (W("printer-geo-location"))
        ipp_out_raw(o, IPP_TAG_UNKNOWN, "printer-geo-location", NULL, 0);
    if (W("printer-icons")) {
        uri_for(c, uri, sizeof(uri), "http", "/icon.png");
        ipp_out_str(o, IPP_TAG_URI, "printer-icons", uri);
    }
    if (W("printer-info"))
        ipp_out_str(o, IPP_TAG_TEXT, "printer-info", cfg->name);
    if (W("printer-is-accepting-jobs"))
        ipp_out_bool(o, "printer-is-accepting-jobs", st.connected);
    if (W("printer-kind"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "printer-kind", "document");
    if (W("printer-location"))
        ipp_out_str(o, IPP_TAG_TEXT, "printer-location", "");
    if (W("printer-make-and-model"))
        ipp_out_str(o, IPP_TAG_TEXT, "printer-make-and-model", cfg->make_model);
    if (W("printer-more-info")) {
        uri_for(c, uri, sizeof(uri), "http", "/");
        ipp_out_str(o, IPP_TAG_URI, "printer-more-info", uri);
    }
    if (W("printer-name"))
        ipp_out_str(o, IPP_TAG_NAME, "printer-name", cfg->name);
    if (W("printer-organization"))
        ipp_out_str(o, IPP_TAG_TEXT, "printer-organization", "");
    if (W("printer-organizational-unit"))
        ipp_out_str(o, IPP_TAG_TEXT, "printer-organizational-unit", "");
    if (W("printer-resolution-default")) {
        int dpi = printer_driver_default_dpi(drv);
        ipp_out_res(o, "printer-resolution-default", dpi, dpi);
    }
    if (W("printer-resolution-supported"))
        resolutions(o, drv, "printer-resolution-supported");
    if (W("printer-state"))
        ipp_out_int(o, IPP_TAG_ENUM, "printer-state", !st.connected ? 5 :
                    st.busy || (s_active && s_active->queue == queue && s_active->state == JOB_PROCESSING) ? 4 : 3);
    if (W("printer-state-change-date-time"))
        ipp_out_date(o, "printer-state-change-date-time", s_start);
    if (W("printer-state-change-time"))
        ipp_out_int(o, IPP_TAG_INTEGER, "printer-state-change-time", 0);
    if (W("printer-state-message"))
        ipp_out_str(o, IPP_TAG_TEXT, "printer-state-message",
                    st.message[0] ? st.message : st.connected ? "Ready" : "Printer not connected");
    if (W("printer-state-reasons")) {
        if (!st.connected) {
            ipp_out_str(o, IPP_TAG_KEYWORD, "printer-state-reasons", "offline-report");
        } else if (st.nreasons == 0) {
            ipp_out_str(o, IPP_TAG_KEYWORD, "printer-state-reasons", "none");
        } else {
            for (int i = 0; i < st.nreasons; i++)
                ipp_out_str(o, IPP_TAG_KEYWORD, i == 0 ? "printer-state-reasons" : NULL, st.reasons[i]);
        }
    }
    // supplies: printer-supply (PWG 5100.13) and the older marker-* attributes
    if (st.nsupplies > 0) {
        if (W("printer-supply")) {
            for (int i = 0; i < st.nsupplies; i++) {
                char s[200];
                int n = snprintf(s, sizeof(s),
                                 "index=%d;class=supplyThatIsConsumed;type=ink;unit=percent;maxcapacity=100;level=%d;"
                                 "colorantname=%s;",
                                 i + 1, st.supply[i].level, i == 0 ? "black" : "multi-color");
                ipp_out_raw(o, IPP_TAG_STRING, i == 0 ? "printer-supply" : NULL, s, n);
            }
        }
        if (W("printer-supply-description"))
            for (int i = 0; i < st.nsupplies; i++)
                ipp_out_str(o, IPP_TAG_TEXT, i == 0 ? "printer-supply-description" : NULL, st.supply[i].name);
        if (W("marker-names"))
            for (int i = 0; i < st.nsupplies; i++)
                ipp_out_str(o, IPP_TAG_NAME, i == 0 ? "marker-names" : NULL, st.supply[i].name);
        if (W("marker-colors"))
            for (int i = 0; i < st.nsupplies; i++)
                ipp_out_str(o, IPP_TAG_NAME, i == 0 ? "marker-colors" : NULL, st.supply[i].color);
        if (W("marker-levels"))
            for (int i = 0; i < st.nsupplies; i++)
                ipp_out_int(o, IPP_TAG_INTEGER, i == 0 ? "marker-levels" : NULL, st.supply[i].level);
        if (W("marker-low-levels"))
            for (int i = 0; i < st.nsupplies; i++)
                ipp_out_int(o, IPP_TAG_INTEGER, i == 0 ? "marker-low-levels" : NULL, 10);
        if (W("marker-high-levels"))
            for (int i = 0; i < st.nsupplies; i++)
                ipp_out_int(o, IPP_TAG_INTEGER, i == 0 ? "marker-high-levels" : NULL, 100);
        if (W("marker-types"))
            for (int i = 0; i < st.nsupplies; i++)
                ipp_out_str(o, IPP_TAG_KEYWORD, i == 0 ? "marker-types" : NULL, "ink-cartridge");
    } else {
        // the attributes must exist, with matching counts
        if (W("printer-supply"))
            ipp_out_raw(o, IPP_TAG_NOVALUE, "printer-supply", NULL, 0);
        if (W("printer-supply-description"))
            ipp_out_raw(o, IPP_TAG_NOVALUE, "printer-supply-description", NULL, 0);
    }
    if (W("printer-supply-info-uri")) {
        uri_for(c, uri, sizeof(uri), "http", "/");
        ipp_out_str(o, IPP_TAG_URI, "printer-supply-info-uri", uri);
    }
    if (W("printer-up-time"))
        ipp_out_int(o, IPP_TAG_INTEGER, "printer-up-time", printer_uptime());
    if (W("printer-uri-supported")) {
        uri_for(c, uri, sizeof(uri), "ipp", path);
        ipp_out_str(o, IPP_TAG_URI, "printer-uri-supported", uri);
    }
    if (W("printer-uuid")) {
        snprintf(uri, sizeof(uri), "urn:uuid:%s", cfg->uuid);
        ipp_out_str(o, IPP_TAG_URI, "printer-uuid", uri);
    }
    if (W("pwg-raster-document-resolution-supported"))
        resolutions(o, drv, "pwg-raster-document-resolution-supported");
    if (W("pwg-raster-document-sheet-back"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "pwg-raster-document-sheet-back",
                    printer_driver_duplex(drv, printer_id) == DUPLEX_ROTATED ? "rotated" : "normal");
    if (W("pwg-raster-document-type-supported"))
        ipp_out_strs(o, IPP_TAG_KEYWORD, "pwg-raster-document-type-supported",
                     drv->color ? (const char *[]){"sgray_8", "srgb_8", NULL} : (const char *[]){"sgray_8", NULL});
    if (W("queued-job-count"))
        ipp_out_int(o, IPP_TAG_INTEGER, "queued-job-count",
                    (s_active && s_active->queue == queue) + (s_waiting && s_waiting->queue == queue));
    if (W("sides-default"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "sides-default", "one-sided");
    if (W("sides-supported"))
        ipp_out_strs(o, IPP_TAG_KEYWORD, "sides-supported",
                     !system && printer_driver_duplex(drv, printer_id) ? SIDES : (const char *[]){"one-sided", NULL});
    if (W("uri-authentication-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "uri-authentication-supported", "none");
    if (W("uri-security-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "uri-security-supported", "none");
    if (W("urf-supported")) {
        // comma separated list -> 1setOf keyword
        char urf[64];
        printer_driver_urf(drv, system ? 0 : printer_driver_duplex(drv, printer_id), urf, sizeof(urf));
        char *save = NULL;
        int i = 0;
        for (char *t = strtok_r(urf, ",", &save); t; t = strtok_r(NULL, ",", &save), i++)
            ipp_out_str(o, IPP_TAG_KEYWORD, i == 0 ? "urf-supported" : NULL, t);
    }
    if (W("which-jobs-supported"))
        ipp_out_strs(o, IPP_TAG_KEYWORD, "which-jobs-supported",
                     (const char *[]){"completed", "not-completed", "all", NULL});
    if (W("notify-pull-method-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "notify-pull-method-supported", "ippget");
    if (W("notify-schemes-supported"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "notify-schemes-supported", "ippget");
    if (W("notify-events-supported"))
        for (size_t i = 0; i < N_EVENTS; i++)
            ipp_out_str(o, IPP_TAG_KEYWORD, i ? NULL : "notify-events-supported", s_events[i].name);
    if (W("notify-events-default"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "notify-events-default", "none");
    if (W("notify-attributes-supported"))
        ipp_out_strs(o, IPP_TAG_KEYWORD, "notify-attributes-supported",
                     (const char *[]){"printer-state-change-time", "notify-lease-expiration-time",
                                      "notify-subscriber-user-name", NULL});
    if (W("notify-max-events-supported"))
        ipp_out_int(o, IPP_TAG_INTEGER, "notify-max-events-supported", MAX_SUB_EVENTS);
    if (W("notify-lease-duration-supported"))
        ipp_out_range(o, "notify-lease-duration-supported", 0, 2147483647);
#undef W
}

// ===========================================================================
// jobs (s_lock held by callers)

static const char *job_reason(const job_t *j)
{
    if (j->reason)
        return j->reason;
    switch (j->state) {
    case JOB_PENDING: return j->waiting_usb ? "resources-are-not-ready" :
                             j->buffered ? "job-queued" : "job-incoming";
    case JOB_PROCESSING: return "job-printing";
    case JOB_CANCELED: return "job-canceled-by-user";
    case JOB_ABORTED: return "aborted-by-system";
    case JOB_COMPLETED: return "job-completed-successfully";
    default: return "none";
    }
}

static void add_job_attrs(ipp_out_t *o, const conn_t *c, const job_t *j, const filter_t *f)
{
    char uri[160], path[48];
#define W(name) (!f || want(f, name))
    if (W("job-id"))
        ipp_out_int(o, IPP_TAG_INTEGER, "job-id", j->id);
    if (W("job-uri")) {
        queue_path(path, sizeof(path), j->queue, j->id);
        uri_for(c, uri, sizeof(uri), "ipp", path);
        ipp_out_str(o, IPP_TAG_URI, "job-uri", uri);
    }
    if (W("job-printer-uri")) {
        queue_path(path, sizeof(path), j->queue, 0);
        uri_for(c, uri, sizeof(uri), "ipp", path);
        ipp_out_str(o, IPP_TAG_URI, "job-printer-uri", uri);
    }
    if (W("job-state"))
        ipp_out_int(o, IPP_TAG_ENUM, "job-state", j->state);
    if (W("job-state-reasons"))
        ipp_out_str(o, IPP_TAG_KEYWORD, "job-state-reasons", job_reason(j));
    if (f) {    // the short form (Print-Job/Create-Job responses) stops here
        if (W("job-state-message")) {
            char progress[96];
            int line = j->line, height = j->height;
            const char *msg = j->diagnostic ? j->diagnostic : job_reason(j);
            if (j->state == JOB_PROCESSING && height > 0 && j->impressions < j->page_count) {
                snprintf(progress, sizeof(progress), "Processing page %d of %d (%d%%)",
                         j->impressions + 1, j->page_count, (int)(100LL * line / height));
                msg = progress;
            } else if (j->state == JOB_COMPLETED && j->impressions) {
                msg = "Sent to printer; paper output not confirmed";
            }
            ipp_out_str(o, IPP_TAG_TEXT, "job-state-message", msg);
        }
        if (W("job-impressions") && j->page_count)
            ipp_out_int(o, IPP_TAG_INTEGER, "job-impressions", j->page_count);
        if (W("job-name"))
            ipp_out_str(o, IPP_TAG_NAME, "job-name", j->name[0] ? j->name : "Untitled");
        if (W("job-originating-user-name"))
            ipp_out_str(o, IPP_TAG_NAME, "job-originating-user-name", j->user[0] ? j->user : "anonymous");
        if (W("job-impressions-completed"))
            ipp_out_int(o, IPP_TAG_INTEGER, "job-impressions-completed", j->impressions);
        if (W("job-k-octets-processed"))
            ipp_out_int(o, IPP_TAG_INTEGER, "job-k-octets-processed", (int32_t)(j->bytes / 1024));
        if (W("document-format") && j->format[0])
            ipp_out_str(o, IPP_TAG_MIMETYPE, "document-format", j->format);
        if (W("job-printer-up-time"))
            ipp_out_int(o, IPP_TAG_INTEGER, "job-printer-up-time", printer_uptime());
        if (W("time-at-creation"))
            ipp_out_int(o, IPP_TAG_INTEGER, "time-at-creation", j->created_at);
        if (W("time-at-processing")) {
            if (j->processing_at)
                ipp_out_int(o, IPP_TAG_INTEGER, "time-at-processing", j->processing_at);
            else
                ipp_out_raw(o, IPP_TAG_NOVALUE, "time-at-processing", NULL, 0);
        }
        if (W("time-at-completed")) {
            if (j->completed_at)
                ipp_out_int(o, IPP_TAG_INTEGER, "time-at-completed", j->completed_at);
            else
                ipp_out_raw(o, IPP_TAG_NOVALUE, "time-at-completed", NULL, 0);
        }
        if (W("date-time-at-creation"))
            ipp_out_date(o, "date-time-at-creation", j->created);
        if (W("date-time-at-processing")) {
            if (j->processing_at)
                ipp_out_date(o, "date-time-at-processing", j->processing);
            else
                ipp_out_raw(o, IPP_TAG_NOVALUE, "date-time-at-processing", NULL, 0);
        }
        if (W("date-time-at-completed")) {
            if (j->completed_at)
                ipp_out_date(o, "date-time-at-completed", j->completed);
            else
                ipp_out_raw(o, IPP_TAG_NOVALUE, "date-time-at-completed", NULL, 0);
        }
        if (W("job-originating-host-name") && j->host[0])
            ipp_out_str(o, IPP_TAG_NAME, "job-originating-host-name", j->host);
        if (W("job-media-sheets-completed"))
            ipp_out_int(o, IPP_TAG_INTEGER, "job-media-sheets-completed", j->sheets);
    }
#undef W
}

static job_t *job_find(int id)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (s_jobs[i].id == id && id > 0)
            return &s_jobs[i];
    return NULL;
}

// A long print can outlive MAX_JOBS short or canceled submissions.
static job_t *job_before(int id)
{
    job_t *best = NULL;
    for (int i = 0; i < MAX_JOBS; ++i) {
        job_t *j = &s_jobs[i];
        if (j->id > 0 && j->id < id && (!best || j->id > best->id))
            best = j;
    }
    return best;
}

static bool job_done(const job_t *j)
{
    return j->state >= JOB_CANCELED;
}

static void job_finish(job_t *j, int state)
{
    j->state = state;
    j->waiting_usb = false;
    j->completed = time(NULL);
    j->completed_at = printer_uptime();
    if (state == JOB_CANCELED) {
        j->diagnostic = "canceled";
        j->reason = NULL;
    }
    if (s_active == j) {
        s_active = s_waiting;
        s_waiting = NULL;
    } else if (s_waiting == j) {
        s_waiting = NULL;
    }
    s_print_pending = s_active && (s_active->opening || s_active->state == JOB_PROCESSING);
    pthread_cond_broadcast(&s_ready);
    const char *reason = job_reason(j);
    notify_emit(EV_JOB_STATE_CHANGED, j->queue, j->id, state, reason, "job state changed");
    if (state == JOB_COMPLETED)
        notify_emit(EV_JOB_COMPLETED, j->queue, j->id, state, reason, "job completed");
    else if (state == JOB_CANCELED || state == JOB_ABORTED)
        notify_emit(EV_JOB_STOPPED, j->queue, j->id, state, reason, "job stopped");
}

// Aborts a Create-Job job whose document never arrived.
static void expire_pending(void)
{
    job_t *jobs[] = {s_active, s_waiting};
    for (int i = 0; i < 2; ++i) {
        job_t *j = jobs[i];
        if (j && j->state == JOB_PENDING && !j->opening &&
            printer_uptime() - j->created_at > MULTIPLE_OP_TIMEOUT_S) {
            LOGW("job %d: no document within %d s, aborted", j->id, MULTIPLE_OP_TIMEOUT_S);
            j->reason = "aborted-by-system";
            job_finish(j, JOB_ABORTED);
        }
    }
}

static job_t *queue_job_find(int id, uint32_t queue)
{
    job_t *j = job_find(id);
    return j && j->queue == queue ? j : NULL;
}

static job_t *job_create(const ipp_request_t *req, uint32_t queue, const char *host)
{
    // Repeatedly canceling queued jobs must never evict a running job.
    job_t *j = NULL;
    for (int i = 0; i < MAX_JOBS; ++i) {
        job_t *slot = &s_jobs[i];
        if (slot != s_active && slot != s_waiting && (!j || slot->id < j->id))
            j = slot;
    }
    memset(j, 0, sizeof(*j));
    j->id = s_next_id++;
    j->queue = queue;
    j->state = JOB_PENDING;
    j->created = time(NULL);
    j->created_at = printer_uptime();
    ipp_attr_str(ipp_find(req, IPP_TAG_OPERATION, "job-name"), j->name, sizeof(j->name));
    ipp_attr_str(ipp_find(req, IPP_TAG_OPERATION, "requesting-user-name"), j->user, sizeof(j->user));
    char sides[32];
    ipp_attr_str(ipp_find(req, IPP_TAG_JOB, "sides"), sides, sizeof(sides));
    for (int i = 1; SIDES[i]; i++)
        if (!strcmp(sides, SIDES[i]))
            j->sides = i;
    snprintf(j->host, sizeof(j->host), "%s", host ? host : "");
    atomic_init(&j->cancel, false);
    atomic_init(&j->bytes_out, 0);
    atomic_init(&j->line, 0);
    atomic_init(&j->height, 0);
    atomic_init(&j->width, 0);
    atomic_init(&j->dpi, 0);
    if (s_active) s_waiting = j;
    else s_active = j;
    notify_emit(EV_JOB_CREATED, queue, j->id, j->state, "job-incoming", "job created");
    return j;
}

// ===========================================================================
// print pipeline: raster -> printer driver -> job_write

typedef struct {
    job_t *job;
    const airprint_config_t *cfg;
    const printer_driver_t *drv;
    int64_t out_us;             // time spent in the printer output hook
    int64_t render_us;          // time spent converting lines (render + dither + compress)
    uint32_t bytes_out;         // printer data handed to backend
    bool write_failed, aborting;
    printer_io_t io;
    void *drv_job;              // the driver's job, once the first page started
    int dpi;
    int err;                    // first failure, an IPP status
} pipe_t;

static int pipe_write(void *ctx, const uint8_t *data, size_t len)
{
    pipe_t *p = ctx;
    int64_t t0 = now_us();
    int r = p->cfg->job_write(p->cfg->ctx, data, len) < 0 ? -1 : 0;
    p->out_us += now_us() - t0;
    if (r) p->write_failed = true;
    else {
        p->bytes_out += (uint32_t)len;
        atomic_store_explicit(&p->job->bytes_out, p->bytes_out, memory_order_relaxed);
    }
    return r;
}

static bool pipe_stopped(void *ctx)
{
    const pipe_t *p = ctx;
    return p->aborting || atomic_load(&p->job->cancel);
}

static int pipe_sync(void *ctx, const char *what)
{
    const pipe_t *p = ctx;
    return p->cfg->job_sync ? p->cfg->job_sync(p->cfg->ctx, what) : 0;
}

static int pipe_read(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    const pipe_t *p = ctx;
    return p->cfg->job_read ? p->cfg->job_read(p->cfg->ctx, buf, cap, timeout_ms) : -1;
}

static int pipe_page_begin(void *user, const raster_page_t *pg)
{
    pipe_t *p = user;
    const printer_driver_t *d = p->drv;
    if (!d) {
        p->err = IPP_INTERNAL_ERROR;
        return 3;
    }
    if (p->job->cancel)
        return 1;
    if (!printer_driver_has_dpi(d, pg->dpi)) {
        LOGW("page %d: unsupported resolution %d dpi", pg->page, pg->dpi);
        p->err = IPP_DOCUMENT_FORMAT_ERROR;
        return 2;
    }
    if (!p->drv_job) {
        int paper = printer_driver_paper_for(d, pg->width, pg->height, pg->dpi);
        p->io = (printer_io_t){
            .write = pipe_write,
            .sync = pipe_sync,
            .stopped = pipe_stopped,
            .read = p->cfg->job_read ? pipe_read : NULL,
            .ctx = p,
            // Only a model that really has a duplexer may be asked for two sides.
            .sides = p->job->sides,
        };
        p->dpi = pg->dpi;
        LOGI("job %d: %s %d dpi, %s", p->job->id, d->papers[paper].name, pg->dpi, pg->bytes_pp == 3 ? "color" : "gray");
        p->drv_job = d->job_begin(d, &p->io, pg->dpi, paper);
        if (!p->drv_job) {
            p->err = IPP_INTERNAL_ERROR;
            return 3;
        }
    } else if (pg->dpi != p->dpi) {
        LOGW("page %d: resolution changed within the job", pg->page);
        p->err = IPP_DOCUMENT_FORMAT_ERROR;
        return 2;
    }
    p->job->line = 0;
    p->job->height = pg->height;
    p->job->width = pg->width;
    p->job->dpi = pg->dpi;
    if (d->page_begin(p->drv_job, pg->width, pg->height, pg->bytes_pp)) {
        p->err = IPP_DEVICE_ERROR;
        return 4;
    }
    return 0;
}

static int pipe_line(void *user, int y, const uint8_t *px)
{
    pipe_t *p = user;
    if (p->job->cancel)
        return 1;
#ifdef ESP_PLATFORM
    if ((y & 63) == 63)
        vTaskDelay(1);      // let the idle task run (task watchdog)
#endif
    int64_t t0 = now_us();
    int r = p->drv->page_line(p->drv_job, y, px) ? 4 : 0;
    p->render_us += now_us() - t0;
    if (r) p->err = IPP_DEVICE_ERROR;
    else p->job->line = y + 1;
    return r;
}

static int pipe_page_end(void *user, const raster_page_t *pg)
{
    pipe_t *p = user;
    if (p->drv->page_end(p->drv_job)) {
        p->err = IPP_DEVICE_ERROR;
        return 4;
    }
    pthread_mutex_lock(&s_lock);
    p->job->impressions++;
    // Two sides share one sheet: count it when the back side lands.
    if (!p->io.sides || (pg->page & 1))
        p->job->sheets++;
    pthread_mutex_unlock(&s_lock);
    LOGI("job %d: page %d done (%u bytes so far)", p->job->id, pg->page, (unsigned)p->bytes_out);
    return 0;
}

bool airprint_http_peer_closed(airprint_http_t *h)
{
    char ch;
    int n = recv(h->fd, &ch, 1, MSG_PEEK | MSG_DONTWAIT);
    return n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
}

typedef struct {
    conn_t *conn;
    const job_t *job;
    int socket_error;
} print_wait_t;

static bool print_wait_stopped(void *arg)
{
    print_wait_t *wait = arg;
    if (atomic_load(&wait->job->cancel)) return true;
    conn_t *c = wait->conn;
    if (!c) return false;  // buffered PDF, independent of the upload socket
    if (c->body_broken) return true;
    size_t buffered = c->len - c->pos;
    if (c->body_eof || (!c->chunked && c->remaining <= (int64_t)buffered)) return false;

    // A reset can be visible even while the receive buffer contains data.
    // A FIN alone is not a cancellation: a finished upload may half-close
    // and still be waiting for the reply. Reuse the parser's bounded buffer
    // to look past a partial body without losing bytes or spooling the job.
    int socket_error = 0;
    socklen_t err_len = sizeof(socket_error);
    if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &socket_error, &err_len) == 0 &&
        (socket_error == ECONNRESET || socket_error == ECONNABORTED || socket_error == ETIMEDOUT)) {
        // lwIP may report ENOTCONN on a FIN. Let recv and the body
        // framing below distinguish that from an incomplete upload.
        wait->socket_error = socket_error;
        c->body_broken = true;
        return true;
    }
    if (buffered == sizeof(c->buf)) return false;
    if (c->pos) {
        memmove(c->buf, c->buf + c->pos, buffered);
        c->pos = 0;
        c->len = buffered;
    }
    ssize_t n = recv(c->fd, c->buf + buffered, sizeof(c->buf) - buffered, MSG_DONTWAIT);
    if (n > 0) {
        c->len += (size_t)n;
    } else if (n == 0 || errno == ENOTCONN) {
        // For chunked requests there must be more than the current chunk's
        // payload (at least its terminator and the final chunk). Otherwise
        // leave framing validation to the normal reader.
        c->body_broken = !c->chunked || (int64_t)buffered <= c->remaining;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        wait->socket_error = errno;
        c->body_broken = true;
    }
    return c->body_broken;
}

// --- PDF: spool the document, then render it page by page -------------------
#ifndef AIRPRINT_NO_PDF
static int pdf_sink_page_begin(void *user, const pdf_page_raster_t *pg)
{
    raster_page_t r = {.page = pg->page, .width = pg->width, .height = pg->height, .dpi = pg->dpi,
                       .bytes_pp = pg->bytes_pp};
    return pipe_page_begin(user, &r);
}

static int pdf_sink_line(void *user, int y, const uint8_t *px)
{
    return pipe_line(user, y, px);
}

static int pdf_sink_page_end(void *user, const pdf_page_raster_t *pg)
{
    raster_page_t r = {.page = pg->page, .width = pg->width, .height = pg->height, .dpi = pg->dpi,
                       .bytes_pp = pg->bytes_pp};
    return pipe_page_end(user, &r);
}

// The interpreter can run for seconds without emitting a line: yield there too,
// and honour a cancel while the page is still being built.
static int pdf_sink_tick(void *user)
{
    pipe_t *p = user;
#ifdef ESP_PLATFORM
    vTaskDelay(1);
#endif
    return pipe_stopped(p) ? 1 : 0;
}

static const pdf_sink_t pdf_sink = {pdf_sink_page_begin, pdf_sink_line, pdf_sink_page_end, pdf_sink_tick};

typedef struct {
    pipe_t *p;
    const uint8_t *data;
    size_t len;
    size_t max_memory;
    int status;             // pdf_status_t
    int pages;              // pages rendered
    const char *stage;      // last PDF stage, retained for the job diagnostic
} pdf_job_t;

static void render_pdf(pdf_job_t *pj)
{
    pj->stage = "pdf-open";
    const printer_driver_t *d = pj->p->drv;
    if (!d || d->nresolutions <= 0) {
        pj->status = PDF_ERR_UNSUPPORTED;
        return;
    }
    pdf_doc_t *doc = NULL;
    pdf_limits_t lim = {.max_memory = pj->max_memory, .max_pages = 0};
    int st = pdf_open(&doc, pj->data, pj->len, &lim);
    if (st != PDF_OK) {
#ifdef ESP_PLATFORM
        LOGW("PDF open failed: status %d (%s), input %u, budget %u, internal free %u largest %u, PSRAM free %u largest %u",
             st, pdf_strerror(st), (unsigned)pj->len, (unsigned)pj->max_memory,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
#else
        LOGW("PDF open failed: status %d (%s), input %u, budget %u",
             st, pdf_strerror(st), (unsigned)pj->len, (unsigned)pj->max_memory);
#endif
    }
    if (st == PDF_OK) {
        pj->stage = "pdf-render";
        LOGI("PDF opened: %d page(s), parser memory %u/%u",
             pdf_page_count(doc), (unsigned)pdf_memory_used(doc), (unsigned)pj->max_memory);
        // A setting change must not affect a queued job or a later page.
        int dpi = pj->p->job->render_dpi;
        if (!printer_driver_has_dpi(d, dpi))
            dpi = printer_driver_default_dpi(d);
        int pages = pdf_page_count(doc);
        pthread_mutex_lock(&s_lock);
        pj->p->job->page_count = pages;
        pj->p->job->diagnostic = "pdf-render";
        pthread_mutex_unlock(&s_lock);
        for (int i = 0; i < pages; i++) {
            st = pdf_render_page(doc, i, dpi, d->color, &pdf_sink, pj->p);
            if (st != PDF_OK)
                break;
            pj->pages++;
        }
        if (st != PDF_OK)
            pj->stage = pdf_error_stage(doc);
        LOGI("PDF parser before close: %u/%u bytes",
             (unsigned)pdf_memory_used(doc), (unsigned)pj->max_memory);
        pdf_close(doc);
    }
    if (st != PDF_OK) {
#ifdef ESP_PLATFORM
        LOGW("PDF render failed: status %d (%s), internal free %u largest %u, PSRAM free %u largest %u",
             st, pdf_strerror(st),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
#else
        LOGW("PDF render failed: status %d (%s)", st, pdf_strerror(st));
#endif
    }
    pj->status = st;
    return;
}

// The upload connection, request and queue metadata may be gone when this runs.
// Only the stable driver, platform callbacks/context and document are retained.
typedef struct {
    airprint_config_t cfg;
    job_t *job;
    uint8_t *data;
    size_t len;
    int64_t start_us, wait_us;
} pdf_work_t;

static int run_document(doc_reader_t rd, const airprint_config_t *cfg, uint8_t *spool,
                        size_t spool_len, int64_t t_start, const char **message);

static void *pdf_worker(void *arg)
{
    pdf_work_t *w = arg;
    job_t *j = w->job;
    pthread_mutex_lock(&s_lock);
    // Keep the slot pinned until the handler has written the pending response.
    while (j->reply_pending || (!j->reply_failed && !j->cancel && s_active != j))
        pthread_cond_wait(&s_ready, &s_lock);
    if (j->reply_failed || j->cancel) {
        free(w->data);
        j->diagnostic = "ipp-response-error";
        job_finish(j, j->cancel ? JOB_CANCELED : JOB_ABORTED);
        pthread_mutex_unlock(&s_lock);
    } else {
        j->diagnostic = "waiting-printer";
        pthread_mutex_unlock(&s_lock);
        const char *message = NULL;
        doc_reader_t rd = {.job = j, .wait_us = w->wait_us};
        run_document(rd, &w->cfg, w->data, w->len, w->start_us, &message);
    }
    free(w);
    return NULL;
}

static bool start_pdf_worker(pdf_work_t *w)
{
#ifdef ESP_PLATFORM
    esp_pthread_cfg_t pcfg = esp_pthread_get_default_config();
    pcfg.stack_size = PDF_STACK_SIZE;
    pcfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    pcfg.pin_to_core = 1;
    pcfg.inherit_cfg = false;
    if (esp_pthread_set_cfg(&pcfg) != ESP_OK)
        return false;
#endif
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
        return false;
    pthread_t th;
    int rc = pthread_attr_setstacksize(&attr, PDF_STACK_SIZE);
    if (!rc) rc = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (!rc) rc = pthread_create(&th, &attr, pdf_worker, w);
    pthread_attr_destroy(&attr);
    if (rc) LOGW("cannot start PDF worker (%d)", rc);
    return rc == 0;
}

// Reads the whole document into memory. Returns 0, or an IPP status; *too_large
// when the body does not fit in the configured spool.
// The PDF queue is optional. Never satisfy it from the internal heap needed
// by USB, Wi-Fi and TLS if PSRAM is exhausted or fragmented.
static uint8_t *pdf_spool_resize(uint8_t *buf, size_t previous, size_t next)
{
#if defined(ESP_PLATFORM) && !defined(PRINTSERVER_QEMU_SELFTEST)
    const size_t reserve = 2u * 1024 * 1024;
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    size_t available = heap_caps_get_free_size(caps);
    if (next > previous && (available < reserve || next - previous > available - reserve))
        return NULL;
    return heap_caps_realloc(buf, next, caps);
#else
    (void)previous;
    return realloc(buf, next);
#endif
}

static int spool_document(doc_reader_t *rd, size_t limit, uint8_t **out, size_t *out_len, bool *too_large)
{
    *out = NULL;
    *out_len = 0;
    *too_large = false;
    conn_t *c = rd->c;

    size_t cap = 64 * 1024;
    if (!c->chunked && c->remaining > 0) {
        // A declared body that cannot fit is refused before it is read, like cupsd.
        uint64_t want = (uint64_t)c->remaining + rd->head_len;
        if (want > limit) {
            *too_large = true;
            return IPP_REQUEST_ENTITY_TOO_LARGE;
        }
        cap = (size_t)want;
    }
    if (cap > limit)
        cap = limit;
    if (cap < rd->head_len) {
        *too_large = true;
        return IPP_REQUEST_ENTITY_TOO_LARGE;
    }

    uint8_t *buf = pdf_spool_resize(NULL, 0, cap);
    if (!buf)
        return IPP_INTERNAL_ERROR;
    size_t len = 0;
    for (;;) {
        if (atomic_load(&rd->job->cancel)) {
            free(buf);
            return IPP_JOB_CANCELED;
        }
        // Reading the final chunk header distinguishes an exact fit from
        // overflow. A zero-length read cannot do that.
        uint8_t extra;
        size_t space = cap - len;
        if (space > 16384)
            space = 16384;
        int k = space ? doc_read(rd, buf + len, space) : doc_read(rd, &extra, 1);
        if (k < 0) {
            free(buf);
            return IPP_BAD_REQUEST;
        }
        if (k == 0)
            break;
        if (!space) {
            free(buf);
            *too_large = true;
            return IPP_REQUEST_ENTITY_TOO_LARGE;
        }
        len += (size_t)k;
        if (len == cap && cap < limit && !c->body_eof) {
            size_t next = cap > limit / 2 ? limit : cap * 2;
            uint8_t *nb = pdf_spool_resize(buf, cap, next);
            if (!nb) {
                free(buf);
                return IPP_INTERNAL_ERROR;
            }
            buf = nb;
            cap = next;
        }
    }
    if (len && len < cap) {
        uint8_t *trimmed = pdf_spool_resize(buf, cap, len);
        if (trimmed)
            buf = trimmed;
    }
    *out = buf;
    *out_len = len;
    return 0;
}
#endif // !AIRPRINT_NO_PDF

static int run_document(doc_reader_t rd, const airprint_config_t *cfg, uint8_t *spool,
                        size_t spool_len, int64_t t_start, const char **message);

static bool system_cancel(void *ctx)
{
    return ((job_t *)ctx)->cancel;
}

// Prints the document in the request body. Returns an IPP status.
static int print_document(conn_t *c, job_t *j, const airprint_config_t *cfg, const char **message,
                          job_t **handoff, ipp_request_t **request)
{
    // A Create-Job cannot acquire a new grant at Send-Document. A stale,
    // replaced or foreign grant must never fall back to a local encoder.
    if (j->system_serial) {
        // No IPP fields are needed during a cloud transfer. Release the
        // attribute table before allocating TLS and spool buffers.
        ipp_request_free(*request);
        free(*request);
        *request = NULL;
        pthread_mutex_lock(&s_lock);
        j->opening = false;
        j->state = JOB_PROCESSING;
        j->processing = time(NULL);
        j->processing_at = printer_uptime();
        pthread_mutex_unlock(&s_lock);
        if (cfg->job_state) cfg->job_state(cfg->ctx, true);
        bool sent = !c->web_listener && !j->sides &&
                    cfg->system_print && cfg->system_print(c, j->system_serial, j->format, system_cancel, j);
        if (cfg->job_state) cfg->job_state(cfg->ctx, false);
        pthread_mutex_lock(&s_lock);
        bool canceled = !sent && j->cancel;
        if (!sent && !canceled) j->reason = "document-unprintable-error";
        job_finish(j, sent ? JOB_COMPLETED : canceled ? JOB_CANCELED : JOB_ABORTED);
        pthread_mutex_unlock(&s_lock);
        if (!sent) airprint_http_close_after_response(c);
        return sent || canceled ? IPP_OK : IPP_NOT_POSSIBLE;
    }
    int64_t t_start = now_us();
    doc_reader_t rd = {.c = c, .job = j};
    uint8_t *spool = NULL;
    size_t spool_len = 0;
    bool is_pdf = false;
    if (j->sides && !printer_driver_duplex(cfg->driver, cfg->printer_id))
        j->sides = 0;

#ifndef AIRPRINT_NO_PDF
    if (pdf_enabled(cfg)) {
        if (!strcmp(j->format, "application/pdf")) {
            is_pdf = true;
        } else {
            doc_peek(&rd, 8);
            if (!head_is_raster(&rd)) {
                doc_peek(&rd, PDF_SNIFF_BYTES);
                is_pdf = head_is_pdf(&rd);
            }
        }
    }
    if (is_pdf) {
        // The document must be complete before its first page can print, so it
        // is buffered before the printer is claimed.
        if (cfg->free_memory)
            cfg->free_memory(cfg->ctx);
        bool too_large = false;
        pthread_mutex_lock(&s_lock);
        size_t used = s_active && s_active != j ? s_active->buffered : 0;
        pthread_mutex_unlock(&s_lock);
        size_t limit = cfg->pdf_spool_bytes;
        size_t available = used < limit ? limit - used : 0;
        int sst = available ? spool_document(&rd, available, &spool, &spool_len, &too_large) : IPP_BUSY;
        bool full = !available || (too_large && used && (c->chunked ||
                    (uint64_t)c->remaining + rd.head_len <= limit));
        if (sst == 0 && spool_len == 0) {
            free(spool);
            doc_reader_free(&rd);
            pthread_mutex_lock(&s_lock);
            j->diagnostic = "empty-document";
            j->reason = "document-format-error";
            job_finish(j, JOB_ABORTED);
            pthread_mutex_unlock(&s_lock);
            return IPP_DOCUMENT_FORMAT_ERROR;
        }
        if (sst != 0) {
            bool input_failed = rd.input_failed;
            bool was_canceled = atomic_load(&j->cancel);
            doc_reader_free(&rd);
            pthread_mutex_lock(&s_lock);
            j->diagnostic = was_canceled ? "canceled" : full ? "queue-full" : too_large ? "document-too-large" :
                            input_failed ? "read-error" : "out-of-memory";
            j->input_failed = input_failed;
            j->socket_errno = rd.socket_errno;
            j->body_remaining = c->chunked ? -1 : c->remaining;
            j->reason = "aborted-by-system";
            job_finish(j, was_canceled ? JOB_CANCELED : JOB_ABORTED);
            pthread_mutex_unlock(&s_lock);
            if (was_canceled)
                return IPP_OK;
            if (full) {
                *message = "PDF spool busy, retry when the active job finishes";
                return IPP_BUSY;
            }
            if (too_large) {
                // cupsd answers a body over its limit with HTTP 413 and closes
                // the connection; the rest of the body is never read.
                c->body_too_large = true;
                return IPP_REQUEST_ENTITY_TOO_LARGE;
            }
            if (input_failed)
                return IPP_OK;    // the client went away; nobody reads the status
            *message = "Cannot buffer the document";
            return sst;
        }
        LOGI("job %d: %zu bytes of PDF buffered", j->id, spool_len);
        doc_reader_free(&rd);
        pdf_work_t *w = AP_MALLOC_BULK(sizeof(*w));
        if (w) {
            *w = (pdf_work_t){
                .job = j, .data = spool, .len = spool_len,
                .wait_us = rd.wait_us, .start_us = t_start,
                .cfg = {
                    .driver = cfg->driver, .ctx = cfg->ctx,
                    .job_open = cfg->job_open, .queue_open = cfg->queue_open,
                    .job_wait_open = cfg->job_wait_open, .job_write = cfg->job_write,
                    .job_read = cfg->job_read, .job_sync = cfg->job_sync,
                    .job_close = cfg->job_close, .job_state = cfg->job_state,
                    .pdf_memory_bytes = cfg->pdf_memory_bytes,
                },
            };
        }
        pthread_mutex_lock(&s_lock);
        j->reply_pending = true;
        if (!w || !start_pdf_worker(w)) {
            free(w);
            free(spool);
            j->reply_pending = false;
            j->diagnostic = "pdf-thread-memory";
            job_finish(j, JOB_ABORTED);
            pthread_mutex_unlock(&s_lock);
            *message = "Cannot start PDF worker";
            return IPP_INTERNAL_ERROR;
        }
        j->buffered = spool_len;
        j->diagnostic = "queued";
        *handoff = j;
        pthread_mutex_unlock(&s_lock);
        return IPP_OK;
    }
#else
    (void)spool;
    (void)spool_len;
    (void)is_pdf;
    (void)handoff;
#endif
    return run_document(rd, cfg, NULL, 0, t_start, message);
}

static int run_document(doc_reader_t rd, const airprint_config_t *cfg, uint8_t *spool,
                        size_t spool_len, int64_t t_start, const char **message)
{
    job_t *j = rd.job;
    conn_t *c = rd.c;
    bool is_pdf = spool != NULL;
    int pdf_status = PDF_OK;
    const char *pdf_stage = "pdf-open";

    if (cfg->job_wait_open) {
        pthread_mutex_lock(&s_lock);
        j->waiting_usb = true;
        pthread_mutex_unlock(&s_lock);
    }
    print_wait_t wait = {.conn = c, .job = j};
    int opened = cfg->job_wait_open ? cfg->job_wait_open(cfg->ctx, cfg->driver, print_wait_stopped, &wait) :
                 j->queue ? cfg->queue_open(cfg->ctx, j->queue, cfg->driver) :
                 cfg->job_open ? cfg->job_open(cfg->ctx) : 0;
    if (opened != 0) {
        pthread_mutex_lock(&s_lock);
        bool canceled = j->cancel;
        bool broken = c && c->body_broken;
        if (!canceled && !broken) j->reason = "printer-stopped";
        bool fw_timeout = !canceled && !broken && opened == AIRPRINT_OPEN_FW_TIMEOUT;
        j->diagnostic = canceled ? "canceled" : broken ? "read-error" :
                        fw_timeout ? "firmware-init-timeout" : "backend-open-error";
        if (fw_timeout) *message = "Printer firmware initialization timed out";
        if (broken) {
            j->input_failed = true;
            j->body_remaining = c->chunked ? -1 : c->remaining;
            j->socket_errno = wait.socket_error;
        }
        job_finish(j, canceled ? JOB_CANCELED : JOB_ABORTED);
        pthread_mutex_unlock(&s_lock);
        free(spool);
        doc_reader_free(&rd);
        return canceled ? IPP_OK : broken ? IPP_BAD_REQUEST : IPP_BUSY;
    }
    pthread_mutex_lock(&s_lock);
    if (j->cancel) {
        pthread_mutex_unlock(&s_lock);
        if (cfg->job_close) cfg->job_close(cfg->ctx, true);
        pthread_mutex_lock(&s_lock);
        job_finish(j, JOB_CANCELED);
        pthread_mutex_unlock(&s_lock);
        free(spool);
        doc_reader_free(&rd);
        return IPP_OK;
    }
    j->opening = j->waiting_usb = false;
    j->state = JOB_PROCESSING;
    j->diagnostic = is_pdf ? "pdf-open" : "printing";
    j->processing = time(NULL);
    j->processing_at = printer_uptime();
    notify_emit(EV_JOB_STATE_CHANGED, j->queue, j->id, JOB_PROCESSING, "job-printing", "job printing");
    pthread_mutex_unlock(&s_lock);
    if (cfg->job_state)
        cfg->job_state(cfg->ctx, true);
    LOGI("job %d: printing \"%s\" (%s) from %s", j->id, j->name, j->format, j->user);

    pipe_t *p = calloc(1, sizeof(*p));
    if (!p) {
        pthread_mutex_lock(&s_lock);
        j->closing = true;
        pthread_mutex_unlock(&s_lock);
        if (cfg->job_close)
            cfg->job_close(cfg->ctx, false);
        if (cfg->job_state)
            cfg->job_state(cfg->ctx, false);
        pthread_mutex_lock(&s_lock);
        j->diagnostic = "out-of-memory";
        job_finish(j, JOB_ABORTED);
        pthread_mutex_unlock(&s_lock);
        free(spool);
        doc_reader_free(&rd);
        return IPP_INTERNAL_ERROR;
    }
    p->job = j;
    p->cfg = cfg;
    p->drv = cfg->driver;
    int r;
#ifndef AIRPRINT_NO_PDF
    if (is_pdf) {
        pdf_job_t pj = {.p = p, .data = spool, .len = spool_len, .max_memory = cfg->pdf_memory_bytes};
        render_pdf(&pj);
        r = pj.pages;
        pdf_status = pj.status;
        pdf_stage = pj.stage;
        free(spool);
        spool = NULL;
    } else
#else
    (void)spool_len;
#endif
    {
        raster_cb_t cb = {pipe_page_begin, pipe_line, pipe_page_end};
        r = raster_decode(doc_read, &rd, &cb, p);
    }
    if (p->drv_job && p->drv->job_stats) {
        char stats[160];
        p->drv->job_stats(p->drv_job, stats, sizeof(stats));
        if (stats[0])
            LOGI("job %d: %s", j->id, stats);
    }
    int64_t t_total = now_us() - t_start;
    LOGI("job %d: %.1f s: %.1f s waiting for data (%.0f KB/s), %.1f s printer output, %.1f s rendering, "
         "%.1f s decoding", j->id, t_total / 1e6, rd.wait_us / 1e6,
         rd.wait_us ? j->bytes / 1.024 / (rd.wait_us / 1000.0) : 0.0, p->out_us / 1e6,
         (p->render_us - p->out_us) / 1e6, (t_total - rd.wait_us - p->render_us) / 1e6);

    bool canceled = j->cancel;
    // raster_decode also returns positive callback stop codes. A failed
    // driver callback is not a decoded page count, even if cleanup succeeds.
    bool ok = r > 0 && !canceled && !p->err && pdf_status == PDF_OK;
    bool link_ok = true;
    p->aborting = !ok;
    if (p->drv_job) {
        // the driver finishes the job whatever happened (cancel, bad data,
        // client gone): a partly printed sheet is ejected
        link_ok = p->drv->job_end(p->drv_job) == 0;
        if (!link_ok)
            ok = false;
    }
    if (ok && j->queue && cfg->job_sync && cfg->job_sync(cfg->ctx, NULL) < 0) {
        link_ok = false;
        ok = false;
    }
    // Once output is complete, do not let Cancel-Job target a backend
    // which is being released and could be claimed by a different operation.
    pthread_mutex_lock(&s_lock);
    j->closing = true;
    canceled = j->cancel;
    // Preserve metadata only, synchronized with status readers.
    j->body_remaining = !c ? 0 : c->chunked ? -1 : c->remaining;
    j->socket_errno = rd.socket_errno;
    j->raster_result = r;
    j->driver_end_ok = link_ok;
    j->input_failed = rd.input_failed;
    j->write_failed = p->write_failed;
    j->diagnostic = canceled ? "canceled" : p->write_failed ? "printer-write-error" :
                    !link_ok ? "backend-finalize-error" :
                    is_pdf ? (pdf_status != PDF_OK ? pdf_stage : r == 0 ? "empty-document" :
                              p->err ? "driver-error" : "complete") :
                    r == RASTER_ERR_IO ? "read-error" :
                    r < 0 ? "decode-error" : r == 0 ? "empty-document" :
                    p->err ? "driver-error" : "complete";
    pthread_mutex_unlock(&s_lock);
    if (cfg->job_close)
        cfg->job_close(cfg->ctx, link_ok);
    if (cfg->job_state)
        cfg->job_state(cfg->ctx, false);

    int status = IPP_OK;
    pthread_mutex_lock(&s_lock);
    if (canceled) {
        job_finish(j, JOB_CANCELED);
    } else if (ok) {
        job_finish(j, JOB_COMPLETED);
    } else {
        if (is_pdf) {
            if (!link_ok || p->write_failed) {
                j->reason = "printer-stopped";
                status = IPP_DEVICE_ERROR;
            } else if (p->err) {
                j->reason = "document-unprintable-error";
                status = p->err;
            } else if (pdf_status == PDF_ERR_MEMORY) {
                j->reason = "aborted-by-system";
                status = IPP_INTERNAL_ERROR;
                *message = "Not enough memory to render the document";
            } else if (pdf_status == PDF_ERR_FORMAT || (pdf_status == PDF_OK && r == 0)) {
                j->reason = "document-format-error";
                status = IPP_DOCUMENT_FORMAT_ERROR;
            } else {
                j->reason = "document-unprintable-error";
                status = IPP_DOCUMENT_FORMAT_ERROR;
            }
        } else if (r == 0) {
            j->reason = "document-format-error";
            status = IPP_DOCUMENT_FORMAT_ERROR;
        } else if (r < 0) {
            bool bad_data = r == RASTER_ERR_UNSUPPORTED || r == RASTER_ERR_FORMAT;
            j->reason = bad_data ? "document-unprintable-error" : "aborted-by-system";
            if (r == RASTER_ERR_IO && rd.input_failed)
                status = IPP_OK;    // client went away; nobody reads the status
            else if (bad_data && !p->drv_job)
                status = IPP_DOCUMENT_FORMAT_NOT_SUPPORTED;  // not URF/PWG at all (autodetect failed)
            else
                status = IPP_DOCUMENT_FORMAT_ERROR;
        } else if (p->err) {
            j->reason = "document-unprintable-error";
            status = p->err;
        } else {
            j->reason = "printer-stopped";
            status = IPP_DEVICE_ERROR;
        }
        job_finish(j, JOB_ABORTED);
    }
    LOGI("job %d: %s, %d page(s), %lld bytes received%s%s", j->id,
         j->state == JOB_COMPLETED ? "completed" : j->state == JOB_CANCELED ? "canceled" : "aborted", j->impressions,
         (long long)j->bytes, r < 0 ? ": " : "", r < 0 ? raster_strerror(r) : "");
    if (j->state == JOB_ABORTED)
        LOGW("job %d diagnostic: %s, line %d/%d, received %lld, output %u, remaining %lld, socket errno %d, driver end %s",
             j->id, j->diagnostic, j->line, j->height, (long long)j->bytes, (unsigned)j->bytes_out,
             (long long)j->body_remaining, j->socket_errno, j->driver_end_ok ? "ok" : "failed");
    pthread_mutex_unlock(&s_lock);
    free(p);
    free(spool);
    doc_reader_free(&rd);
    return status;
}

// ===========================================================================
// IPP operations

static bool pdf_enabled(const airprint_config_t *cfg)
{
#ifdef AIRPRINT_NO_PDF
    (void)cfg;
    return false;
#else
    return cfg && cfg->pdf_spool_bytes > 0 && !(cfg->system_active && cfg->system_active());
#endif
}

// MIME media type names are case-insensitive. Canonicalize only supported
// base types so validation and the subsequent PDF dispatch agree.
static void document_format(const ipp_request_t *req, char fmt[64])
{
    ipp_attr_str(ipp_find(req, IPP_TAG_OPERATION, "document-format"), fmt, 64);
    static const char *const types[] = {"application/pdf", "application/octet-stream", "image/urf", "image/pwg-raster"};
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        if (!strcasecmp(fmt, types[i])) {
            strcpy(fmt, types[i]);
            break;
        }
    }
}

static bool format_supported(const airprint_config_t *cfg, const char *fmt)
{
    if (!fmt[0] || !strcmp(fmt, "application/octet-stream") || !strcmp(fmt, "image/urf") ||
        !strcmp(fmt, "image/pwg-raster"))
        return true;
    return pdf_enabled(cfg) && !strcmp(fmt, "application/pdf");
}

// ---------------------------------------------------------------------------
// job template attributes
//
// The raster pipeline renders one way, so a job template attribute can only be
// honoured when the client asks for exactly what the printer advertises, and an
// attribute the printer does not advertise cannot be honoured at all. Printing
// anyway would lose content silently (two-sided asked, one-sided printed), so a
// job request is rejected with client-error-attributes-not-supported and the
// offending attributes are named in the unsupported-attributes group
// (RFC 8011 4.1.6.2). ipp-attribute-fidelity is not consulted: substituting a
// value the client did not ask for is the silent loss this rejects.

static bool tattr_named(const ipp_attr_t *a, const char *name)
{
    size_t n = strlen(name);
    return a->name_len == n && memcmp(a->name, name, n) == 0;
}

static bool paper_named(const printer_driver_t *d, const ipp_attr_t *v)
{
    for (int i = 0; i < d->npapers; i++)
        if (ipp_attr_is(v, d->papers[i].pwg))
            return true;
    return false;
}

static bool paper_sized(const printer_driver_t *d, int w, int h)
{
    for (int i = 0; i < d->npapers; i++)
        if (d->papers[i].width == w && d->papers[i].height == h)
            return true;
    return false;
}

// 4+4 octets and a unit of 3 (dots per inch), square, one the driver advertises
static int requested_dpi(const printer_driver_t *d, const ipp_attr_t *v)
{
    if (!v || v->tag != IPP_TAG_RESOLUTION || v->value_len != 9 || v->value[8] != 3)
        return 0;
    int x = (int)((uint32_t)v->value[0] << 24 | v->value[1] << 16 | v->value[2] << 8 | v->value[3]);
    int y = (int)((uint32_t)v->value[4] << 24 | v->value[5] << 16 | v->value[6] << 8 | v->value[7]);
    return x == y && printer_driver_has_dpi(d, x) ? x : 0;
}

static bool attr_bool(const ipp_attr_t *a, bool def);

static bool media_source_supported_val(const ipp_attr_t *v)
{
    return ipp_attr_is(v, "auto") || ipp_attr_is(v, "main") || ipp_attr_is(v, "main-tray");
}

// One value of a job template attribute, against what add_printer_attrs advertises.
static bool template_value_supported(const printer_driver_t *d, const char *device_id, const char *name, const ipp_attr_t *v)
{
    int duplex = printer_driver_duplex(d, device_id);
    if (!strcmp(name, "copies")) return ipp_attr_int(v, -1) == 1;                  // copies-supported 1:1
    if (!strcmp(name, "sides"))
        return ipp_attr_is(v, "one-sided") ||
               (duplex && (ipp_attr_is(v, "two-sided-long-edge") || ipp_attr_is(v, "two-sided-short-edge")));
    if (!strcmp(name, "finishings")) return ipp_attr_int(v, -1) == 3;              // none
    if (!strcmp(name, "orientation-requested")) return ipp_attr_int(v, -1) == 3;    // portrait
    if (!strcmp(name, "print-quality")) {
        int q = ipp_attr_int(v, -1);
        return q == 3 || q == 4 || q == 5;
    }
    if (!strcmp(name, "print-color-mode"))
        // With only one output mode "auto" resolves to monochrome.
        return ipp_attr_is(v, "monochrome") || ipp_attr_is(v, "auto") ||
               (d->color && ipp_attr_is(v, "color"));
    if (!strcmp(name, "print-scaling"))
        return ipp_attr_is(v, "auto") || ipp_attr_is(v, "auto-fit") ||
               ipp_attr_is(v, "fit") || ipp_attr_is(v, "fill") || ipp_attr_is(v, "none");
    if (!strcmp(name, "pdf-fit-to-page") || !strcmp(name, "margins-pre-applied"))
        return v && v->tag == IPP_TAG_BOOLEAN && v->value_len == 1;
    if (!strcmp(name, "output-bin")) return ipp_attr_is(v, "face-up");
    if (!strcmp(name, "media")) return paper_named(d, v);
    if (!strcmp(name, "media-type")) return ipp_attr_is(v, "stationery");
    if (!strcmp(name, "media-source")) return media_source_supported_val(v);
    if (!strcmp(name, "printer-resolution")) return requested_dpi(d, v) != 0;
    if (!strcmp(name, "multiple-document-handling"))
        return ipp_attr_is(v, "separate-documents-uncollated-copies");
    if (!strcmp(name, "print-content-optimize")) return ipp_attr_is(v, "auto");
    if (!strcmp(name, "print-rendering-intent")) return ipp_attr_is(v, "auto");
    if (!strcmp(name, "pwg-raster-document-type"))
        return ipp_attr_is(v, "sgray_8") || (d->color && ipp_attr_is(v, "srgb_8"));
    if (!strcmp(name, "pwg-raster-document-sheet-back"))
        return ipp_attr_is(v, "normal") || (duplex == DUPLEX_ROTATED && ipp_attr_is(v, "rotated"));
    if (!strcmp(name, "job-name")) return true;   // a label; the operation group carries it
    return false;                                // not advertised, so it cannot be honoured
}

// media-col (including 1setOf collection as sent by Android BuiltInPrintService):
// every member must be one of media-col-supported and every value one the printer
// advertises. *end receives the last index occupied by the attribute.
static bool media_col_supported(const printer_driver_t *d, const ipp_request_t *req, int begin, int *end)
{
    bool all_ok = true;
    int i = begin;
    while (i < req->nattrs) {
        const ipp_attr_t *first = &req->attrs[i];
        if (first->group != IPP_TAG_JOB || (i > begin && first->name_len) ||
            first->tag != IPP_TAG_BEGIN_COLLECTION)
            break;
        char member[64] = "";
        int depth = 0, w = -1, h = -1, last = i;
        bool ok = true, closed = false;
        for (int j = i; j < req->nattrs && !closed; j++) {
            const ipp_attr_t *a = &req->attrs[j];
            last = j;
            if (a->group != IPP_TAG_JOB || (j > i && a->name_len)) {
                ok = false;
                break;
            }
            if (a->tag == IPP_TAG_BEGIN_COLLECTION) {
                if (++depth == 2 && strcmp(member, "media-size")) ok = false;
                continue;
            }
            if (a->tag == IPP_TAG_END_COLLECTION) {
                if (depth == 2 && (w < 0 || h < 0 || !paper_sized(d, w, h))) ok = false;
                member[0] = 0;
                if (--depth == 0) closed = true;
                continue;
            }
            if (a->tag == IPP_TAG_MEMBERNAME) {
                ipp_attr_str(a, member, sizeof(member));
                continue;
            }
            if (depth == 1) {
                if (!strcmp(member, "media-size-name")) {
                    if (!paper_named(d, a)) ok = false;
                } else if (!strcmp(member, "media-source")) {
                    if (!media_source_supported_val(a)) ok = false;
                } else if (!strcmp(member, "media-type")) {
                    if (!ipp_attr_is(a, "stationery")) ok = false;
                } else if (!strcmp(member, "media-size")) {
                    ok = false;                     // media-size is a collection; its value must be one
                } else if (!strcmp(member, "media-bottom-margin")) {
                    if (ipp_attr_int(a, -1) != d->margin_bottom) ok = false;
                } else if (!strcmp(member, "media-left-margin")) {
                    if (ipp_attr_int(a, -1) != d->margin_left) ok = false;
                } else if (!strcmp(member, "media-right-margin")) {
                    if (ipp_attr_int(a, -1) != d->margin_right) ok = false;
                } else if (!strcmp(member, "media-top-margin")) {
                    if (ipp_attr_int(a, -1) != d->margin_top) ok = false;
                } else ok = false;                  // a member media-col-supported does not list
            } else if (depth == 2) {
                if (!strcmp(member, "x-dimension")) w = ipp_attr_int(a, -1);
                else if (!strcmp(member, "y-dimension")) h = ipp_attr_int(a, -1);
                else ok = false;
            } else ok = false;
        }
        if (!closed) ok = false;
        if (!ok) all_ok = false;
        *end = last;
        i = last + 1;
    }
    return all_ok;
}

// Names the rejected attribute in the unsupported-attributes group.
static void echo_unsupported(ipp_out_t *unsup, const ipp_request_t *req, int begin, int end, const char *name)
{
    if (req->attrs[begin].tag == IPP_TAG_BEGIN_COLLECTION) {
        // A collection is named as a whole; its members are not echoed back.
        ipp_out_raw(unsup, IPP_TAG_UNSUPPORTED_VALUE, name, NULL, 0);
        return;
    }
    for (int i = begin; i <= end; i++)
        ipp_out_raw(unsup, req->attrs[i].tag, i == begin ? name : NULL, req->attrs[i].value,
                    req->attrs[i].value_len);
}

static int check_job_template(const ipp_request_t *req, const airprint_config_t *cfg, ipp_out_t *unsup)
{
    printer_driver_t sys_drv;
    const bool system = cfg && cfg->system_active && cfg->system_active();
    const printer_driver_t *d = effective_driver(cfg, 0, &sys_drv);
    const char *printer_id = system ? NULL : (cfg ? cfg->printer_id : NULL);
    if (!d) return IPP_OK;      // no capabilities to check against; the job cannot print either
    bool fidelity = attr_bool(ipp_find(req, IPP_TAG_OPERATION, "ipp-attribute-fidelity"), false);
    int status = IPP_OK;
    for (int i = 0; i < req->nattrs; i++) {
        const ipp_attr_t *a = &req->attrs[i];
        if (a->group != IPP_TAG_JOB || !a->name_len) continue;   // values without a name belong to the last one
        char name[128];
        if (a->name_len >= sizeof(name)) {
            status = fidelity ? IPP_ATTRIBUTES_NOT_SUPPORTED : (status == IPP_OK ? IPP_OK_IGNORED : status);
            continue;
        }
        memcpy(name, a->name, a->name_len);
        name[a->name_len] = 0;

        int end = i;
        bool ok = true;
        if (a->tag == IPP_TAG_BEGIN_COLLECTION) {
            if (tattr_named(a, "media-col")) {
                ok = media_col_supported(d, req, i, &end);
            } else {
                ok = false;
                // Advance past unnamed collection values so the outer loop stays aligned.
                int depth = 0;
                for (int j = i; j < req->nattrs; j++) {
                    if (req->attrs[j].group != IPP_TAG_JOB || (j > i && req->attrs[j].name_len)) break;
                    if (req->attrs[j].tag == IPP_TAG_BEGIN_COLLECTION) depth++;
                    else if (req->attrs[j].tag == IPP_TAG_END_COLLECTION && depth > 0) depth--;
                    end = j;
                    if (depth == 0 && j + 1 < req->nattrs &&
                        req->attrs[j + 1].tag != IPP_TAG_BEGIN_COLLECTION)
                        break;
                }
            }
        } else {
            for (int j = i; j < req->nattrs; j++) {
                if (j > i && (req->attrs[j].name_len || req->attrs[j].group != IPP_TAG_JOB)) break;
                if (!template_value_supported(d, printer_id, name, &req->attrs[j])) ok = false;
                end = j;
            }
        }
        if (!ok) {
            LOGW("IPP job attribute unsupported: %.64s (fidelity=%d)", name, fidelity ? 1 : 0);
            echo_unsupported(unsup, req, i, end, name);
            status = fidelity ? IPP_ATTRIBUTES_NOT_SUPPORTED : (status == IPP_OK ? IPP_OK_IGNORED : status);
        }
        i = end;
    }
    return status;
}

// Checks shared by Print-Job / Validate-Job / Create-Job. Returns an IPP status.
static int check_job_request(const ipp_request_t *req, ipp_out_t *unsup, const airprint_config_t *cfg,
                             const char **message)
{
    char fmt[64];
    document_format(req, fmt);
    if (!format_supported(cfg, fmt)) {
        ipp_out_str(unsup, IPP_TAG_MIMETYPE, "document-format", fmt);
        return IPP_DOCUMENT_FORMAT_NOT_SUPPORTED;
    }
    char comp[16];
    ipp_attr_str(ipp_find(req, IPP_TAG_OPERATION, "compression"), comp, sizeof(comp));
    if (comp[0] && strcmp(comp, "none") != 0) {
        ipp_out_str(unsup, IPP_TAG_KEYWORD, "compression", comp);
        return IPP_COMPRESSION_NOT_SUPPORTED;
    }
    int tpl = check_job_template(req, cfg, unsup);
    if (tpl == IPP_ATTRIBUTES_NOT_SUPPORTED) {
        if (message) *message = "The printer cannot honour every job attribute in this request";
        return IPP_ATTRIBUTES_NOT_SUPPORTED;
    }
    return tpl;
}

// True when id is one of the values of the 1setOf integer attribute at idx.
static bool attr_id_listed(const ipp_request_t *req, int idx, int id)
{
    for (int i = idx; i < req->nattrs && (i == idx || req->attrs[i].name_len == 0); i++)
        if (ipp_attr_int(&req->attrs[i], -1) == id)
            return true;
    return false;
}

static bool attr_bool(const ipp_attr_t *a, bool def)
{
    return a && a->tag == IPP_TAG_BOOLEAN && a->value_len == 1 ? a->value[0] != 0 : def;
}

// Client address as a string, for job-originating-host-name.
static void peer_host(const conn_t *c, char *out, size_t n)
{
    out[0] = 0;
    if (c->peer.ss_family == AF_INET) {
        const struct sockaddr_in *s = (const struct sockaddr_in *)&c->peer;
        if (!inet_ntop(AF_INET, &s->sin_addr, out, n))
            out[0] = 0;
    } else if (c->peer.ss_family == AF_INET6) {
        const struct sockaddr_in6 *s = (const struct sockaddr_in6 *)&c->peer;
        if (!inet_ntop(AF_INET6, &s->sin6_addr, out, n))
            out[0] = 0;
    }
}

// ===========================================================================
// subscription operations

static void sub_attrs(ipp_out_t *o, const conn_t *c, const sub_t *s)
{
    char uri[160], path[48];
    queue_path(path, sizeof(path), s->queue, 0);
    uri_for(c, uri, sizeof(uri), "ipp", path);
    ipp_out_int(o, IPP_TAG_INTEGER, "notify-subscription-id", s->id);
    ipp_out_int(o, IPP_TAG_INTEGER, "notify-lease-duration", s->lease);
    if (s->expires)
        ipp_out_int(o, IPP_TAG_INTEGER, "notify-lease-expiration-time", (int32_t)s->expires);
    ipp_out_str(o, IPP_TAG_URI, "notify-recipient-uri", s->recipient);
    ipp_out_str(o, IPP_TAG_KEYWORD, "notify-pull-method", "ippget");
    bool first = true;
    for (size_t i = 0; i < N_EVENTS; i++)
        if (s->events & s_events[i].bit) {
            ipp_out_str(o, IPP_TAG_KEYWORD, first ? "notify-events" : NULL, s_events[i].name);
            first = false;
        }
    if (first)
        ipp_out_raw(o, IPP_TAG_NOVALUE, "notify-events", NULL, 0);
    ipp_out_str(o, IPP_TAG_NAME, "notify-subscriber-user-name", s->owner[0] ? s->owner : "anonymous");
    ipp_out_str(o, IPP_TAG_URI, "printer-uri", uri);
    if (s->job_id)
        ipp_out_int(o, IPP_TAG_INTEGER, "job-id", s->job_id);
}

// Index range of the subscription group that starts at `start`.
static void group_span(const ipp_request_t *req, int start, int *end)
{
    int i = start;
    while (i < req->nattrs && req->attrs[i].group == IPP_TAG_SUBSCRIPTION &&
           (i == start || !req->attrs[i].group_start))
        i++;
    *end = i;
}

static int group_find(const ipp_request_t *req, int start, int end, const char *name)
{
    size_t n = strlen(name);
    for (int i = start; i < end; i++)
        if (req->attrs[i].name_len == n && !memcmp(req->attrs[i].name, name, n))
            return i;
    return -1;
}

static void sub_fail(ipp_out_t *body, int code, const char *recipient)
{
    ipp_out_group(body, IPP_TAG_SUBSCRIPTION);
    ipp_out_int(body, IPP_TAG_ENUM, "notify-status-code", code);
    if (recipient && recipient[0])
        ipp_out_str(body, IPP_TAG_URI, "notify-recipient-uri", recipient);
}

static int handle_subscription_op(const ipp_request_t *req, conn_t *c, const airprint_config_t *cfg,
                                  uint32_t queue, uint16_t op, ipp_out_t *body, ipp_out_t *unsup,
                                  ipp_out_t *op_extra, const char **message)
{
    char user[32];
    ipp_attr_str(ipp_find(req, IPP_TAG_OPERATION, "requesting-user-name"), user, sizeof(user));

    if (op == IPP_OP_CREATE_PRINTER_SUBSCRIPTIONS || op == IPP_OP_CREATE_JOB_SUBSCRIPTIONS) {
        int op_job = op == IPP_OP_CREATE_JOB_SUBSCRIPTIONS
                         ? ipp_attr_int(ipp_find(req, IPP_TAG_OPERATION, "job-id"), 0) : 0;
        if (op == IPP_OP_CREATE_JOB_SUBSCRIPTIONS && !op_job) {
            *message = "Missing job-id attribute";
            return IPP_BAD_REQUEST;
        }
        bool any = false;
        for (int i = 0; i < req->nattrs; ) {
            if (req->attrs[i].group != IPP_TAG_SUBSCRIPTION || !req->attrs[i].group_start) {
                i++;
                continue;
            }
            any = true;
            int end;
            group_span(req, i, &end);

            uint32_t mask = 0;
            bool bad_event = false;
            int ei = group_find(req, i, end, "notify-events");
            for (int v = ei; ei >= 0 && v < end && (v == ei || req->attrs[v].name_len == 0); v++) {
                char ev[48];
                ipp_attr_str(&req->attrs[v], ev, sizeof(ev));
                uint32_t bit = event_bit(ev);
                if (!bit) {
                    ipp_out_str(unsup, IPP_TAG_KEYWORD, "notify-events", ev);
                    bad_event = true;
                }
                mask |= bit;
            }

            char recipient[128] = "", pull[32] = "";
            int ri = group_find(req, i, end, "notify-recipient-uri");
            if (ri >= 0)
                ipp_attr_str(&req->attrs[ri], recipient, sizeof(recipient));
            int pi = group_find(req, i, end, "notify-pull-method");
            if (pi >= 0)
                ipp_attr_str(&req->attrs[pi], pull, sizeof(pull));
            int li = group_find(req, i, end, "notify-lease-duration");
            int lease = li >= 0 ? ipp_attr_int(&req->attrs[li], 0) : 0;
            int ji = group_find(req, i, end, "notify-job-id");
            int job_id = ji >= 0 ? ipp_attr_int(&req->attrs[ji], 0) : op_job;
            int udi = group_find(req, i, end, "notify-user-data");
            int ci = group_find(req, i, end, "notify-charset");
            int ni = group_find(req, i, end, "notify-natural-language");

            if (ci >= 0) {
                char cs[32];
                ipp_attr_str(&req->attrs[ci], cs, sizeof(cs));
                if (strcmp(cs, "us-ascii") && strcmp(cs, "utf-8")) {
                    *message = "Character set not supported";
                    return IPP_CHARSET_NOT_SUPPORTED;
                }
            }
            if (ni >= 0) {
                char lang[32];
                ipp_attr_str(&req->attrs[ni], lang, sizeof(lang));
                if (strcmp(lang, "en")) {
                    *message = "Language not supported";
                    return IPP_CHARSET_NOT_SUPPORTED;
                }
            }
            if (udi >= 0 && req->attrs[udi].value_len > NOTIFY_USER_DATA_MAX) {
                *message = "The notify-user-data value is too large";
                return IPP_REQUEST_VALUE_TOO_LONG;
            }
            if (pull[0] && strcmp(pull, "ippget")) {
                sub_fail(body, IPP_ATTRIBUTES_NOT_SUPPORTED, recipient);
                *message = "Bad notify-pull-method";
                return IPP_NOT_POSSIBLE;
            }
            if (bad_event) {
                *message = "Unsupported notify-events value";
                return IPP_ATTRIBUTES_NOT_SUPPORTED;
            }
            if (!mask) {
                *message = "No notify-events specified";
                return IPP_BAD_REQUEST;
            }

            pthread_mutex_lock(&s_lock);
            subs_expire();
            if (job_id && !queue_job_find(job_id, queue)) {
                pthread_mutex_unlock(&s_lock);
                *message = "The job does not exist";
                return IPP_NOT_FOUND;
            }
            sub_t *s = NULL;
            for (int k = 0; k < MAX_SUBS; k++)
                if (!s_subs[k].used) {
                    s = &s_subs[k];
                    break;
                }
            if (!s) {
                pthread_mutex_unlock(&s_lock);
                *message = "Too many subscriptions";
                return IPP_BUSY;
            }
            memset(s, 0, sizeof(*s));
            s->used = true;
            s->id = s_next_sub_id++;
            s->queue = queue;
            s->job_id = job_id;
            snprintf(s->owner, sizeof(s->owner), "%s", user);
            if (recipient[0]) {
                snprintf(s->recipient, sizeof(s->recipient), "%s", recipient);
            } else {
                char path[48], puri[160];
                queue_path(path, sizeof(path), queue, 0);
                uri_for(c, puri, sizeof(puri), "ipp", path);
                snprintf(s->recipient, sizeof(s->recipient), "%s", puri);
            }
            if (udi >= 0) {
                s->user_data_len = req->attrs[udi].value_len;
                memcpy(s->user_data, req->attrs[udi].value, (size_t)s->user_data_len);
            }
            s->events = mask;
            s->lease = lease;
            s->expires = lease > 0 ? (time_t)printer_uptime() + lease : 0;
            s->next_seq = 1;
            ipp_out_group(body, IPP_TAG_SUBSCRIPTION);
            sub_attrs(body, c, s);
            ipp_out_int(body, IPP_TAG_ENUM, "notify-status-code", IPP_OK);
            pthread_mutex_unlock(&s_lock);
            i = end;
        }
        if (!any) {
            *message = "No subscription attributes in request";
            return IPP_BAD_REQUEST;
        }
        return IPP_OK;
    }

    if (op == IPP_OP_GET_SUBSCRIPTION_ATTRIBUTES || op == IPP_OP_RENEW_SUBSCRIPTION ||
        op == IPP_OP_CANCEL_SUBSCRIPTION) {
        int id = ipp_attr_int(ipp_find(req, IPP_TAG_OPERATION, "notify-subscription-id"), 0);
        if (!id) {
            *message = "Missing notify-subscription-id attribute";
            return IPP_BAD_REQUEST;
        }
        pthread_mutex_lock(&s_lock);
        subs_expire();
        sub_t *s = sub_find(id);
        if (!s) {
            pthread_mutex_unlock(&s_lock);
            *message = "The subscription does not exist";
            return IPP_NOT_FOUND;
        }
        if (op == IPP_OP_CANCEL_SUBSCRIPTION) {
            s->used = false;
        } else {
            if (op == IPP_OP_RENEW_SUBSCRIPTION) {
                int li = ipp_find_index(req, IPP_TAG_OPERATION, "notify-lease-duration");
                if (li < 0) {
                    pthread_mutex_unlock(&s_lock);
                    *message = "Missing notify-lease-duration attribute";
                    return IPP_BAD_REQUEST;
                }
                s->lease = ipp_attr_int(&req->attrs[li], 0);
                s->expires = s->lease > 0 ? (time_t)printer_uptime() + s->lease : 0;
            }
            ipp_out_group(body, IPP_TAG_SUBSCRIPTION);
            sub_attrs(body, c, s);
        }
        pthread_mutex_unlock(&s_lock);
        return IPP_OK;
    }

    if (op == IPP_OP_GET_SUBSCRIPTIONS) {
        int job_filter = ipp_attr_int(ipp_find(req, IPP_TAG_OPERATION, "job-id"), 0);
        int limit = ipp_attr_int(ipp_find(req, IPP_TAG_OPERATION, "limit"), 0);
        pthread_mutex_lock(&s_lock);
        subs_expire();
        int sent = 0;
        for (int k = 0; k < MAX_SUBS; k++) {
            sub_t *s = &s_subs[k];
            if (!s->used || s->queue != queue)
                continue;
            if (job_filter && s->job_id != job_filter)
                continue;
            if (user[0] && strcmp(s->owner, user))
                continue;
            if (limit > 0 && sent >= limit)
                break;
            ipp_out_group(body, IPP_TAG_SUBSCRIPTION);
            sub_attrs(body, c, s);
            sent++;
        }
        pthread_mutex_unlock(&s_lock);
        return IPP_OK;
    }

    // Get-Notifications: ippget pull
    int ids = ipp_find_index(req, IPP_TAG_OPERATION, "notify-subscription-ids");
    if (ids < 0) {
        *message = "Missing notify-subscription-ids attribute";
        return IPP_BAD_REQUEST;
    }
    int seqs = ipp_find_index(req, IPP_TAG_OPERATION, "notify-sequence-numbers");
    airprint_status_t pst;
    get_status_for(cfg, &pst);

    pthread_mutex_lock(&s_lock);
    subs_expire();
    notify_printer_state(&pst, queue);
    for (int v = ids; v < req->nattrs && (v == ids || req->attrs[v].name_len == 0); v++) {
        if (!sub_find(ipp_attr_int(&req->attrs[v], 0))) {
            pthread_mutex_unlock(&s_lock);
            *message = "The subscription does not exist";
            return IPP_NOT_FOUND;
        }
    }
    int interval = 60, nth = 0;
    for (int v = ids; v < req->nattrs && (v == ids || req->attrs[v].name_len == 0); v++, nth++) {
        sub_t *s = sub_find(ipp_attr_int(&req->attrs[v], 0));
        if (!s)
            continue;
        int min_seq = 1;
        int sv = seqs >= 0 ? seqs + nth : -1;
        if (sv >= 0 && sv < req->nattrs && (sv == seqs || req->attrs[sv].name_len == 0))
            min_seq = ipp_attr_int(&req->attrs[sv], 1);
        if (s->job_id) {
            job_t *j = job_find(s->job_id);
            if (j && j->state >= JOB_CANCELED)
                interval = 0;
            else if (j && j->state == JOB_PROCESSING && interval > 10)
                interval = 10;
        } else if (s_active && s_active->queue == s->queue && s_active->state == JOB_PROCESSING) {
            if (interval > 30)
                interval = 30;
        }
        for (int e = 0; e < s->nev; e++) {
            notify_event_t *ev = &s->ev[e];
            if (ev->seq < min_seq)
                continue;
            char path[48], puri[160];
            queue_path(path, sizeof(path), s->queue, 0);
            uri_for(c, puri, sizeof(puri), "ipp", path);
            ipp_out_group(body, IPP_TAG_EVENT_NOTIFICATION);
            ipp_out_int(body, IPP_TAG_INTEGER, "notify-subscription-id", s->id);
            ipp_out_str(body, IPP_TAG_URI, "notify-recipient-uri", s->recipient);
            ipp_out_int(body, IPP_TAG_INTEGER, "notify-sequence-number", ev->seq);
            ipp_out_str(body, IPP_TAG_KEYWORD, "notify-subscribed-event", event_name(ev->event));
            ipp_out_str(body, IPP_TAG_TEXT, "notify-text", ev->text);
            ipp_out_str(body, IPP_TAG_URI, "notify-printer-uri", puri);
            if (s->user_data_len)
                ipp_out_raw(body, IPP_TAG_STRING, "notify-user-data", s->user_data, (size_t)s->user_data_len);
            if (ev->job_id) {
                ipp_out_int(body, IPP_TAG_INTEGER, "notify-job-id", ev->job_id);
                ipp_out_int(body, IPP_TAG_ENUM, "job-state", ev->state);
                ipp_out_str(body, IPP_TAG_KEYWORD, "job-state-reasons", ev->reason);
            } else {
                ipp_out_int(body, IPP_TAG_ENUM, "printer-state", ev->state);
                ipp_out_str(body, IPP_TAG_KEYWORD, "printer-state-reasons", ev->reason);
            }
        }
    }
    pthread_mutex_unlock(&s_lock);
    ipp_out_int(op_extra, IPP_TAG_INTEGER, "printer-up-time", printer_uptime());
    if (interval > 0)
        ipp_out_int(op_extra, IPP_TAG_INTEGER, "notify-get-interval", interval);
    return interval > 0 ? IPP_OK : IPP_OK_EVENTS_COMPLETE;
}

static void handle_ipp(conn_t *c)
{
    uint32_t queue, path_job;
    airprint_queue_t extra;
    const airprint_config_t *cfg = s_cfg;
    if (!parse_queue_path(c->path, &queue, &path_job) ||
        (queue && (!s_cfg->get_queue || !s_cfg->queue_open || !s_cfg->get_queue(s_cfg->ctx, queue, &extra)))) {
        c->keep_alive = false;
        send_http(c, "404 Not Found", "text/plain", "unknown print queue", 19);
        return;
    }
    if (queue) {
        if (strcmp(c->content_type, "application/ipp")) {
            c->keep_alive = false;
            send_http(c, "415 Unsupported Media Type", "text/plain", "", 0);
            return;
        }
        cfg = &extra.cfg;
    }
    ipp_request_t *req = calloc(1, sizeof(*req));
    ipp_out_t out, unsup, op_extra;
    ipp_out_init(&out);
    ipp_out_init(&unsup);
    ipp_out_init(&op_extra);
    if (!req) {
        c->keep_alive = false;
        send_http(c, "500 Internal Server Error", "text/plain", "", 0);
        return;
    }
    int status = ipp_request_read(req, body_read_exact, c);
    // Answer in the client's own version, like cupsd; 1.1 is the fallback for a
    // version we could not parse at all.
    uint8_t major = req->major == 1 || req->major == 2 ? req->major : 1;
    uint8_t minor = req->major == 1 || req->major == 2 ? req->minor : 1;
    if (status == IPP_BAD_REQUEST || status == IPP_INTERNAL_ERROR) {
        c->keep_alive = false;
        ipp_request_free(req);
        free(req);
        send_http(c, "400 Bad Request", "text/plain", "", 0);
        return;
    }

    const uint16_t operation = req->op;
    const uint32_t request_id = req->request_id;
    // RFC 8011 4.1.x: request-id != 0, charset and language first, printer-uri present
    if (status == 0) {
        const ipp_attr_t *a0 = req->nattrs > 0 ? &req->attrs[0] : NULL;
        const ipp_attr_t *a1 = req->nattrs > 1 ? &req->attrs[1] : NULL;
        if (req->request_id == 0)
            status = IPP_BAD_REQUEST;
        else if (!a0 || a0->group != IPP_TAG_OPERATION || a0->tag != IPP_TAG_CHARSET ||
                 a0->name_len != 18 || memcmp(a0->name, "attributes-charset", 18) != 0)
            status = IPP_BAD_REQUEST;
        else if (!a1 || a1->group != IPP_TAG_OPERATION || a1->tag != IPP_TAG_LANGUAGE ||
                 a1->name_len != 27 || memcmp(a1->name, "attributes-natural-language", 27) != 0)
            status = IPP_BAD_REQUEST;
        else if (!ipp_find(req, IPP_TAG_OPERATION, "printer-uri") && !ipp_find(req, IPP_TAG_OPERATION, "job-uri"))
            status = IPP_BAD_REQUEST;
    }

    char fmt[64];
    document_format(req, fmt);
    LOGI("IPP request op=0x%04x path=%s format=%s content-type=%s",
         req->op, c->path, fmt[0] ? fmt : "(default)", c->content_type[0] ? c->content_type : "(none)");
    ipp_out_t body;     // operation results (job / printer groups)
    ipp_out_init(&body);
    const char *message = NULL;
    job_t *handoff = NULL;

    if (status == 0) {
        airprint_status_t st;
        filter_t f;
        filter_init(&f, req);
        char host[64];
        peer_host(c, host, sizeof(host));
        int job_id = ipp_attr_int(ipp_find(req, IPP_TAG_OPERATION, "job-id"), 0);
        const ipp_attr_t *puri = ipp_find(req, IPP_TAG_OPERATION, "printer-uri");
        const ipp_attr_t *juri_attr = ipp_find(req, IPP_TAG_OPERATION, "job-uri");
        // Never route a URI naming an explicit queue to the default printer.
        if (!queue && (uri_names_explicit_queue(puri) || uri_names_explicit_queue(juri_attr))) {
            status = IPP_NOT_FOUND;
            goto respond;
        }
        if (queue) {
            uint32_t uri_job = 0, tmp;
            if ((puri && (!explicit_uri_matches(puri, queue, &tmp) || tmp)) ||
                (juri_attr && (!explicit_uri_matches(juri_attr, queue, &uri_job) || !uri_job)) ||
                (job_id && uri_job && (uint32_t)job_id != uri_job)) {
                status = IPP_NOT_FOUND;
                goto respond;
            }
            if (!job_id) job_id = (int)uri_job;
            if ((path_job && path_job != (uint32_t)job_id) ||
                ((req->op == IPP_OP_PRINT_JOB || req->op == IPP_OP_CREATE_JOB) && (!puri || juri_attr || path_job))) {
                status = IPP_BAD_REQUEST;
                goto respond;
            }
        } else if (!job_id) {      // legacy job-uri form
            char juri[160];
            ipp_attr_str(ipp_find(req, IPP_TAG_OPERATION, "job-uri"), juri, sizeof(juri));
            const char *slash = strrchr(juri, '/');
            if (slash)
                job_id = atoi(slash + 1);
        }
        job_t *j = NULL;

        switch (req->op) {
        case IPP_OP_GET_PRINTER_ATTRIBUTES:
            pthread_mutex_lock(&s_lock);
            ipp_out_group(&body, IPP_TAG_PRINTER);
            add_printer_attrs(&body, c, &f, cfg, queue);
            pthread_mutex_unlock(&s_lock);
            break;

        case IPP_OP_VALIDATE_JOB:
            status = check_job_request(req, &unsup, cfg, &message);
            break;

        case IPP_OP_PRINT_JOB:
        case IPP_OP_CREATE_JOB: {
            int tpl_status = check_job_request(req, &unsup, cfg, &message);
            status = tpl_status;
            if (status >= IPP_BAD_REQUEST)
                break;
            uint32_t grant = !queue && !c->web_listener && cfg->system_route ? cfg->system_route(c) : 0;
            if (grant == UINT32_MAX) {
                status = IPP_NOT_ACCEPTING_JOBS;
                message = "Authorize system printing in OnePrint";
                break;
            }
            get_status_for(cfg, &st);
            if (!st.connected) {
                status = IPP_NOT_ACCEPTING_JOBS;
                message = "Printer not connected";
                break;
            }
            pthread_mutex_lock(&s_lock);
            expire_pending();
            // Only a fully spooled document can have a successor. Streaming
            // raster jobs still own their connection and run synchronously.
            bool can_queue = s_active && s_active->buffered && !s_waiting &&
                             pdf_enabled(cfg) && !strcmp(fmt, "application/pdf");
            if (!can_queue && (s_active || (st.busy && !cfg->job_wait_open))) {
                pthread_mutex_unlock(&s_lock);
                status = IPP_BUSY;
                message = "Printer is busy";
                break;
            }
            j = job_create(req, queue, host);
            j->render_dpi = requested_dpi(cfg->driver, ipp_find(req, IPP_TAG_JOB, "printer-resolution"));
            if (!j->render_dpi)
                j->render_dpi = printer_driver_default_dpi(cfg->driver);
            j->system_serial = grant;
            j->opening = req->op == IPP_OP_PRINT_JOB;
            if (j->opening) s_print_pending = true;
            snprintf(j->format, sizeof(j->format), "%s", fmt[0] ? fmt : "application/octet-stream");
            pthread_mutex_unlock(&s_lock);
            if (req->op == IPP_OP_PRINT_JOB) {
                status = print_document(c, j, cfg, &message, &handoff, &req);
                if (status == IPP_OK && tpl_status == IPP_OK_IGNORED)
                    status = IPP_OK_IGNORED;
            }
            pthread_mutex_lock(&s_lock);
            ipp_out_group(&body, IPP_TAG_JOB);
            add_job_attrs(&body, c, j, NULL);
            pthread_mutex_unlock(&s_lock);
            break;
        }

        case IPP_OP_SEND_DOCUMENT:
            pthread_mutex_lock(&s_lock);
            j = queue_job_find(job_id, queue);
            if (!ipp_find(req, IPP_TAG_OPERATION, "last-document")) {
                status = IPP_BAD_REQUEST;
                message = "Missing last-document";
                j = NULL;
            } else if (!j) {
                status = IPP_NOT_FOUND;
            } else if (j->state != JOB_PENDING || j->opening) {
                status = IPP_NOT_POSSIBLE;
                message = "Job does not accept documents";
            } else if ((s_waiting == j && fmt[0] && strcmp(fmt, "application/pdf")) ||
                       !format_supported(cfg, fmt)) {
                status = IPP_DOCUMENT_FORMAT_NOT_SUPPORTED;
            } else if (fmt[0]) {
                snprintf(j->format, sizeof(j->format), "%s", fmt);
            }
            if (status == IPP_OK) {
                j->opening = true;
                s_print_pending = true;
            }
            pthread_mutex_unlock(&s_lock);
            if (status == IPP_OK)
                status = print_document(c, j, cfg, &message, &handoff, &req);
            if (j) {
                pthread_mutex_lock(&s_lock);
                ipp_out_group(&body, IPP_TAG_JOB);
                add_job_attrs(&body, c, j, NULL);
                pthread_mutex_unlock(&s_lock);
            }
            break;

        case IPP_OP_CLOSE_JOB:
            pthread_mutex_lock(&s_lock);
            j = queue_job_find(job_id, queue);
            if (!j)
                status = IPP_NOT_FOUND;
            else if (j->state == JOB_PENDING && !j->opening)
                job_finish(j, JOB_COMPLETED);   // no document: nothing to print
            pthread_mutex_unlock(&s_lock);
            break;

        case IPP_OP_CANCEL_JOB:
        case IPP_OP_CANCEL_MY_JOBS:
            pthread_mutex_lock(&s_lock);
            char cancel_user[32];
            ipp_attr_str(ipp_find(req, IPP_TAG_OPERATION, "requesting-user-name"), cancel_user, sizeof(cancel_user));
            job_t *targets[] = {
                req->op == IPP_OP_CANCEL_JOB ? queue_job_find(job_id, queue) : s_active,
                req->op == IPP_OP_CANCEL_MY_JOBS ? s_waiting : NULL,
            };
            if (req->op == IPP_OP_CANCEL_JOB && !targets[0]) status = IPP_NOT_FOUND;
            for (int i = 0; i < 2; ++i) {
                j = targets[i];
                if (!j || j->queue != queue) continue;
                if (req->op == IPP_OP_CANCEL_MY_JOBS && strcmp(j->user, cancel_user)) continue;
                if (job_done(j) || j->closing) {
                    if (req->op == IPP_OP_CANCEL_JOB) status = IPP_NOT_POSSIBLE;
                    continue;
                }
                j->cancel = true;
                if (j->state == JOB_PENDING) {
                    if (!j->opening) job_finish(j, JOB_CANCELED);
                    else pthread_cond_broadcast(&s_ready);
                } else if (!j->system_serial && cfg->job_cancel) {
                    cfg->job_cancel(cfg->ctx);
                }
                LOGI("job %d: cancel requested", j->id);
            }
            pthread_mutex_unlock(&s_lock);
            break;

        case IPP_OP_GET_JOB_ATTRIBUTES:
            pthread_mutex_lock(&s_lock);
            j = queue_job_find(job_id, queue);
            if (!j) {
                status = IPP_NOT_FOUND;
            } else {
                ipp_out_group(&body, IPP_TAG_JOB);
                add_job_attrs(&body, c, j, &f);
            }
            pthread_mutex_unlock(&s_lock);
            break;

        case IPP_OP_GET_JOBS: {
            char which[24], user[32];
            ipp_attr_str(ipp_find(req, IPP_TAG_OPERATION, "which-jobs"), which, sizeof(which));
            ipp_attr_str(ipp_find(req, IPP_TAG_OPERATION, "requesting-user-name"), user, sizeof(user));
            int ids = ipp_find_index(req, IPP_TAG_OPERATION, "job-ids");
            const ipp_attr_t *limit_attr = ipp_find(req, IPP_TAG_OPERATION, "limit");
            int limit = ipp_attr_int(limit_attr, 0);
            int first_id = ipp_attr_int(ipp_find(req, IPP_TAG_OPERATION, "first-job-id"), 0);
            bool my_jobs = attr_bool(ipp_find(req, IPP_TAG_OPERATION, "my-jobs"), false);
            // cupsd rejects which-jobs and limit together with job-ids.
            if (ids >= 0 && (which[0] || limit_attr)) {
                status = IPP_CONFLICTING_ATTRIBUTES;
                message = which[0] ? "which-jobs cannot be used with job-ids"
                                   : "limit cannot be used with job-ids";
                break;
            }
            if (my_jobs && !user[0]) {
                status = IPP_BAD_REQUEST;
                message = "Missing requesting-user-name attribute";
                break;
            }
            if (which[0] && strcmp(which, "completed") && strcmp(which, "not-completed") && strcmp(which, "all")) {
                ipp_out_str(&unsup, IPP_TAG_KEYWORD, "which-jobs", which);
                status = IPP_ATTRIBUTES_NOT_SUPPORTED;
                message = "Unsupported which-jobs value";
                break;
            }
            bool completed = !strcmp(which, "completed"), all = !strcmp(which, "all");
            bool minimal = f.idx < 0;   // RFC 8011: default is job-id + job-uri only
            int sent = 0;
            pthread_mutex_lock(&s_lock);
            for (job_t *jj = job_before(s_next_id); jj; jj = job_before(jj->id)) {
                if (jj->queue != queue)
                    continue;
                if (ids >= 0 ? !attr_id_listed(req, ids, jj->id) : (!all && job_done(jj) != completed))
                    continue;
                if ((first_id && jj->id < first_id) || (my_jobs && strcmp(jj->user, user)))
                    continue;
                if (limit > 0 && sent >= limit)
                    break;
                ipp_out_group(&body, IPP_TAG_JOB);
                if (minimal) {
                    char juri[160], path[48];
                    ipp_out_int(&body, IPP_TAG_INTEGER, "job-id", jj->id);
                    queue_path(path, sizeof(path), jj->queue, jj->id);
                    uri_for(c, juri, sizeof(juri), "ipp", path);
                    ipp_out_str(&body, IPP_TAG_URI, "job-uri", juri);
                } else {
                    add_job_attrs(&body, c, jj, &f);
                }
                sent++;
            }
            pthread_mutex_unlock(&s_lock);
            break;
        }

        case IPP_OP_IDENTIFY_PRINTER:
            if (cfg->identify)
                cfg->identify(cfg->ctx);
            break;

        case IPP_OP_CREATE_PRINTER_SUBSCRIPTIONS:
        case IPP_OP_CREATE_JOB_SUBSCRIPTIONS:
        case IPP_OP_GET_SUBSCRIPTION_ATTRIBUTES:
        case IPP_OP_GET_SUBSCRIPTIONS:
        case IPP_OP_RENEW_SUBSCRIPTION:
        case IPP_OP_CANCEL_SUBSCRIPTION:
        case IPP_OP_GET_NOTIFICATIONS:
            status = handle_subscription_op(req, c, cfg, queue, req->op, &body, &unsup, &op_extra, &message);
            break;

        default:
            status = IPP_OPERATION_NOT_SUPPORTED;
            break;
        }
    }

    if (c->body_too_large) {
        // Like cupsd: the rest of the body is never read and the connection goes.
        c->keep_alive = false;
        ipp_out_free(&out);
        ipp_out_free(&unsup);
        ipp_out_free(&op_extra);
        ipp_out_free(&body);
        if (req) ipp_request_free(req);
        free(req);
        send_http(c, "413 Payload Too Large", "text/plain", "document too large", 19);
        return;
    }

respond:
    // response: operation group (+ unsupported group) + results
    ipp_out_header(&out, major, minor, (uint16_t)status, request_id);
    ipp_out_group(&out, IPP_TAG_OPERATION);
    ipp_out_str(&out, IPP_TAG_CHARSET, "attributes-charset", "utf-8");
    ipp_out_str(&out, IPP_TAG_LANGUAGE, "attributes-natural-language", "en");
    if (message)
        ipp_out_str(&out, IPP_TAG_TEXT, "status-message", message);
    if (op_extra.len)
        ipp_out_append(&out, &op_extra);
    if (unsup.len) {
        ipp_out_group(&out, IPP_TAG_UNSUPPORTED_GROUP);
        ipp_out_append(&out, &unsup);
    }
    ipp_out_append(&out, &body);
    ipp_out_end(&out);

    // document data the operation did not consume (e.g. a rejected Print-Job)
    drain_body(c);
    bool replied = false;
    if (out.oom || body.oom)
        send_http(c, "500 Internal Server Error", "text/plain", "", 0);
    else
        replied = send_http(c, "200 OK", "application/ipp", out.buf, out.len);
    if (handoff) {
        pthread_mutex_lock(&s_lock);
        handoff->reply_failed = !replied;
        handoff->reply_pending = false;
        LOGI("job %d: IPP pending response %s", handoff->id, replied ? "written" : "failed");
        pthread_cond_broadcast(&s_ready);
        pthread_mutex_unlock(&s_lock);
    }
    if (operation != IPP_OP_GET_PRINTER_ATTRIBUTES && operation != IPP_OP_GET_JOB_ATTRIBUTES)
        LOGI("IPP op 0x%04x -> status 0x%04x", operation, status);
    ipp_out_free(&out);
    ipp_out_free(&unsup);
    ipp_out_free(&op_extra);
    ipp_out_free(&body);
    if (req) ipp_request_free(req);
    free(req);
}

// ===========================================================================
// live state for the web UI (events.h)

static const char *job_state_name(int state)
{
    switch (state) {
    case JOB_PENDING: return "pending";
    case JOB_HELD: return "held";
    case JOB_PROCESSING: return "processing";
    case JOB_CANCELED: return "canceled";
    case JOB_ABORTED: return "aborted";
    case JOB_COMPLETED: return "completed";
    default: return "unknown";
    }
}

#define STATUS_REFRESH_S 2      // the printer status costs a USB control transfer

static void get_status_cached(airprint_status_t *st)
{
    static pthread_mutex_t cache_lock = PTHREAD_MUTEX_INITIALIZER;
    static airprint_status_t cached;
    static time_t cached_at;
    time_t now = time(NULL);
    pthread_mutex_lock(&cache_lock);
    if (!cached_at || now - cached_at >= STATUS_REFRESH_S || now < cached_at) {
        get_status_for(s_cfg, &cached);
        cached_at = now;
    }
    *st = cached;
    pthread_mutex_unlock(&cache_lock);
}

bool airprint_recent_failure(unsigned seconds)
{
    pthread_mutex_lock(&s_lock);
    const job_t *job = s_next_id > 1 ? job_find(s_next_id - 1) : NULL;
    time_t now = time(NULL);
    bool failed = job && job->state == JOB_ABORTED && now >= job->completed &&
                  now - job->completed < (time_t)seconds;
    pthread_mutex_unlock(&s_lock);
    return failed;
}

int airprint_get_activity(airprint_activity_t *a)
{
    memset(a, 0, sizeof(*a));
    if (!s_cfg)
        return -1;
    get_status_cached(&a->status);
    pthread_mutex_lock(&s_lock);
    expire_pending();
    a->state = printer_state(&a->status);
    const job_t *j = s_active;
    if (!j && s_next_id > 1)
        j = job_find(s_next_id - 1);
    if (j) {
        a->job.id = j->id;
        snprintf(a->job.name, sizeof(a->job.name), "%s", j->name[0] ? j->name : "Untitled");
        a->job.state = job_state_name(j->state);
        a->job.pages = j->impressions;
        int line = j->line, height = j->height;
        a->job.percent = j->state == JOB_PROCESSING && height > 0 ? (int)(100LL * line / height) : -1;
        time_t now = time(NULL);
        a->job.ended_ago = !job_done(j) ? -1 : now >= j->completed ? (long)(now - j->completed) : 0;
    }
    pthread_mutex_unlock(&s_lock);
    return 0;
}

int airprint_status_json(void *ctx, char *buf, size_t n)
{
    airprint_status_t st;
    get_status_cached(&st);
    size_t p = 0;
#define PUT(...) do { if (p < n) p += (size_t)snprintf(buf + p, n - p, __VA_ARGS__); } while (0)
#define STR(s) (p = events_json_str(buf, p, n, (s)))
    PUT("{\"name\":");
    STR(s_cfg->name);
    PUT(",\"model\":");
    STR(s_cfg->make_model);
    pthread_mutex_lock(&s_lock);
    expire_pending();
    int state = printer_state(&st);
    PUT(",\"connected\":%s,\"state\":\"%s\",\"message\":", st.connected ? "true" : "false",
        state == 5 ? "stopped" : state == 4 ? "processing" : "idle");
    STR(st.message[0] ? st.message : st.connected ? "Ready" : "Printer not connected");
    PUT(",\"reasons\":[");
    for (int i = 0; i < st.nreasons; i++) {
        PUT(i ? "," : "");
        STR(st.reasons[i]);
    }
    PUT("],\"supplies\":[");
    for (int i = 0; i < st.nsupplies; i++) {
        PUT("%s{\"name\":", i ? "," : "");
        STR(st.supply[i].name);
        PUT(",\"color\":");
        STR(st.supply[i].color);
        PUT(",\"level\":%d}", st.supply[i].level);
    }
    PUT("],\"active\":%d,\"jobs\":[", s_active ? s_active->id : 0);
    int listed = 0;
    for (const job_t *j = job_before(s_next_id); j && listed < 6 && p < n; j = job_before(j->id)) {
        size_t before = p;
        if (listed == 5 && s_active && j->id > s_active->id)
            j = s_active;
        PUT("%s{\"id\":%d,\"queue\":%lu,\"name\":", listed++ ? "," : "", j->id, (unsigned long)j->queue);
        STR(j->name[0] ? j->name : "Untitled");
        PUT(",\"user\":");
        STR(j->user);
        // a time, not an age: the snapshot only changes when something happens
        PUT(",\"state\":\"%s\",\"reason\":\"%s\",\"pages\":%d,\"bytes\":%lld,\"time\":%lld,",
            job_state_name(j->state), job_reason(j), j->impressions, (long long)j->bytes,
            (long long)(j->completed ? j->completed : j->created));
        PUT("\"diagnostic\":{\"result\":\"%s\",\"raster_result\":%d,\"lines\":%d,\"height\":%d,\"width\":%d,\"dpi\":%d,\"body_remaining\":%lld,\"socket_errno\":%d,\"bytes_out\":%u,\"driver_end_ok\":%s,\"input_failed\":%s,\"write_failed\":%s}}",
            j->diagnostic ? j->diagnostic : "unavailable", j->raster_result, j->line, j->height, j->width, j->dpi,
            (long long)j->body_remaining, j->socket_errno, (unsigned)j->bytes_out,
            j->driver_end_ok ? "true" : "false", j->input_failed ? "true" : "false",
            j->write_failed ? "true" : "false");
        if (n - before < 3 || p > n - 3) {
            // Drop the partial record, preserving valid JSON and newer jobs.
            p = before;
            break;
        }
    }
    pthread_mutex_unlock(&s_lock);
    PUT("]}");
#undef PUT
#undef STR
    return p < n ? (int)p : -1;
}

// ===========================================================================
// web page

// The built-in status page is used when the workbench assets are absent.
// Escape dynamic names as text, without truncating a multi-byte character.
static void home_escape(char *out, const char *in, size_t limit)
{
    size_t i = 0;
    while (i < limit && in[i]) ++i;
    while (i != 0 && ((unsigned char)in[i] & 0xc0) == 0x80) --i;
    for (; i; --i, ++in) {
        const char *entity = *in == '&' ? "&amp;" : *in == '<' ? "&lt;" : *in == '>' ? "&gt;" : NULL;
        if (entity) {
            size_t n = strlen(entity);
            memcpy(out, entity, n);
            out += n;
        } else *out++ = *in;
    }
    *out = 0;
}

static const char *home_state(const airprint_status_t *st)
{
    if (!st->connected) return "未连接打印机";
    static const struct { const char *en, *zh; } labels[] = {
        {"Scanning", "正在扫描"}, {"Out of paper", "缺纸"}, {"Paper jam", "卡纸"},
        {"Cover open", "机盖未关"}, {"Ink low", "墨量不足"},
        {"Ink cartridge empty or missing", "墨盒已用尽或未安装"},
        {"Reconnect printer USB after scan timeout", "扫描超时，请拔插打印机 USB 线"},
        {"Dev mode: jobs are not printed", "开发模式：不向打印机发送作业"},
    };
    for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i)
        if (!strcmp(st->message, labels[i].en)) return labels[i].zh;
    return st->busy ? "设备忙" : "就绪";
}

static const char *home_job_state(int state)
{
    switch (state) {
    case JOB_PENDING: return "等待中";
    case JOB_HELD: return "已暂停";
    case JOB_PROCESSING: return "正在打印";
    case JOB_CANCELED: return "已取消";
    case JOB_ABORTED: return "失败";
    case JOB_COMPLETED: return "已完成";
    default: return "未知状态";
    }
}

static void handle_get(conn_t *c)
{
    if (!strcmp(c->path, "/icon.png")) {
        send_http(c, "200 OK", "image/png", ICON_PNG, sizeof(ICON_PNG));
        return;
    }
    if (strcmp(c->path, "/") != 0) {
        send_http(c, "404 Not Found", "text/plain", "not found", 9);
        return;
    }
    airprint_status_t st;
    get_status_for(s_cfg, &st);
    char *html = malloc(4096);
    if (!html) {
        send_http(c, "500 Internal Server Error", "text/plain", "", 0);
        return;
    }
    char name[64*5+1], model[64*5+1];
    home_escape(name, s_cfg->name, 64);
    home_escape(model, s_cfg->make_model, 64);
    int n = snprintf(html, 4096,
                     "<!doctype html><html lang=zh-CN><head><meta charset=utf-8><meta name=viewport "
                     "content='width=device-width'><title>%s</title><style>body{font-family:sans-serif;"
                     "max-width:40em;margin:2em auto;padding:0 1em}td{padding:.2em 1em .2em 0}</style></head>"
                     "<body><h1>%s</h1><p>%s &middot; %s</p>%s<table>",
                     name, name, model, home_state(&st),
                     s_cfg->home_html ? s_cfg->home_html : "");
    for (int i = 0; i < st.nsupplies && n < 3500; i++) {
        const char *supply = !strcmp(st.supply[i].name, "Black") ? "黑色墨盒" :
                             !strcmp(st.supply[i].name, "Color") ? "彩色墨盒" : "耗材";
        char level[24] = "未知";
        if (st.supply[i].level >= 0) snprintf(level, sizeof(level), "%d%%", st.supply[i].level);
        n += snprintf(html + n, 4096 - n, "<tr><td>%s</td><td>%s</td></tr>", supply, level);
    }
    n += snprintf(html + n, 4096 - n, "</table><h2>最近的打印作业</h2><table>");
    pthread_mutex_lock(&s_lock);
    for (int id = s_next_id - 1; id > 0 && id >= s_next_id - MAX_JOBS && n < 3750; id--) {
        job_t *j = job_find(id);
        if (j) {
            char job_name[40*5+1];
            home_escape(job_name, j->name[0] ? j->name : "未命名作业", 40);
            n += snprintf(html + n, 4096 - n, "<tr><td>#%d</td><td>%s</td><td>%s</td><td>%d 页</td></tr>",
                          j->id, job_name, home_job_state(j->state), j->impressions);
        }
    }
    pthread_mutex_unlock(&s_lock);
    n += snprintf(html + n, 4096 - n, "</table></body></html>");
    send_http(c, "200 OK", "text/html; charset=utf-8", html, n);
    free(html);
}

// ===========================================================================
// connections

static void *conn_thread(void *arg)
{
    conn_t *c = arg;
#ifdef ESP_PLATFORM
    int idle_s = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? IDLE_TIMEOUT_S : 8;
#else
    int idle_s = IDLE_TIMEOUT_S;
#endif
    struct timeval tv = {.tv_sec = idle_s};
    setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int one = 1;
    setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(c->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif

    for (;;) {
        char line[512];
        if (read_line(c, line, sizeof(line)) <= 0)
            break;
        char version[16] = "";
        if (sscanf(line, "%7s %127s %15s", c->method, c->path, version) < 2)
            break;
        c->http10 = strcmp(version, "HTTP/1.0") == 0;
        c->keep_alive = !c->http10;
        c->chunked = false;
        c->remaining = 0;
        c->body_eof = c->body_broken = false;
        c->in_chunks = false;
        c->host[0] = 0;
        c->origin[0] = 0;
        c->if_none_match[0] = 0;
        c->auth_token[0] = c->cups_ticket[0] = 0;
        c->admin_session[0] = 0;
        bool cookie_seen = false, host_seen = false;
        c->content_type[0] = 0;
        c->length_valid = false;
        c->transfer_encoding = false;
        c->sec_cross_site = false;
        bool expect_continue = false, has_length = false, te_invalid = false;
        int hl, nheaders = 0;
        while ((hl = read_line(c, line, sizeof(line))) > 0) {
            if (++nheaders > 64) {
                hl = -2;
                break;
            }
            char *v = strchr(line, ':');
            if (!v)
                continue;
            *v++ = 0;
            while (*v == ' ')
                v++;
            if (!strcasecmp(line, "Content-Length")) {
                char *end;
                errno = 0;
                c->remaining = strtoll(v, &end, 10);
                while (*end == ' ' || *end == '\t') end++;
                c->length_valid = !has_length && *v >= '0' && *v <= '9' && !errno && !*end;
                has_length = true;
            } else if (!strcasecmp(line, "Content-Type")) {
                if (strlen(v) < sizeof(c->content_type))
                    snprintf(c->content_type, sizeof(c->content_type), "%s", v);
            } else if (!strcasecmp(line, "Transfer-Encoding")) {
                // RFC 7230 3.3.3: only a final "chunked" coding delimits the
                // body; anything else (or a repeated header) is rejected.
                if (c->transfer_encoding || !te_ends_chunked(v))
                    te_invalid = true;
                c->transfer_encoding = true;
                if (!te_invalid)
                    c->chunked = true;
            } else if (!strcasecmp(line, "Expect") && strcasestr(v, "100-continue")) {
                expect_continue = true;
            } else if (!strcasecmp(line, "Connection")) {
                if (strcasestr(v, "close"))
                    c->keep_alive = false;
                else if (strcasestr(v, "keep-alive"))
                    c->keep_alive = true;
            } else if (!strcasecmp(line, "Host")) {
                if (host_seen || strlen(v) >= sizeof(c->host)) { hl = -2; break; }
                host_seen = true;
                snprintf(c->host, sizeof(c->host), "%s", v);
            } else if (!strcasecmp(line, "Cookie")) {
                // Only this cookie belongs to OnePrint; duplicates are rejected.
                for (const char *p = v; *p;) {
                    while (*p == ' ' || *p == '\t' || *p == ';') ++p;
                    size_t n = strcspn(p, ";");
                    const char key[] = "oneprint_admin=";
                    size_t k = sizeof(key) - 1;
                    if (n >= k && !memcmp(p, key, k)) {
                        if (cookie_seen || n != k + 64 || strspn(p+k, "0123456789abcdef") < 64) {
                            hl = -2; break;
                        }
                        cookie_seen = true;
                        memcpy(c->admin_session, p+k, 64);
                        c->admin_session[64] = 0;
                    }
                    p += n;
                }
                if (hl == -2) break;
            } else if (!strcasecmp(line, "If-None-Match")) {
                snprintf(c->if_none_match, sizeof(c->if_none_match), "%s", v);
            } else if (!strcasecmp(line, "X-OnePrint-Cups-Ticket")) {
                if (c->cups_ticket[0] || strlen(v) != 32 || strspn(v, "0123456789abcdef") != 32) { hl = -2; break; }
                memcpy(c->cups_ticket, v, 33);
            } else if (!strcasecmp(line, "X-Print-Token")) {
                if (strlen(v) < sizeof(c->auth_token))
                    snprintf(c->auth_token, sizeof(c->auth_token), "%s", v);
            } else if (!strcasecmp(line, "Authorization") && !c->auth_token[0] && !strncasecmp(v, "Bearer ", 7)) {
                const char *tok = v + 7;
                while (*tok == ' ')
                    tok++;
                if (strlen(tok) < sizeof(c->auth_token))
                    snprintf(c->auth_token, sizeof(c->auth_token), "%s", tok);
            } else if (!strcasecmp(line, "Sec-Fetch-Site")) {
                if (strcasecmp(v, "same-origin") != 0 && strcasecmp(v, "none") != 0)
                    c->sec_cross_site = true;
            } else if (!strcasecmp(line, "Origin")) {
                if (strlen(v) >= sizeof(c->origin))
                    c->sec_cross_site = true;
                else
                    snprintf(c->origin, sizeof(c->origin), "%s", v);
            }
        }
        if (hl == -2) {
            c->keep_alive = false;
            send_http(c, "431 Request Header Fields Too Large", "text/plain", "", 0);
            break;
        }
        if (hl < 0)
            break;
        if (te_invalid) {
            c->keep_alive = false;
            send_http(c, "400 Bad Request", "text/plain", "unsupported transfer encoding", 29);
            break;
        }
        if (!c->chunked && !has_length)
            c->body_eof = true;
        const bool ipp = !strcmp(c->method, "POST") &&
                         (!strcmp(c->path, "/") || !strncmp(c->path, "/ipp", 4) || !s_cfg->http_handler);
        if (s_cfg->authorize && !s_cfg->authorize(s_cfg->ctx, c, c->method, c->path, ipp)) {
            static const char denied[] = "device access is not allowed";
            c->keep_alive = false;
            send_http(c, "403 Forbidden", "text/plain; charset=utf-8", denied, sizeof(denied) - 1);
            break;
        }
        if (expect_continue && !c->body_eof)
            send_all(c->fd, "HTTP/1.1 100 Continue\r\n\r\n", 25);

        if (ipp) {
            handle_ipp(c);
        } else if (!strcmp(c->method, "POST") || !strcmp(c->method, "DELETE")) {
            // the handler may read the body (airprint_http_read_body); the rest is dropped after
            if (!s_cfg->http_handler || !s_cfg->http_handler(s_cfg->ctx, c, c->method, c->path)) {
                drain_body(c);
                send_http(c, "404 Not Found", "text/plain", "not found", 9);
            }
            drain_body(c);
        } else if (!strcmp(c->method, "GET") || !strcmp(c->method, "HEAD")) {
            drain_body(c);
            if (!s_cfg->http_handler || !s_cfg->http_handler(s_cfg->ctx, c, c->method, c->path))
                handle_get(c);
        } else {
            drain_body(c);
            c->keep_alive = false;
            send_http(c, "501 Not Implemented", "text/plain", "", 0);
        }
        if (!c->keep_alive || c->detached)
            break;
        // Release idle workbench sockets promptly. Only the wait between
        // requests is short; partial headers, uploads and IPP retain 15 s.
        if (c->web_listener && c->pos == c->len) {
#ifdef ESP_PLATFORM
            int web_idle_s = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? 2 : 1;
#else
            int web_idle_s = 2;
#endif
            struct timeval idle = {.tv_sec = web_idle_s};
            setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &idle, sizeof(idle));
            if (conn_fill(c)) break;
            setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        }
    }
    if (!c->detached)
        close(c->fd);
    free(c);
    pthread_mutex_lock(&s_lock);
    s_connections--;
    pthread_mutex_unlock(&s_lock);
    return NULL;
}

static int open_listen_socket(int port)
{
    int one = 1;
#if defined(AF_INET6) && defined(IPV6_V6ONLY)
    int ls6 = socket(AF_INET6, SOCK_STREAM, 0);
    if (ls6 >= 0) {
        int off = 0;
        setsockopt(ls6, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (setsockopt(ls6, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof(off)) == 0) {
            struct sockaddr_in6 addr6 = {0};
            addr6.sin6_family = AF_INET6;
            addr6.sin6_port = htons(port);
            if (bind(ls6, (struct sockaddr *)&addr6, sizeof(addr6)) == 0 && listen(ls6, 4) == 0)
                return ls6;
        }
        close(ls6);
    }
#endif
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0)
        return -1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = INADDR_ANY};
    if (bind(ls, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(ls, 4) != 0) {
        close(ls);
        return -1;
    }
    return ls;
}

static void *listen_thread(void *arg)
{
#ifdef ESP_PLATFORM
    // Connection stacks need 16 KB; internal RAM is fragmented, so inherit a
    // PSRAM stack allocation for every pthread created from here. Flash-touching
    // handlers must not run flash operations directly from this stack.

    esp_pthread_cfg_t pcfg = esp_pthread_get_default_config();
    pcfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
#if defined(PRINTSERVER_QEMU_SELFTEST) || defined(PRINTSERVER_NO_USB)
    // QEMU and PSRAM-less targets (ESP32-WROOM-32) do not have external PSRAM.
    // Let the listener accept requests with available internal SRAM.
    if (!heap_caps_get_total_size(MALLOC_CAP_SPIRAM))
        pcfg.stack_alloc_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
#endif
    // Keep the raster decode, dithering and protocol encoding of a job off the
    // core that runs Wi-Fi and lwIP (core 0), so a slow page cannot starve the
    // TCP receive path. Connection threads are the only ones that print.
    pcfg.pin_to_core = 1;
    esp_pthread_set_cfg(&pcfg);
#endif
    int port = (int)(intptr_t)arg;
    int ls = open_listen_socket(port);
    if (ls < 0) {
        LOGW("cannot listen on port %d (errno %d)", port, errno);
        return NULL;
    }
    if (port == s_cfg->port)
        atomic_store(&s_ipp_listening, true);
    if (port == s_cfg->web_port)
        atomic_store(&s_web_listening, true);
    LOGI("%s server listening on port %d", port == s_cfg->port ? "IPP" : "web", port);
#ifdef ESP_PLATFORM
    const int max_conn = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? MAX_CONNECTIONS : MAX_CONNECTIONS_NO_PSRAM;
#else
    const int max_conn = MAX_CONNECTIONS;
#endif
    for (;;) {
        struct sockaddr_storage peer = {0};
        socklen_t peer_len = sizeof(peer);
        int fd = accept(ls, (struct sockaddr *)&peer, &peer_len);
        if (fd < 0)
            continue;
        pthread_mutex_lock(&s_lock);
        bool full = s_connections >= max_conn;
        if (!full)
            s_connections++;
        pthread_mutex_unlock(&s_lock);
        if (full)
            LOGW("too many connections (%d), refusing one", max_conn);
        conn_t *c = full ? NULL : calloc(1, sizeof(*c));
        if (!c) {
            if (!full) {
                pthread_mutex_lock(&s_lock);
                s_connections--;
                pthread_mutex_unlock(&s_lock);
            }
            close(fd);
            continue;
        }
        c->fd = fd;
        c->web_listener = port == s_cfg->web_port;
        c->peer = peer;
        c->peer_len = peer_len;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, CONN_STACK_SIZE);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_t th;
        if (pthread_create(&th, &attr, conn_thread, c) != 0) {
#ifdef ESP_PLATFORM
            LOGW("conn task failed: int free %u largest %u tasks %u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)uxTaskGetNumberOfTasks());
#endif
            close(fd);
            free(c);
            pthread_mutex_lock(&s_lock);
            s_connections--;
            pthread_mutex_unlock(&s_lock);
        }
        pthread_attr_destroy(&attr);
    }
    return NULL;
}

int airprint_start(const airprint_config_t *cfg)
{
    s_cfg = cfg;
    s_start = time(NULL);
    s_start_us = now_us();
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, LISTEN_STACK_SIZE);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t th;
    int r = pthread_create(&th, &attr, listen_thread, (void *)(intptr_t)cfg->port);
    if (r == 0 && cfg->web_port)
        r = pthread_create(&th, &attr, listen_thread, (void *)(intptr_t)cfg->web_port);
    pthread_attr_destroy(&attr);
    return r;
}
