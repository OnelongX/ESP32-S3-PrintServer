// AirPrint / IPP Everywhere print server: HTTP + IPP, job handling, and the
// URF/PWG raster -> Canon BJ raster pipeline. Portable (BSD sockets +
// pthreads); the platform supplies the printer connection through hooks.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
struct sockaddr_storage;

#ifdef __cplusplus
extern "C" {
#endif

// The URF capabilities come from the printer driver (printer_driver_urf).
#define AIRPRINT_PDL "application/octet-stream,image/urf,image/pwg-raster"
// The same list for a server that can also buffer and render a PDF
// (airprint_config_t.pdf_spool_bytes > 0).
#define AIRPRINT_PDL_PDF "application/octet-stream,image/urf,image/pwg-raster,application/pdf"

#define AIRPRINT_MAX_SUPPLIES 4

typedef struct airprint_http airprint_http_t;   // one HTTP request/response
struct printer_driver;                          // printer_driver.h

typedef struct {
    bool connected;             // printer attached and usable
    bool busy;                  // printer in use by something else (local test page)
    // IPP printer-state-reasons keywords, e.g. "marker-supply-low-warning"
    const char *reasons[6];
    int nreasons;
    char message[96];           // printer-state-message
    struct {
        const char *name;       // "Black", "Color"
        const char *color;      // "#000000", "#00FFFF#FF00FF#FFFF00"
        int level;              // 0..100, -2 unknown, -3 some remaining
    } supply[AIRPRINT_MAX_SUPPLIES];
    int nsupplies;
} airprint_status_t;

typedef struct airprint_queue airprint_queue_t;
typedef bool (*airprint_stop_fn)(void *ctx);

// Optional explicit result from job_wait_open(); other nonzero results remain
// generic backend failures.
#define AIRPRINT_OPEN_FW_TIMEOUT (-2)

typedef struct {
    const char *name;           // printer-name, e.g. "Canon MG2500 (ESP32)"
    const char *make_model;     // "Canon MG2500 series"
    const char *uuid;           // "8d2f0c1e-...." (without urn:uuid:)
    const char *device_id;      // IEEE 1284 ID advertised to clients
    const char *printer_id;     // that of the attached printer itself, NULL if unknown: tells whether it has a duplexer
    int port;                   // 631
    int web_port;               // the same server on a second port for browsers (80), 0 = none
    // the printer model: capabilities and its raster -> printer data conversion
    const struct printer_driver *driver;

    // platform hooks; all optional except job_write
    void (*get_status)(void *ctx, airprint_status_t *st);
    // 0 selects local printing, UINT32_MAX rejects, otherwise a one-use grant.
    uint32_t (*system_route)(airprint_http_t *h);
    bool (*system_print)(airprint_http_t *h, uint32_t serial, const char *format,
                         bool (*cancel)(void *), void *job);
    bool (*system_active)(void);
    int (*job_open)(void *ctx);                 // claim the printer, 0 = ok
    int (*job_write)(void *ctx, const uint8_t *data, size_t len);  // < 0 aborts
    int (*job_sync)(void *ctx, const char *what);   // flush, then optionally wait for a named reply
    int (*job_read)(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms); // raw bulk IN back-channel
    void (*job_close)(void *ctx, bool ok);
    void (*job_cancel)(void *ctx);              // asynchronous cancel of the running job
    void (*job_state)(void *ctx, bool printing);    // e.g. LED
    void (*identify)(void *ctx);                // Identify-Printer (blink LED)
    // Extra HTTP resources (scanner, debug downloads). Called for GET/HEAD/
    // DELETE requests and for POSTs outside /ipp; path includes the query string.
    // Return true once a response was sent with the airprint_http_* calls
    // below, false for a 404. Runs on the connection's thread.
    bool (*http_handler)(void *ctx, airprint_http_t *h, const char *method, const char *path);
    const char *home_html;      // extra HTML on the status page (e.g. a link)
    // Optional per-request gate. Runs before accepting the body. ipp marks a POST dispatched to IPP.
    bool (*authorize)(void *ctx, airprint_http_t *h, const char *method, const char *path, bool ipp);
    void *ctx;
    // Optional explicit workbench destinations (not advertised via DNS-SD).
    bool (*get_queue)(void *ctx, uint32_t id, airprint_queue_t *out);
    // For explicit destinations: claim the exact backend or fail, never fall back.
    int (*queue_open)(void *ctx, uint32_t id, const struct printer_driver *driver);
    // Optional cancellable form of queue_open() (e.g. waking a sleeping network printer).
    int (*queue_wait_open)(void *ctx, uint32_t id, const struct printer_driver *driver,
                           airprint_stop_fn stop, void *stop_ctx);
    // Optional admission while another USB operation is running. Return
    // promptly if stop() is true; never retain stop_ctx after this call.
    int (*job_wait_open)(void *ctx, const struct printer_driver *driver,
                         airprint_stop_fn stop, void *stop_ctx);
    // application/pdf: the largest document the server can hold in memory.
    // A PDF is parsed as a whole before its first page can print, so it is
    // spooled first. 0 = PDF is neither accepted nor advertised.
    size_t pdf_spool_bytes;
    // Memory the PDF reader may use for the parsed document; 0 = its default.
    size_t pdf_memory_bytes;
    // Optional: asked before a document is buffered, to release memory the
    // platform can give up (e.g. a scan it still keeps). True when it did.
    bool (*free_memory)(void *ctx);
} airprint_config_t;

struct airprint_queue {
    airprint_config_t cfg;
    char name[64], uuid[40], device_id[128];
};

// Starts the listener thread. The config must stay valid.
int airprint_start(const airprint_config_t *cfg);
// Includes document reception and buffered jobs waiting for the backend.
bool airprint_jobs_pending(void);

// --- responses from http_handler
// A complete response; extra_headers are full "Name: value\r\n" lines or NULL.
void airprint_http_send(airprint_http_t *h, const char *status, const char *type, const void *body, size_t len);
void airprint_http_send_ex(airprint_http_t *h, const char *status, const char *type, const char *extra_headers,
                           const void *body, size_t len);
// Reads up to max bytes of the request body; returns the count (0 at the end) or < 0.
int airprint_http_read_body(airprint_http_t *h, void *buf, size_t max);
// Upload helpers. Length is -1 unless explicitly supplied as a valid, fixed length.
int64_t airprint_http_body_length(airprint_http_t *h);
int airprint_http_read_some(airprint_http_t *h, void *buf, size_t max);
const char *airprint_http_content_type(airprint_http_t *h);
void airprint_http_close_after_response(airprint_http_t *h);
// Best-effort nonblocking check for a disconnected request, without consuming its body.
bool airprint_http_peer_closed(airprint_http_t *h);
bool airprint_web_listening(void);
bool airprint_ipp_listening(void);
// Returns the connected socket peer, not an HTTP header.
bool airprint_http_peer_sockaddr(airprint_http_t *h, struct sockaddr_storage *out);
// Destination address of the accepted socket (not the Host header).
bool airprint_http_local_sockaddr(airprint_http_t *h, struct sockaddr_storage *out);
// The request's Host header ("" if none), e.g. "canon-mg2500.local:80".
const char *airprint_http_host(airprint_http_t *h);
// The request's If-None-Match header ("" if none).
const char *airprint_http_if_none_match(airprint_http_t *h);
const char *airprint_http_cups_ticket(airprint_http_t *h);
// The request's token from X-Print-Token or Authorization: Bearer ("" if none).
const char *airprint_http_auth_token(airprint_http_t *h);
const char *airprint_http_admin_session(airprint_http_t *h);
// True when Sec-Fetch-Site or Origin indicates a cross-origin browser request.
bool airprint_http_cross_site(airprint_http_t *h);
// Constant-time comparison against expected token (true when expected is empty).
bool airprint_token_matches(const char *expected, const char *actual);
// A streamed 200 response of unknown length (chunked); extra_headers are
// full "Name: value\r\n" lines or NULL. Calls return < 0 once the client is gone.
int airprint_http_stream_begin(airprint_http_t *h, const char *type, const char *extra_headers);
int airprint_http_stream_write(airprint_http_t *h, const void *data, size_t len);
int airprint_http_stream_end(airprint_http_t *h);
// Leave an incomplete response and close the connection after the handler.
void airprint_http_stream_abort(airprint_http_t *h);
// Takes the connection's socket over (e.g. a long-lived event stream): the
// server neither reads from nor closes it any more; the caller closes it.
int airprint_http_detach(airprint_http_t *h);

// events.h source: the printer, its status and the recent jobs as JSON.
int airprint_status_json(void *ctx, char *buf, size_t n);

// The same for the device's own display: the printer status (refreshed at
// most every 2 s, as for the JSON) and the running job, else the last one.
typedef struct {
    airprint_status_t status;
    int state;                  // printer-state: 3 idle, 4 processing, 5 stopped
    struct {
        int id;                 // 0 = no job yet
        char name[64];
        const char *state;      // "pending", "processing", "completed", "canceled", "aborted"
        int pages;              // pages printed
        int percent;            // of the page being printed, -1 when not printing
        long ended_ago;         // seconds since the job ended, -1 while it runs
    } job;
} airprint_activity_t;
// -1 before airprint_start.
int airprint_get_activity(airprint_activity_t *a);
// True if the most recent IPP job aborted within the given window. No USB query.
bool airprint_recent_failure(unsigned seconds);

#ifdef __cplusplus
}
#endif
