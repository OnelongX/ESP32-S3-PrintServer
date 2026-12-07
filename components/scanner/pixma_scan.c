// Canon PIXMA "generation 5" scan protocol for the MG2500 series. Command
// codes, payload layouts, timeouts and the order of operations follow SANE's
// pixma backend (backend/pixma/pixma_mp150.c and pixma_common.c).
//
// Command:  u16be code, 10 x 0, u32be payload length (+ expected reply data
//           length), payload whose last byte makes the payload sum 0 (mod 256)
// Reply:    u16be status (0x0606 ok, 0x1414 busy, 0x1515 failed), 6 x 0,
//           then data whose last byte makes the data sum 0
// Image:    reply header (8) + flags (u8: 0x08 end of scan, 0x20 no more
//           data), 3 x 0, u32be block length, then raw data without checksum
#include "pixma_scan.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#define LOGI(...) ESP_LOGI("pixma", __VA_ARGS__)
#define LOGW(...) ESP_LOGW("pixma", __VA_ARGS__)
#else
#define LOGI(fmt, ...) fprintf(stderr, "I pixma: " fmt "\n", ##__VA_ARGS__)
#define LOGW(fmt, ...) fprintf(stderr, "W pixma: " fmt "\n", ##__VA_ARGS__)
#endif

enum {
    CMD_START_SESSION = 0xdb20,
    CMD_GAMMA = 0xee20,
    CMD_ABORT_SESSION = 0xef20,
    CMD_READ_IMAGE = 0xd420,
    CMD_ERROR_INFO = 0xff20,
    CMD_SCAN_PARAM_3 = 0xd820,
    CMD_SCAN_START_3 = 0xd920,
    CMD_STATUS_3 = 0xda20,
    CMD_STATUS = 0xf320,
};

#define STATUS_OK 0x0606
#define STATUS_BUSY 0x1414
#define STATUS_FAILED 0x1515

#define CMD_HDR 16
#define RES_HDR 8
#define CMDBUF_SIZE (4096 + 24)
#define IMAGE_BLOCK_SIZE (512 * 1024)   // block size SANE asks for; read in pieces
#define IO_TIMEOUT_MS 1000              // PIXMA_BULKIN/BULKOUT_TIMEOUT
#define RESPONSE_TRIES 8                // rec_tmo: 8 x 1 s for a reply
#define READY_POLL_MS 1000              // SANE waits for interrupts between status polls
#define READY_TIMEOUT_MS 120000
#define IMAGE_IDLE_TIMEOUT_MS 30000
#define EMPTY_BLOCK_MS 10
#define MAX_ZLP 4

#define XML_START_1                                                                                 \
    "<?xml version=\"1.0\" encoding=\"utf-8\" ?>"                                                   \
    "<cmd xmlns:ivec=\"http://www.canon.com/ns/cmd/2008/07/common/\">"                              \
    "<ivec:contents><ivec:operation>StartJob</ivec:operation>"                                      \
    "<ivec:param_set servicetype=\"scan\"><ivec:jobID>00000001</ivec:jobID>"                        \
    "<ivec:bidi>1</ivec:bidi></ivec:param_set></ivec:contents></cmd>"

#define XML_START_2                                                                                 \
    "<?xml version=\"1.0\" encoding=\"utf-8\" ?>"                                                   \
    "<cmd xmlns:ivec=\"http://www.canon.com/ns/cmd/2008/07/common/\" "                              \
    "xmlns:vcn=\"http://www.canon.com/ns/cmd/2008/07/canon/\">"                                     \
    "<ivec:contents><ivec:operation>VendorCmd</ivec:operation>"                                     \
    "<ivec:param_set servicetype=\"scan\"><ivec:jobID>00000001</ivec:jobID>"                        \
    "<vcn:ijoperation>ModeShift</vcn:ijoperation><vcn:ijmode>1</vcn:ijmode>"                        \
    "</ivec:param_set></ivec:contents></cmd>"

#define XML_END                                                                                     \
    "<?xml version=\"1.0\" encoding=\"utf-8\" ?>"                                                   \
    "<cmd xmlns:ivec=\"http://www.canon.com/ns/cmd/2008/07/common/\">"                              \
    "<ivec:contents><ivec:operation>EndJob</ivec:operation>"                                        \
    "<ivec:param_set servicetype=\"scan\"><ivec:jobID>00000001</ivec:jobID>"                        \
    "</ivec:param_set></ivec:contents></cmd>"

#define XML_OK "<ivec:response>OK</ivec:response>"

typedef struct {
    const pixma_io_t *io;
    const pixma_params_t *p;
    volatile bool *cancel;
    pixma_line_fn line_cb;
    void *user;
    uint8_t *cmd;               // command and reply buffer, CMDBUF_SIZE
    size_t cmd_len, res_len;    // pending command, expected reply length
    uint8_t *chunk;             // image reads, PIXMA_READ_CHUNK
    uint8_t *line;              // raw line being assembled
    size_t raw_line, line_fill;
    int xs, wx, h;
    int lines;                  // lines delivered
    bool stop;                  // the line callback asked to stop
    size_t image_left;          // unread payload of a framed image reply
    bool image_header_pending;  // first bulk IN has not completed
    bool image_unframed;        // malformed full transfer; no safe boundary known
} scan_t;

static void put_be16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static unsigned get_be16(const uint8_t *p)
{
    return (unsigned)p[0] << 8 | p[1];
}

static uint32_t get_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint8_t sum_bytes(const uint8_t *p, size_t n)
{
    uint8_t s = 0;
    while (n--)
        s += *p++;
    return s;
}

static int map_status(unsigned st)
{
    return st == STATUS_OK ? PIXMA_OK : st == STATUS_BUSY ? PIXMA_EBUSY : st == STATUS_FAILED ? PIXMA_ECANCELED
                                                                                             : PIXMA_EPROTO;
}

static void sleep_ms(scan_t *s, int ms)
{
    if (s->io->sleep_ms)
        s->io->sleep_ms(s->io->ctx, ms);
}

static uint64_t now_ms(const scan_t *s)
{
    return s->io->now_ms ? s->io->now_ms(s->io->ctx) : 0;
}

static bool canceled(const scan_t *s)
{
    return s->cancel && *s->cancel;
}

// ---------------------------------------------------------------------------
// transport

static void phase(scan_t *s, const char *stage)
{
    if (s->io->phase) s->io->phase(s->io->ctx, stage);
}

static int write_all(scan_t *s, const uint8_t *data, size_t len)
{
    int r = s->io->write(s->io->ctx, data, len, IO_TIMEOUT_MS);
    if (r < 0)
        return r;
    return (size_t)r == len ? PIXMA_OK : PIXMA_EIO;
}

// Reads a reply, waiting up to RESPONSE_TRIES timeouts for it. Zero-length
// packets left over from a previous transfer are skipped.
static int read_reply(scan_t *s, uint8_t *buf, size_t len)
{
    int tries = RESPONSE_TRIES, zlp = 0;
    for (;;) {
        int r = s->io->read(s->io->ctx, buf, len, IO_TIMEOUT_MS);
        if (r == PIXMA_ETIMEDOUT && --tries > 0) {
            if (canceled(s)) return PIXMA_ECANCELED;
            continue;
        }
        if (r == 0 && ++zlp <= MAX_ZLP)
            continue;
        return r;
    }
}

// Starts a command; returns the payload to fill in (zeroed).
static uint8_t *new_cmd(scan_t *s, unsigned code, size_t dataout, size_t datain)
{
    memset(s->cmd, 0, CMD_HDR + dataout);
    put_be16(s->cmd, code);
    put_be32(s->cmd + 12, (uint32_t)(dataout + datain));
    s->cmd_len = CMD_HDR + dataout;
    s->res_len = RES_HDR + datain;
    return s->cmd + CMD_HDR;
}

// Sends the pending command and checks the reply (pixma_exec +
// pixma_check_result). Reply data is at s->cmd + RES_HDR.
static int exec(scan_t *s)
{
    if (s->cmd_len > CMD_HDR) {
        uint8_t *payload = s->cmd + CMD_HDR;
        size_t n = s->cmd_len - CMD_HDR;
        payload[n - 1] = (uint8_t)-sum_bytes(payload, n - 1);
    }
    unsigned code = get_be16(s->cmd);
    int r = write_all(s, s->cmd, s->cmd_len);
    if (r < 0) {
        LOGW("write command %04x: %s", code, pixma_strerror(r));
        return r;
    }
    r = read_reply(s, s->cmd, s->res_len);
    if (r < 0) {
        LOGW("no reply to command %04x: %s", code, pixma_strerror(r));
        return r;
    }
    if (r < RES_HDR) {
        LOGW("short reply to command %04x: %d bytes", code, r);
        return PIXMA_EPROTO;
    }
    int err = map_status(get_be16(s->cmd));
    if ((size_t)r == s->res_len) {
        if (sum_bytes(s->cmd + RES_HDR, (size_t)r - RES_HDR) != 0)
            err = PIXMA_EPROTO;
    } else if (r != RES_HDR || err == PIXMA_OK) {
        err = PIXMA_EPROTO;     // only a bare header (a failed command) may be shorter
    }
    if (err == PIXMA_EPROTO)
        LOGW("bad reply to command %04x: %d bytes, status %04x", code, r, get_be16(s->cmd));
    return err;
}

static int exec_short(scan_t *s, unsigned code)
{
    new_cmd(s, code, 0, 0);
    return exec(s);
}

static int xml_dialog(scan_t *s, const char *xml, const char *what)
{
    int r = write_all(s, (const uint8_t *)xml, strlen(xml));
    if (r >= 0)
        r = read_reply(s, s->cmd, 1024);
    if (r < 0) {
        LOGW("%s: %s", what, pixma_strerror(r));
        return r;
    }
    s->cmd[r] = 0;
    if (!strstr((const char *)s->cmd, XML_OK)) {
        const char *d = strstr((const char *)s->cmd, "<ivec:response_detail>");
        LOGW("%s refused: %.60s", what, d ? d + 22 : (const char *)s->cmd);
        return PIXMA_EPROTO;
    }
    return PIXMA_OK;
}

// Reads and discards whatever the scanner still sends.
static void drain(scan_t *s)
{
    int zlp = 0;
    uint64_t start = now_ms(s);
    for (int i = 0; i < 128 && now_ms(s) - start < 2000; i++) {  // at most 1 MiB or 2 s
        int r = s->io->read(s->io->ctx, s->chunk, PIXMA_READ_CHUNK, IO_TIMEOUT_MS);
        if (r < 0 || (r == 0 && ++zlp > MAX_ZLP))
            break;
        if (r > 0)
            zlp = 0;
    }
}

// ---------------------------------------------------------------------------
// commands

static int send_gamma(scan_t *s)
{
    // 1024 x u16le, gamma 2.2 (SANE's default), header 0x10 / 0x0804
    uint8_t *d = new_cmd(s, CMD_GAMMA, 1024 * 2 + 8, 0);
    d[0] = 0x10;
    put_be16(d + 2, 0x0804);
    for (int i = 0; i < 1024; i++) {
        unsigned v = (unsigned)(65535.0 * pow(i / 1023.0, 1.0 / 2.2) + 0.5);
        d[4 + 2 * i] = (uint8_t)v;
        d[5 + 2 * i] = (uint8_t)(v >> 8);
    }
    return exec(s);
}

static int send_scan_param(scan_t *s)
{
    const pixma_params_t *p = s->p;
    uint8_t *d = new_cmd(s, CMD_SCAN_PARAM_3, 0x38, 0);
    d[0x00] = 0x01;             // flatbed
    d[0x01] = 0x01;
    d[0x02] = 0x01;
    d[0x05] = p->calibrate ? 0x01 : 0x00;
    put_be16(d + 0x08, (unsigned)p->dpi | 0x8000);
    put_be16(d + 0x0a, (unsigned)p->dpi | 0x8000);
    put_be32(d + 0x0c, (uint32_t)(p->x - s->xs));
    put_be32(d + 0x10, (uint32_t)p->y);
    put_be32(d + 0x14, (uint32_t)s->wx);
    put_be32(d + 0x18, (uint32_t)s->h);
    d[0x1c] = 0x08;             // colour
    d[0x1d] = 24;               // bits per pixel
    d[0x1f] = 0x01;
    d[0x20] = 0xff;
    d[0x21] = 0x81;
    d[0x23] = 0x02;
    d[0x24] = 0x01;
    d[0x30] = 0x01;
    return exec(s);
}

// Like SANE, consume scanner events and refresh status on byte 9, bit 1.
// Button events are not used by the bridge.
static int handle_interrupt(scan_t *s, int timeout_ms)
{
    if (!s->io->read_interrupt) {
        if (timeout_ms > 0)
            sleep_ms(s, timeout_ms);
        return 0;
    }
    uint8_t packet[64];
    int r = s->io->read_interrupt(s->io->ctx, packet, sizeof(packet), timeout_ms);
    if (r == 0 || r == PIXMA_ETIMEDOUT)
        return 0;
    if (r < 0)
        return r;
    if (r > (int)sizeof(packet) || r % 16) {
        LOGW("unexpected scanner interrupt: %d bytes", r);
        return PIXMA_EPROTO;
    }
    if (packet[9] & 0x02) {
        LOGI("scanner interrupt requested status refresh");
        new_cmd(s, CMD_STATUS, 0, 16);
        exec(s);              // advisory event, like SANE
    }
    return 1;
}

// Status byte 0 bit 0 or 1: calibrated (generation >= 3).
static int wait_until_ready(scan_t *s)
{
    uint64_t start = now_ms(s);
    uint8_t status = 0;
    LOGI("waiting for calibration (interrupt IN %s)", s->io->read_interrupt ? "on" : "unavailable");
    for (int polls = 0;; polls++) {
        if (canceled(s))
            return PIXMA_ECANCELED;
        uint64_t elapsed = s->io->now_ms ? now_ms(s) - start : (uint64_t)polls * READY_POLL_MS;
        if (elapsed >= READY_TIMEOUT_MS || (!s->io->now_ms && polls >= READY_TIMEOUT_MS / READY_POLL_MS)) {
            LOGW("scanner never ready: %d polls, %lu ms, last status %02x", polls, (unsigned long)elapsed, status);
            return PIXMA_ETIMEDOUT;
        }
        new_cmd(s, CMD_STATUS_3, 0, 8);
        int err = exec(s);
        if (err < 0)
            return err;
        status = s->cmd[RES_HDR];
        if (status & 0x03) {
            LOGI("scanner ready after %d status polls (status %02x)", polls + 1, status);
            return PIXMA_OK;
        }
        if (polls == 0 || (polls + 1) % 10 == 0)
            LOGI("not ready: status %02x after %d polls", status, polls + 1);
        if (canceled(s))
            return PIXMA_ECANCELED;
        err = handle_interrupt(s, READY_POLL_MS);
        if (err < 0)
            return err;
    }
}

static int start_session(scan_t *s)
{
    int err = exec_short(s, CMD_START_SESSION);
    for (int tries = 10; err == PIXMA_EBUSY && tries > 0; tries--) {
        if (canceled(s))
            return PIXMA_ECANCELED;
        LOGI("scanner busy, retrying");
        sleep_ms(s, 1000);
        err = exec_short(s, CMD_START_SESSION);
    }
    if (err == PIXMA_EBUSY || err == PIXMA_ETIMEDOUT) {
        // maybe hung: empty its output, abort, try once more
        LOGW("scanner hangs? sending abort session");
        drain(s);
        if (canceled(s))
            return PIXMA_ECANCELED;
        exec_short(s, CMD_ABORT_SESSION);
        sleep_ms(s, 500);
        err = exec_short(s, CMD_START_SESSION);
    }
    return err;
}

// ---------------------------------------------------------------------------
// image data

static void feed(scan_t *s, const uint8_t *data, size_t n)
{
    while (n) {
        size_t k = s->raw_line - s->line_fill;
        if (k > n)
            k = n;
        memcpy(s->line + s->line_fill, data, k);
        s->line_fill += k;
        data += k;
        n -= k;
        if (s->line_fill == s->raw_line) {
            s->line_fill = 0;
            if (s->lines < s->h && !s->stop) {
                if (s->line_cb(s->user, s->lines, s->line + 3 * s->xs))
                    s->stop = true;
                s->lines++;
            }
        }
    }
}

// A short USB transfer ends the response even if more data was advertised.
// Do not assume a boundary when a full transfer has invalid framing.
static int image_header(scan_t *s, int got)
{
    s->image_header_pending = false;
    if (got > PIXMA_READ_CHUNK) {
        s->image_unframed = true;
        return PIXMA_EPROTO;
    }
    if (got < RES_HDR)
        return PIXMA_EPROTO;
    int err = map_status(get_be16(s->chunk));
    if (err < 0) {
        s->image_unframed = got >= PIXMA_READ_CHUNK;
        return s->image_unframed ? PIXMA_EPROTO : err;
    }
    if (got < 16)
        return PIXMA_EPROTO;
    uint32_t len = get_be32(s->chunk + 12);
    uint32_t have = (uint32_t)got - 16;
    if (have > len || len > IMAGE_BLOCK_SIZE) {
        s->image_unframed = got >= PIXMA_READ_CHUNK;
        return PIXMA_EPROTO;
    }
    if (have < len && got < PIXMA_READ_CHUNK) {
        LOGW("image block ended early: %u of %u bytes", (unsigned)have, (unsigned)len);
        return PIXMA_EPROTO;
    }
    s->image_left = len - have;
    return PIXMA_OK;
}

// A timed-out IN may still be outstanding on the ESP32. Poll with the exact
// same length, and stop at the end of the reply: an extra IN could block OUT.
static bool finish_image_reply(scan_t *s)
{
    enum { CLEANUP_MS = 2000, MAX_TIMEOUTS = 2 };
    if (s->image_unframed)
        return false;
    uint64_t start = now_ms(s);
    unsigned timeouts = 0, zlp = 0;
    while (s->image_header_pending || s->image_left) {
        uint64_t elapsed = now_ms(s) - start;
        if (elapsed >= CLEANUP_MS)
            return false;
        size_t n = s->image_header_pending || s->image_left > PIXMA_READ_CHUNK
                   ? PIXMA_READ_CHUNK : s->image_left;
        int ms = CLEANUP_MS - (int)elapsed;
        int r = s->io->read(s->io->ctx, s->chunk, n, ms < IO_TIMEOUT_MS ? ms : IO_TIMEOUT_MS);
        if (r == PIXMA_ETIMEDOUT) {
            if (++timeouts >= MAX_TIMEOUTS) return false;
            continue;
        }
        if (r < 0 || (size_t)r > n)
            return false;
        if (!r) {
            if (++zlp <= MAX_ZLP) continue;
            // A ZLP with no header may belong to the preceding command.
            if (s->image_header_pending) return false;
            s->image_left = 0;  // completed short transfer, no live URB
            break;
        }
        zlp = 0;
        if (s->image_header_pending) {
            image_header(s, r);
        } else if ((size_t)r < n) {
            s->image_left = 0;   // a short transfer closed a truncated reply
        } else {
            s->image_left -= (size_t)r;
        }
    }
    return !s->image_unframed;
}

// Reads one image block (read_image_block). Returns its flags or < 0.
static int read_block(scan_t *s, uint8_t last_flags)
{
    uint8_t cmd[CMD_HDR] = {0};
    put_be16(cmd, CMD_READ_IMAGE);
    put_be32(cmd + 12, (last_flags & 0x20) ? 32 + 8 : IMAGE_BLOCK_SIZE + 8);
    int r = write_all(s, cmd, sizeof(cmd));
    if (r < 0) {
        s->image_unframed = true;   // the device may have accepted the command
        return r;
    }
    s->image_header_pending = true;
    int got = read_reply(s, s->chunk, PIXMA_READ_CHUNK);
    if (got <= 0) {
        if (got != PIXMA_ETIMEDOUT && got != PIXMA_ECANCELED)
            s->image_unframed = true;
        return got ? got : PIXMA_EPROTO;
    }
    int err = image_header(s, got);
    if (err < 0)
        return err;
    uint8_t flags = s->chunk[8];
    uint32_t len = get_be32(s->chunk + 12);
    if (flags & ~0x38)
        LOGW("unexpected image block flags %02x", flags);
    feed(s, s->chunk + 16, (size_t)got - 16);
    int tries = RESPONSE_TRIES, zlp = 0;
    while (s->image_left) {
        if (canceled(s) || s->stop)
            return PIXMA_ECANCELED;
        size_t n = s->image_left < PIXMA_READ_CHUNK ? s->image_left : PIXMA_READ_CHUNK;
        r = s->io->read(s->io->ctx, s->chunk, n, IO_TIMEOUT_MS);
        if (r == PIXMA_ETIMEDOUT && --tries > 0)
            continue;
        if (r < 0) {
            if (r != PIXMA_ETIMEDOUT)
                s->image_unframed = true;
            return r;
        }
        if (r == 0) {
            if (++zlp <= MAX_ZLP)
                continue;
            LOGW("missing image payload: %d zero-length packets (%lu bytes left)", zlp, (unsigned long)s->image_left);
            s->image_left = 0;   // completed short transfer, no live URB
            return PIXMA_EPROTO;
        }
        zlp = 0;
        if ((size_t)r > n) {
            s->image_unframed = true;
            return PIXMA_EPROTO;
        }
        s->image_left -= (size_t)r;
        if ((size_t)r < n) {
            LOGW("image block ended early: %u bytes missing", (unsigned)s->image_left);
            s->image_left = 0;
            return PIXMA_EPROTO;
        }
        feed(s, s->chunk, (size_t)r);
    }
    if (canceled(s) || s->stop)
        return PIXMA_ECANCELED;
    if (len == 0)
        sleep_ms(s, EMPTY_BLOCK_MS);    // no data yet
    return flags & 0x38;
}

static int read_image(scan_t *s)
{
    uint8_t flags = 0;
    uint64_t last_progress = now_ms(s);
    unsigned idle_blocks = 0;
    LOGI("reading scanner image");
    while ((flags & 0x28) != 0x28) {    // end of image
        if (canceled(s) || s->stop)
            return PIXMA_ECANCELED;
        int previous_lines = s->lines;
        int r = read_block(s, flags);
        if (r < 0) {
            if (r == PIXMA_ECANCELED && !canceled(s) && !s->stop &&
                !s->image_header_pending && !s->image_left && !s->image_unframed) {
                // Query only after a complete device failure reply, not a local cancel.
                new_cmd(s, CMD_ERROR_INFO, 0, 16);
                exec(s);
            }
            return r;
        }
        flags = (uint8_t)r;
        if (s->lines != previous_lines) {
            if (previous_lines == 0)
                LOGI("received first image line");
            last_progress = now_ms(s);
            idle_blocks = 0;
        } else if ((flags & 0x28) != 0x28 &&
                   (now_ms(s) - last_progress >= IMAGE_IDLE_TIMEOUT_MS ||
                    ++idle_blocks >= IMAGE_IDLE_TIMEOUT_MS / EMPTY_BLOCK_MS)) {
            LOGW("no image progress after %d lines (flags %02x)", s->lines, flags);
            return PIXMA_ETIMEDOUT;
        }
    }
    return PIXMA_OK;
}

// ---------------------------------------------------------------------------

int pixma_scan(const pixma_io_t *io, const pixma_params_t *p, pixma_line_fn line, void *user,
               volatile bool *cancel)
{
    int max_w = PIXMA_MAX_WIDTH_75 * p->dpi / 75, max_h = PIXMA_MAX_HEIGHT_75 * p->dpi / 75;
    if ((p->dpi != 75 && p->dpi != 150 && p->dpi != 300 && p->dpi != 600) || p->x < 0 || p->y < 0 || p->w <= 0 ||
        p->h <= 0 || p->x + p->w > max_w || p->y >= max_h)
        return PIXMA_EINVAL;

    scan_t s = {.io = io, .p = p, .cancel = cancel, .line_cb = line, .user = user};
    s.xs = p->x % 32;
    s.wx = (p->w + s.xs + 31) & ~31;
    s.h = p->h < max_h - p->y ? p->h : max_h - p->y;
    s.raw_line = (size_t)s.wx * 3;
    s.cmd = malloc(CMDBUF_SIZE + 1);
    s.chunk = malloc(PIXMA_READ_CHUNK);
    s.line = malloc(s.raw_line);
    int err = PIXMA_ENOMEM;
    if (!s.cmd || !s.chunk || !s.line)
        goto out;

    LOGI("scan %d dpi, %dx%d at (%d,%d), raw line %d px", p->dpi, p->w, s.h, p->x, p->y, s.wx);
    LOGI("opening scanner job (StartJob)");
    phase(&s, "StartJob");
    err = xml_dialog(&s, XML_START_1, "StartJob");
    if (err < 0)
        goto out;
    LOGI("scanner job accepted; sending ModeShift");
    phase(&s, "ModeShift");
    err = xml_dialog(&s, XML_START_2, "ModeShift");
    if (err < 0)
        goto end_job;

    LOGI("StartJob and ModeShift accepted");
    phase(&s, "interrupt");
    for (int i = 0; i < 8 && s.io->read_interrupt && !canceled(&s); i++) {
        // Like SANE's USB path, allow up to 100 ms for already queued events.
        err = handle_interrupt(&s, 100);
        if (err <= 0)
            break;
    }
    if (err < 0)
        goto end_job;
    if (canceled(&s)) {
        err = PIXMA_ECANCELED;
        goto end_job;
    }
    LOGI("opening scanner session");
    phase(&s, "session");
    err = start_session(&s);
    // from here on the session is aborted at the end, whatever happened
    if (err >= 0) phase(&s, "gamma");
    for (int i = 0; i < 3 && err >= 0; i++)    // SANE sends it three times
        err = send_gamma(&s);
    if (err >= 0) {
        phase(&s, "parameters");
        err = send_scan_param(&s);
    }
    if (err >= 0) {
        LOGI("scanner session and parameters accepted; sending scan start");
        phase(&s, "start_scan");
        err = exec_short(&s, CMD_SCAN_START_3);
    }
    if (err >= 0) {
        phase(&s, "calibration");
        err = wait_until_ready(&s);
    }
    if (err >= 0) {
        sleep_ms(&s, 1000);     // the Windows driver waits 1.5 s, SANE 1 s
        phase(&s, "read_image");
        err = read_image(&s);
        if (err < 0) phase(&s, NULL);
        if (err < 0 && !finish_image_reply(&s)) {
            // The USB owner handles outstanding URBs on close. Do not send
            // another command into a stream with an unresolved reply.
            LOGW("image reply not drained; scanner USB may need reconnecting");
            if (s.io->unsynced) s.io->unsynced(s.io->ctx);
            goto out;
        }
    }
    if (err >= 0 && s.lines < s.h) {
        LOGW("short image: %d of %d lines", s.lines, s.h);
        err = PIXMA_EPROTO;
    }
    LOGI("closing scanner session (%s)", pixma_strerror(err));
    phase(&s, err < 0 ? NULL : "close_session");
    int e2 = exec_short(&s, CMD_ABORT_SESSION);
    if (e2 < 0) {
        LOGW("abort session failed: %s", pixma_strerror(e2));
        if (err >= 0) err = e2;
    }
end_job:
    phase(&s, err < 0 ? NULL : "EndJob");
    e2 = xml_dialog(&s, XML_END, "EndJob");
    if (err >= 0) err = e2;
out:
    if (err < 0) phase(&s, NULL);
    if (err < 0)
        LOGW("scan ended: %s after %d lines", pixma_strerror(err), s.lines);
    free(s.cmd);
    free(s.chunk);
    free(s.line);
    return err < 0 ? err : PIXMA_OK;
}

const char *pixma_strerror(int err)
{
    switch (err) {
    case PIXMA_OK: return "ok";
    case PIXMA_EIO: return "I/O error";
    case PIXMA_ETIMEDOUT: return "timeout";
    case PIXMA_EPROTO: return "protocol error";
    case PIXMA_EBUSY: return "scanner busy";
    case PIXMA_ECANCELED: return "canceled";
    case PIXMA_ENOMEM: return "out of memory";
    case PIXMA_EINVAL: return "invalid parameters";
    default: return "error";
    }
}
