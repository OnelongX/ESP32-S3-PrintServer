// DeskJet 2700/2722. Adapted from OnePrint's R6830 HP eSCL flow.
// USB has no socket EOF: consume exactly one framed HTTP response per request.
// Never poll an empty endpoint before a request (ESP-IDF retains a timed-out URB).
#include "hp_usb_escl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#define MAX_IMAGE (64u * 1024u * 1024u)
#define MAX_META (64u * 1024u)
#define JOB_ROOT "/eSCL/ScanJobs/"

typedef struct {
    const pixma_io_t *io;
    volatile bool *cancel;
    int (*emit)(void *, const uint8_t *, size_t);
    void *user;
    uint64_t deadline;
    size_t pos, used, total;
    uint8_t buf[4096];
    char line[1024], job[224], status_xml[2048];
    uint8_t first[2], last[2];
    int status;
    bool pending, stopped;
} session_t;

static uint64_t now(session_t *s) { return s->io->now_ms(s->io->ctx); }
static bool canceled(session_t *s) { return s->cancel && *s->cancel; }

static int fill(session_t *s)
{
    if (s->pos < s->used) return 0;
    uint64_t limit = now(s) + 30000;
    while (now(s) < limit && now(s) < s->deadline) {
        int n = s->io->read(s->io->ctx, s->buf, sizeof s->buf, 1000);
        if (n == PIXMA_ETIMEDOUT || n == 0) continue;
        if (n < 0 || (size_t)n > sizeof s->buf) return PIXMA_EIO;
        s->pos = 0;
        s->used = (size_t)n;
        return 0;
    }
    return PIXMA_ETIMEDOUT;
}

static int line(session_t *s)
{
    size_t n = 0;
    while (n < sizeof s->line - 1) {
        int rc = fill(s);
        if (rc) return rc;
        unsigned char c = s->buf[s->pos++];
        if (c == '\n') {
            if (n && s->line[n-1] == '\r') --n;
            s->line[n] = 0;
            return 0;
        }
        if (!c || (n && s->line[n-1] == '\r')) return PIXMA_EPROTO;
        s->line[n++] = (char)c;
    }
    return PIXMA_EPROTO;
}

static bool count_bytes(const char *v, unsigned base, size_t *out)
{
    size_t n = 0;
    const char *start = v;
    for (;; ++v) {
        unsigned d;
        if (*v >= '0' && *v <= '9') d = *v - '0';
        else if (*v >= 'A' && *v <= 'F') d = *v - 'A' + 10;
        else if (*v >= 'a' && *v <= 'f') d = *v - 'a' + 10;
        else break;
        if (d >= base || n > (MAX_IMAGE - d) / base) return false;
        n = n * base + d;
    }
    if (v == start) return false;
    while (*v == ' ' || *v == '\t') ++v;
    if (*v && !(base == 16 && *v == ';')) return false;
    *out = n;
    return true;
}

// Devices may return http://HPLIP:0/eSCL/ScanJobs/<id>. Keep only the job
// path on this USB interface. Never follow the authority or an unrelated URI.
static bool job_location(session_t *s, char *v)
{
    int prefix = !strncasecmp(v, "http://", 7) ? 7 : !strncasecmp(v, "https://", 8) ? 8 : 0;
    if (prefix) {
        v = strchr(v + prefix, '/');
        if (!v) return false;
    }
    size_t n = strlen(v);
    if (n && v[n-1] == '/') v[--n] = 0;
    if (n >= sizeof s->job || n <= sizeof JOB_ROOT - 1 ||
        strncmp(v, JOB_ROOT, sizeof JOB_ROOT - 1) || strstr(v, "..")) return false;
    const char *id = v + sizeof JOB_ROOT - 1;
    if (!strcmp(id, ".") || id[strspn(id, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_.~:@")])
        return false;
    memcpy(s->job, v, n+1);
    return true;
}

enum step { STATUS, CREATE, DOCUMENT, REMOVE };

static int body(session_t *s, enum step step, size_t remaining)
{
    bool image = step == DOCUMENT && s->status == 200;
    if (remaining > (image ? MAX_IMAGE : MAX_META) - s->total) return PIXMA_EPROTO;
    while (remaining) {
        int rc = fill(s);
        if (rc) return rc;
        size_t n = s->used - s->pos;
        if (n > remaining) n = remaining;
        const uint8_t *p = s->buf + s->pos;
        if (step == STATUS && s->total < sizeof s->status_xml - 1) {
            size_t cap = sizeof s->status_xml - 1 - s->total;
            memcpy(s->status_xml + s->total, p, n < cap ? n : cap);
        }
        // Drain this response even after cancellation. Only then can DELETE
        // be sent safely on the same bulk pair.
        if (image && !s->stopped && !canceled(s)) {
            size_t lead = s->total < 2 ? 2 - s->total : 0;
            if (lead) {
                if (lead > n) lead = n;
                memcpy(s->first + s->total, p, lead);
                if (s->total + lead == 2 && s->first[0] == 0xff && s->first[1] == 0xd8)
                    s->stopped = s->emit(s->user, s->first, 2) != 0;
            }
            if (n > lead && !s->stopped && s->first[0] == 0xff && s->first[1] == 0xd8)
                s->stopped = s->emit(s->user, p + lead, n - lead) != 0;
            s->last[0] = n > 1 ? p[n-2] : s->last[1];
            s->last[1] = p[n-1];
        }
        s->total += n;
        s->pos += n;
        remaining -= n;
    }
    return 0;
}

static int request(session_t *s, enum step step, const char *req)
{
    if (step != REMOVE && canceled(s)) return PIXMA_ECANCELED;
    size_t len = strlen(req);
    s->pending = true;
    if (s->io->write(s->io->ctx, (const uint8_t *)req, len, 5000) != (int)len) return PIXMA_EIO;
    s->total = 0;
    int rc = line(s);
    if (rc) return rc;
    if ((strncmp(s->line, "HTTP/1.1 ", 9) && strncmp(s->line, "HTTP/1.0 ", 9)) ||
        strspn(s->line+9, "0123456789") != 3 || (s->line[12] && s->line[12] != ' ')) return PIXMA_EPROTO;
    s->status = atoi(s->line + 9);
    size_t length = 0;
    bool chunked = false, known = false, location = false;
    for (unsigned i = 0; ; ++i) {
        if (i >= 64) return PIXMA_EPROTO;
        if ((rc = line(s))) return rc;
        if (!*s->line) break;
        char *v = strchr(s->line, ':');
        if (!v) return PIXMA_EPROTO;
        *v++ = 0;
        v += strspn(v, " \t");
        size_t n = strlen(v);
        while (n && (v[n-1] == ' ' || v[n-1] == '\t')) v[--n] = 0;
        if (!strcasecmp(s->line, "Content-Length")) {
            if (known || chunked || !count_bytes(v, 10, &length)) return PIXMA_EPROTO;
            known = true;
        } else if (!strcasecmp(s->line, "Transfer-Encoding")) {
            if (known || chunked || strcasecmp(v, "chunked")) return PIXMA_EPROTO;
            chunked = true;
        } else if (step == CREATE && !strcasecmp(s->line, "Location")) {
            if (location || !job_location(s, v)) return PIXMA_EPROTO;
            location = true;
        }
    }
    if (chunked) {
        for (;;) {
            if ((rc = line(s))) return rc;
            if (!count_bytes(s->line, 16, &length)) return PIXMA_EPROTO;
            if (!length) break;
            if ((rc = body(s, step, length)) || (rc = line(s))) return rc;
            if (*s->line) return PIXMA_EPROTO;
        }
        for (unsigned i = 0; ; ++i) {
            if (i >= 32) return PIXMA_EPROTO;
            if ((rc = line(s))) return rc;
            if (!*s->line) break;
        }
    } else {
        if (!known && s->status != 201 && s->status != 204 && s->status != 404) return PIXMA_EPROTO;
        if ((rc = body(s, step, length))) return rc;
    }
    if (s->pos != s->used) return PIXMA_EPROTO;
    s->pending = false;
    return s->stopped || canceled(s) ? PIXMA_ECANCELED : 0;
}

static int scan(session_t *s, const pixma_params_t *p, bool gray)
{
    int dpi = p->dpi;
    int x = p->x * 300 / dpi, y = p->y * 300 / dpi;
    int w = (p->w * 300 + dpi / 2) / dpi, h = (p->h * 300 + dpi / 2) / dpi;
    if (w < 1 || h < 1 || x + w > 2550 || y + h > 3508) return PIXMA_EINVAL;

    const pixma_io_t *io = s->io;
    if (io->phase) io->phase(io->ctx, "usb_escl");
    s->deadline = now(s) + 10000;
    int rc;
    // Wait briefly for the previous scan to clear or the eSCL service to wake.
    // Never delete another client's job.
    for (int retry = 0; ; ++retry) {
        memset(s->status_xml, 0, sizeof s->status_xml);
        rc = request(s, STATUS, "GET /eSCL/ScannerStatus HTTP/1.1\r\nHost: HPLIP\r\nAccept: text/xml\r\n\r\n");
        if (rc) return rc;
        if (s->status == 503) {
            if (retry >= 8 || now(s) + 500 >= s->deadline) return PIXMA_EBUSY;
            io->sleep_ms(io->ctx, 500);
            continue;
        }
        if (s->status != 200) return PIXMA_EIO;
        if (!strstr(s->status_xml, ">Processing<")) break;
        if (retry >= 8 || now(s) + 500 >= s->deadline) return PIXMA_EBUSY;
        io->sleep_ms(io->ctx, 500);
    }

    char xml[1200], req[1536];
    int n = snprintf(xml, sizeof xml,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<scan:ScanSettings xmlns:scan=\"http://schemas.hp.com/imaging/escl/2011/05/03\" "
        "xmlns:pwg=\"http://www.pwg.org/schemas/2010/12/sm\" "
        "xmlns:escl=\"http://schemas.hp.com/imaging/escl/2011/05/03\">"
        "<pwg:Version>2.0</pwg:Version><pwg:ScanRegions><pwg:ScanRegion>"
        "<pwg:ContentRegionUnits>escl:ThreeHundredthsOfInches</pwg:ContentRegionUnits>"
        "<pwg:XOffset>%d</pwg:XOffset><pwg:YOffset>%d</pwg:YOffset>"
        "<pwg:Width>%d</pwg:Width><pwg:Height>%d</pwg:Height>"
        "</pwg:ScanRegion></pwg:ScanRegions><pwg:InputSource>Platen</pwg:InputSource>"
        "<scan:ColorMode>%s</scan:ColorMode>"
        "<pwg:DocumentFormat>image/jpeg</pwg:DocumentFormat>"
        "<scan:DocumentFormatExt>image/jpeg</scan:DocumentFormatExt>"
        "<scan:XResolution>%d</scan:XResolution><scan:YResolution>%d</scan:YResolution>"
        "</scan:ScanSettings>", x, y, w, h, gray ? "Grayscale8" : "RGB24", dpi, dpi);
    if (n <= 0 || n >= (int)sizeof xml) return PIXMA_EINVAL;
    n = snprintf(req, sizeof req, "POST /eSCL/ScanJobs HTTP/1.1\r\nHost: HPLIP\r\n"
                 "Content-Type: text/xml; charset=utf-8\r\nContent-Length: %d\r\n\r\n%s", n, xml);
    if (n <= 0 || n >= (int)sizeof req) return PIXMA_EINVAL;
    if (io->phase) io->phase(io->ctx, "escl_post");
    s->deadline = now(s) + 20000;
    rc = request(s, CREATE, req);
    if (s->status != 201 && s->status != 200) {
        s->job[0] = 0;
        if (rc) return rc;
        if (s->status == 503 || s->status == 403) {
            if (io->phase) io->phase(io->ctx, "hp_webscan");
            return PIXMA_EBUSY;
        }
        return PIXMA_EPROTO;
    }
    if (rc || !s->job[0]) return rc ? rc : PIXMA_EPROTO;
    if (io->phase) io->phase(io->ctx, "escl_read");
    snprintf(req, sizeof req, "GET %s/NextDocument HTTP/1.1\r\nHost: HPLIP\r\nAccept: image/jpeg\r\n\r\n", s->job);
    s->deadline = now(s) + (dpi > 300 ? 240000 : 120000);
    while (now(s) < s->deadline) {
        rc = request(s, DOCUMENT, req);
        if (rc) return rc;
        if (s->status == 503) { io->sleep_ms(io->ctx, 500); continue; }
        if (s->status != 200) return PIXMA_EIO;
        return s->total >= 4 && s->first[0] == 0xff && s->first[1] == 0xd8 &&
               s->last[0] == 0xff && s->last[1] == 0xd9 ? PIXMA_OK : PIXMA_EPROTO;
    }
    return PIXMA_ETIMEDOUT;
}

int hp_usb_escl_scan(const pixma_io_t *io, const pixma_params_t *p, bool gray,
                     int (*emit)(void *, const uint8_t *, size_t), void *user,
                     volatile bool *cancel)
{
    if (!io || !io->read || !io->write || !io->now_ms || !io->sleep_ms || !emit || !p || p->adf ||
        (p->dpi != 75 && p->dpi != 300 && p->dpi != 600) ||
        p->x < 0 || p->x > 5100 || p->y < 0 || p->y > 7016 ||
        p->w < 1 || p->w > 5100 || p->h < 1 || p->h > 7016) return PIXMA_EINVAL;
#ifdef ESP_PLATFORM
    session_t *s = heap_caps_calloc(1, sizeof *s, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    session_t *s = calloc(1, sizeof *s);
#endif
    if (!s) return PIXMA_ENOMEM;
    s->io = io;
    s->emit = emit;
    s->user = user;
    s->cancel = cancel;
    int rc = scan(s, p, gray);
    if (!s->pending && *s->job) {
        char req[320];
        snprintf(req, sizeof req, "DELETE %s HTTP/1.1\r\nHost: HPLIP\r\n\r\n", s->job);
        s->deadline = now(s) + 5000;
        (void)request(s, REMOVE, req);
    }
    if (s->pending && io->unsynced) io->unsynced(io->ctx);
    free(s);
    return cancel && *cancel ? PIXMA_ECANCELED : rc;
}
