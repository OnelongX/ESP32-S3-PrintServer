// Portable brscan4 USB raster path. Protocol references and tested models
// are listed in docs/brother-web-scan.md. No Brother binary is linked.
#include "brother_scan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#define IN_CHUNK 4096
#define READ_MS 500
#define EMPTY_MS 20
#define WARMUP_MS 30000
#define IDLE_MS 5000
#define ROW_PAD 32

static void *image_alloc(size_t n)
{
#ifdef ESP_PLATFORM
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p)
        return p;
#endif
    return malloc(n);
}

typedef struct {
    const pixma_io_t *io;
    volatile bool *cancel;
    uint8_t *buf;
    size_t pos, end;
    int limit_ms;
    brother_reject_fn rejected;
    brother_rejection_t detail;
    brother_wait_t wait;
} pipe_t;

static void phase(const pixma_io_t *io, const char *name)
{
    if (io->phase) io->phase(io->ctx, name);
}

static bool canceled(const pipe_t *v)
{
    return v->cancel && *v->cancel;
}

static int reject(pipe_t *v, brother_reject_t reason, int actual, int expected)
{
    if (v->rejected) {
        v->detail.reason = reason;
        v->detail.actual = actual;
        v->detail.expected = expected;
        v->rejected(&v->detail);
    }
    return PIXMA_EPROTO;
}

static int refill(pipe_t *v)
{
    v->wait.zlp = v->wait.polls = 0;
    for (int waited = 0; waited < v->limit_ms;) {
        if (canceled(v))
            return PIXMA_ECANCELED;
        int n = v->io->read(v->io->ctx, v->buf, IN_CHUNK, READ_MS);
        if (n > 0) {
            if (n > IN_CHUNK)
                return reject(v, BR_USB_SIZE, n, IN_CHUNK);
            v->pos = 0;
            v->end = (size_t)n;
            return 0;
        }
        if (n == PIXMA_ETIMEDOUT) {
            ++v->wait.polls;
            waited += READ_MS;
        } else if (n == 0) {
            ++v->wait.zlp;
            v->io->sleep_ms(v->io->ctx, EMPTY_MS);
            waited += EMPTY_MS;
        } else {
            return PIXMA_EIO;
        }
    }
    return PIXMA_ETIMEDOUT;
}

static int take(pipe_t *v, brother_field_t field, uint8_t *data, size_t len)
{
    v->wait.field = field;
    while (len) {
        if (canceled(v))
            return PIXMA_ECANCELED;
        if (v->pos == v->end) {
            v->wait.missing = (int)len;
            int r = refill(v);
            if (r)
                return r;
        }
        size_t n = v->end - v->pos;
        if (n > len)
            n = len;
        memcpy(data, v->buf + v->pos, n);
        data += n;
        v->pos += n;
        len -= n;
    }
    return 0;
}

static int send(const pixma_io_t *io, const char *cmd, size_t len)
{
    int n = io->write(io->ctx, (const uint8_t *)cmd, len, 2000);
    return n == (int)len ? 0 : n < 0 ? n : PIXMA_EIO;
}

// ESC I reply: a two- or three-byte binary prefix, then comma-separated
// Xdpi, Ydpi, flags, bed width, maximum dots/row, bed height, max rows.
static bool parse_geometry(const uint8_t *buf, size_t n, int g[7])
{
    if (n < 4)
        return false;
    // The third prefix byte in the newer reply is the high length byte.
    size_t j = buf[2] >= '0' && buf[2] <= '9' ? 2 : 3;
    for (int i = 0; i < 7; ++i) {
        if (j >= n || buf[j] < '0' || buf[j] > '9')
            return false;
        int value = 0;
        do {
            value = value * 10 + buf[j++] - '0';
            if (value > 20000)
                return false;
        } while (j < n && buf[j] >= '0' && buf[j] <= '9');
        if (i < 6 && (j >= n || buf[j++] != ','))
            return false;
        g[i] = value;
    }
    return g[0] >= 50 && g[0] <= 600 && g[1] >= 50 && g[1] <= 600 && g[4] > 0 && g[6] > 0;
}

static int query_geometry(pipe_t *v, int dpi, int g[7])
{
    char cmd[64];
    int n = snprintf(cmd, sizeof(cmd), "\x1bI\nR=%d,%d\nM=CGRAY\n\x80", dpi, dpi);
    if (n <= 0 || n >= (int)sizeof(cmd))
        return PIXMA_EINVAL;
    int r = send(v->io, cmd, (size_t)n);
    if (r)
        return r;
    uint8_t reply[96];
    size_t used = 0;
    for (;;) {
        r = refill(v);
        if (r)
            return r;
        if (v->end > sizeof(reply) - used)
            return PIXMA_EPROTO;
        memcpy(reply + used, v->buf, v->end);
        used += v->end;
        // The binary prefix can contain zero; only check the ASCII portion.
        if (used > 3 && (memchr(reply + 3, 0, used - 3) ||
                         memchr(reply + 3, '\n', used - 3) || reply[used - 1] == 0x80))
            break;
    }
    v->pos = v->end = 0;
    return parse_geometry(reply, used, g) ? 0 : PIXMA_EPROTO;
}

static int unpack(uint8_t *row, size_t cap, const uint8_t *src, size_t n, bool packed, pipe_t *v)
{
    if (!packed) {
        if (n > cap)
            return reject(v, BR_ROW_CAP, (int)n, (int)cap);
        memcpy(row, src, n);
        return (int)n;
    }
    size_t out = 0;
    while (n) {
        unsigned code = *src++;
        --n;
        if (code == 128)
            continue;
        size_t count = code < 128 ? code + 1 : 257 - code;
        size_t need = code < 128 ? count : 1;
        if (need > n)
            return reject(v, BR_PACKBITS, (int)n, (int)need);
        if (count > cap - out)
            return reject(v, BR_ROW_CAP, (int)(out + count), (int)cap);
        if (code < 128)
            memcpy(row + out, src, count);
        else
            memset(row + out, *src, count);
        src += need;
        n -= need;
        out += count;
    }
    return (int)out;
}

static uint8_t clip(int x)
{
    return x < 0 ? 0 : x > 255 ? 255 : (uint8_t)x;
}

typedef struct {
    const pixma_params_t *p;
    int xdpi, ydpi, left, top, right, bottom;
    int row, y, plane_len;
    unsigned planes;
    size_t stride;
    uint8_t *raw, *rgb;
    pixma_line_fn line;
    void *user;
} image_t;

static int emit(image_t *a, int count, int kind)
{
    const pixma_params_t *p = a->p;
    int y = a->row++ + a->top;
    if (y >= a->bottom || a->y == p->h)
        return 0; // some scanners pad the page to a whole strip
    int stop = a->y;
    while (stop < p->h && (p->y + stop) * a->ydpi / p->dpi <= y)
        ++stop;
    if (stop == a->y)
        return 0;
    memset(a->rgb, 255, (size_t)p->w * 3);
    const uint8_t *yy = a->raw + a->stride, *cb = yy + a->stride;
    for (int x = 0; x < p->w && count; ++x) {
        int sx = (p->x + x) * a->xdpi / p->dpi - a->left;
        if (sx < 0 || sx >= count || sx >= a->right - a->left)
            continue;
        uint8_t *d = a->rgb + (size_t)x * 3;
        if (kind == 0x10) {
            memcpy(d, a->raw + sx * 3, 3);
        } else if (kind == 0x14) {
            d[0] = a->raw[sx * 3 + 2]; d[1] = a->raw[sx * 3 + 1]; d[2] = a->raw[sx * 3];
        } else {
            // brscan4 planar records: 0x08 luma, 0x04 Cr, 0x0c Cb.
            int l = yy[sx], u = (int)cb[sx] - 128, v = (int)a->raw[sx] - 128;
            d[0] = clip(l + (359 * v + 128) / 256);
            d[1] = clip(l - (88 * u + 183 * v + 128) / 256);
            d[2] = clip(l + (454 * u + 128) / 256);
        }
    }
    for (; a->y < stop; ++a->y)
        if (a->line(a->user, a->y, a->rgb))
            return PIXMA_ECANCELED;
    return 0;
}

static int read_image(pipe_t *v, image_t *a, uint8_t *packet, size_t packet_cap)
{
    int wire_height = a->bottom - a->top;
    int wire_width = a->right - a->left;
    int records = 0;
    bool wrapped = false;
    for (;;) {
        v->detail = (brother_rejection_t){.row = a->row, .header = -1, .declared = -1};
        v->wait.row = a->row; v->wait.planes = (int)a->planes;
        uint8_t hdr;
        int r = take(v, BR_HEADER, &hdr, 1);
        if (r == PIXMA_ETIMEDOUT && a->row >= wire_height && !a->planes &&
            v->wait.zlp && !v->wait.polls)
            break;  // some revisions finish with repeated zero-length USB packets
        if (r)
            return r;
        v->detail.header = hdr;
        if (hdr == 0x80 || hdr == 0x81)
            break;
        if (hdr == 0x82 && wrapped) {
            // MFC-7360 sends a three-byte status; DCP-1510 captures contain
            // the same status plus four zeros. Both use LE16 size and a
            // separate 0x80 marker. Never accept a timeout within the trailer.
            static const uint8_t ok[] = {1,0,0x84,0,0,0,0};
            uint8_t size[2], status[sizeof(ok)], end;
            if ((r = take(v, BR_TRAILER_LENGTH, size, sizeof(size))))
                return r;
            const int n = size[0] | ((int)size[1] << 8);
            v->detail.declared = n;
            if (n != 3 && n != (int)sizeof(ok))
                return reject(v, BR_TRAILER_SIZE, n, sizeof(ok));
            if ((r = take(v, BR_TRAILER_STATUS_BYTES, status, (size_t)n)))
                return r;
            for (int i = 0; i < n; ++i)
                if (status[i] != ok[i])
                    return reject(v, BR_TRAILER_STATUS, i + 1, n);
            if ((r = take(v, BR_TRAILER_MARKER, &end, 1)))
                return r;
            if (end != 0x80)
                return reject(v, BR_TRAILER_END, end, 0x80);
            if (a->planes) return reject(v, BR_END_PLANES, a->planes, 7);
            // Keep the existing one-row bed-edge exception for the known
            // long form only. The 7360 short form requires every wire row.
            if (a->row < wire_height && !(n == (int)sizeof(ok) && a->row > 0 &&
                                          a->row == wire_height-1 && a->bottom == v->wait.bed_max))
                return reject(v, BR_SHORT_PAGE, a->row, wire_height);
            break;
        }
        if (hdr & 0x80)
            return hdr == 0x83 || hdr == 0xe3 ? PIXMA_ECANCELED : PIXMA_EIO;
        if (++records > 3 * (wire_height + ROW_PAD))
            return reject(v, BR_RECORD_LIMIT, records, 3 * (wire_height + ROW_PAD));
        if (!hdr) { // one entirely white row
            if (a->planes)
                return reject(v, BR_WHITE_PLANES, a->planes, 7);
            r = emit(a, 0, 0);
            if (r)
                return r;
            v->limit_ms = IDLE_MS;
            continue;
        }
        uint8_t size[2];
        if ((r = take(v, BR_LENGTH, size, sizeof(size))))
            return r;
        size_t n = size[0] | ((size_t)size[1] << 8);
        // brscan4 wrapped, uncompressed Cr/Y/Cb records. The first LE16
        // counts metadata, not samples. Consume exactly the observed framing;
        // never search for a header or reuse the prefix as pixel data.
        if (hdr & 0x40) {
            if (hdr != 0x44 && hdr != 0x48 && hdr != 0x4c)
                return reject(v, BR_KIND, hdr, 0);
            wrapped = true;
            uint8_t wrapper[7];
            if (n != sizeof(wrapper))
                return reject(v, BR_WRAPPER_SIZE, (int)n, sizeof(wrapper));
            if ((r = take(v, BR_WRAPPER, wrapper, sizeof(wrapper))) || (r = take(v, BR_INNER_LENGTH, size, sizeof(size))))
                return r;
            n = size[0] | ((size_t)size[1] << 8);
        }
        v->detail.declared = (int)n;
        if (!n || n > packet_cap)
            return reject(v, BR_PACKET_SIZE, (int)n, (int)packet_cap);
        if ((r = take(v, BR_PAYLOAD, packet, n)))
            return r;
        int kind = hdr & 0x1c;
        bool interleaved = kind == 0x10 || kind == 0x14;
        unsigned plane = (unsigned)(kind / 4);
        if (!interleaved && (plane < 1 || plane > 3))
            return reject(v, BR_KIND, kind, 0);
        if (interleaved && a->planes)
            return reject(v, BR_MIXED, a->planes, 7);
        size_t component = interleaved ? 0 : plane - 1;
        size_t cap = interleaved ? 3 * a->stride : a->stride;
        int len = unpack(a->raw + component * a->stride, cap, packet, n, (hdr & 3) == 2, v);
        if (len < 0)
            return len;
        if (interleaved && len % 3)
            return reject(v, BR_RGB_SIZE, len, 3);
        int dots = interleaved ? len / 3 : len;
        if (dots < wire_width - ROW_PAD || dots > wire_width + ROW_PAD)
            return reject(v, BR_WIDTH, dots, wire_width);
        if (!interleaved) {
            if (a->planes & (1u << component))
                return reject(v, BR_DUP_PLANE, a->planes, 1u << component);
            if (a->planes && dots != a->plane_len)
                return reject(v, BR_PLANE_WIDTH, dots, a->plane_len);
            a->planes |= 1u << component;
            a->plane_len = dots;
            if (a->planes != 7)
                continue;
            a->planes = 0;
        }
        if ((r = emit(a, dots, kind)))
            return r;
        v->limit_ms = IDLE_MS;
    }
    // A small alignment difference is normal at the edge of the scan area;
    // do not accept an empty or substantially truncated scan as success.
    if (a->planes)
        return reject(v, BR_END_PLANES, a->planes, 7);
    if (a->row < wire_height - 2 || !a->row)
        return reject(v, BR_SHORT_PAGE, a->row, wire_height);
    memset(a->rgb, 255, (size_t)a->p->w * 3);
    for (; a->y < a->p->h; ++a->y)
        if (a->line(a->user, a->y, a->rgb))
            return PIXMA_ECANCELED;
    return 0;
}

int brother_scan(const brother_scan_io_t *io, const pixma_params_t *p, pixma_line_fn line, void *user,
                 volatile bool *cancel)
{
    if (!io || !p || !line || !io->session || !io->bulk.read || !io->bulk.write || !io->bulk.sleep_ms ||
        (p->dpi != 75 && p->dpi != 150 && p->dpi != 300 && p->dpi != 600) ||
        p->w < 1 || p->h < 1 || p->x < 0 || p->y < 0 || p->w > 5104 || p->h > 7024 ||
        p->x > 5104 - p->w || p->y > 7024 - p->h)
        return PIXMA_EINVAL;
    pipe_t v = {.io = &io->bulk, .cancel = cancel, .buf = image_alloc(IN_CHUNK), .limit_ms = IDLE_MS};
    if (!v.buf)
        return PIXMA_ENOMEM;
    uint8_t reply[5];
    uint8_t *mem = NULL;
    bool opened = false, started = false;
    int r = PIXMA_ECANCELED;
    if (canceled(&v))
        goto done;
    phase(v.io, "brother_open");
    int n = io->session(v.io->ctx, 1, reply);
    if (n < 0) {
        r = n;
        goto done;
    }
    opened = true;
    if (n != 5 || reply[0] != 5 || reply[1] != 0x10 || reply[2] != 1 || reply[3] != 2 || reply[4] != 0) {
        r = PIXMA_EBUSY;
        goto done;
    }
    // An unsolicited idle IN may remain in flight after its software timeout.
    // Start a fresh session with the geometry request, and only then read its
    // reply. Never clear pending DMA state or resend a USB command here.
    if (canceled(&v)) goto done;
    phase(v.io, "brother_geometry");
    int g[7];
    r = query_geometry(&v, p->dpi, g);
    if (r)
        goto done;
    image_t a = {.p = p, .xdpi = g[0], .ydpi = g[1], .line = line, .user = user};
    a.left = (p->x * a.xdpi / p->dpi) & ~15;
    a.top = p->y * a.ydpi / p->dpi;
    a.right = ((p->x + p->w) * a.xdpi + p->dpi - 1) / p->dpi;
    a.bottom = ((p->y + p->h) * a.ydpi + p->dpi - 1) / p->dpi;
    a.right = (a.right + 15) & ~15;
    if (a.right > g[4]) a.right = g[4];
    if (a.bottom > g[6]) a.bottom = g[6];
    if (a.right <= a.left || a.bottom <= a.top || a.right > 5200 || a.bottom > 7300) {
        r = PIXMA_EINVAL;
        goto done;
    }
    // The whole-mm bed extent and integer max row count can differ by one
    // dot of rounding. Only trim when the request actually reaches that edge;
    // never infer a missing strip from the number of lines received.
    int mm_rows = g[5] * a.ydpi * 10 / 254;
    if (a.bottom == g[6] && mm_rows == g[6]-1 && mm_rows > a.top &&
        (g[5] * a.ydpi * 10) % 254 != 0)
        a.bottom = mm_rows;
    v.wait.bed_mm = g[5]; v.wait.bed_max = g[6]; v.wait.goal = a.bottom - a.top;
    a.stride = (size_t)(a.right - a.left + ROW_PAD);
    size_t packet_cap = a.stride * 6 + 16; // worst PackBits payload including repeat headers
    mem = image_alloc(packet_cap + a.stride * 3 + (size_t)p->w * 3);
    if (!mem) {
        r = PIXMA_ENOMEM;
        goto done;
    }
    a.raw = mem + packet_cap;
    a.rgb = a.raw + a.stride * 3;
    if (canceled(&v)) {
        r = PIXMA_ECANCELED;
        goto done;
    }
    phase(v.io, "brother_start");
    char cmd[160];
    n = snprintf(cmd, sizeof(cmd), "\x1bX\nR=%d,%d\nM=CGRAY\nC=NONE\nB=50\nN=50\n"
                 "A=%d,%d,%d,%d\nS=NORMAL_SCAN\nP=0\n\x80",
                 a.xdpi, a.ydpi, a.left, a.top, a.right, a.bottom);
    if (n <= 0 || n >= (int)sizeof(cmd)) {
        r = PIXMA_EINVAL;
        goto done;
    }
    started = true; // also cancel after a short/failed write
    r = send(v.io, cmd, (size_t)n);
    if (!r) {
        phase(v.io, "brother_read");
        v.limit_ms = WARMUP_MS;
        v.rejected = io->rejected;
        r = read_image(&v, &a, mem, packet_cap);
        if (r == PIXMA_ETIMEDOUT && io->stalled) io->stalled(&v.wait);
    }
done:
    if (r) phase(v.io, NULL); // latch stage and endpoint before cancel/close
    if (started && r != 0)
        (void)send(v.io, "\x1bR", 2);
    if (opened) {
        if (!r) phase(v.io, "brother_close");
        int closed = io->session(v.io->ctx, 2, reply);
        if (!r && closed != 5) {
            r = closed < 0 ? closed : PIXMA_EIO;
            phase(v.io, NULL);
        }
    }
    free(mem);
    free(v.buf);
    return r;
}
