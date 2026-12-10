#include "usbip_wire.h"

#include <string.h>

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void put16(uint8_t *p, uint16_t x)
{
    p[0] = x >> 8;
    p[1] = x;
}

void usbip_put32(uint8_t *p, uint32_t x)
{
    p[0] = x >> 24;
    p[1] = x >> 16;
    p[2] = x >> 8;
    p[3] = x;
}

uint16_t usbip_operation(const uint8_t in[8])
{
    uint16_t op = be16(in + 2);
    return be16(in) == USBIP_VERSION && !be32(in + 4) &&
           (op == USBIP_REQ_LIST || op == USBIP_REQ_IMPORT) ? op : 0;
}

void usbip_operation_reply(uint8_t out[8], uint16_t op, uint32_t status)
{
    put16(out, USBIP_VERSION);
    put16(out + 2, op & 0x7fff);
    usbip_put32(out + 4, status);
}

bool usbip_busid_matches(const uint8_t in[USBIP_BUSID_SIZE])
{
    static const uint8_t expected[USBIP_BUSID_SIZE] = USBIP_BUSID;
    return !memcmp(in, expected, sizeof(expected));
}

void usbip_device_encode(uint8_t out[USBIP_DEVICE_SIZE], const usbip_device_t *d)
{
    static const char path[] = "/sys/devices/platform/oneprint/usb1/" USBIP_BUSID;
    memset(out, 0, USBIP_DEVICE_SIZE);
    memcpy(out, path, sizeof(path));
    memcpy(out + 256, USBIP_BUSID, sizeof(USBIP_BUSID));
    usbip_put32(out + 288, 1);
    usbip_put32(out + 292, d->devnum);
    usbip_put32(out + 296, d->speed);
    put16(out + 300, d->vid);
    put16(out + 302, d->pid);
    put16(out + 304, d->release);
    out[306] = d->cls;
    out[307] = d->subclass;
    out[308] = d->protocol;
    out[309] = d->config;
    out[310] = d->configs;
    out[311] = d->interfaces;
}

bool usbip_request_decode(const uint8_t in[USBIP_HEADER], uint32_t devid, usbip_request_t *r)
{
    uint32_t cmd = be32(in), dir = be32(in + 12), ep = be32(in + 16);
    if (be32(in + 8) != devid || dir > 1 || ep > 15) return false;
    *r = (usbip_request_t){.command = cmd, .seq = be32(in + 4), .ep = ep, .in = dir != 0};
    if (cmd == USBIP_CMD_UNLINK) {
        r->unlink_seq = be32(in + 20);
        // An unlink may target any endpoint the client submitted, not just
        // EP0. Rejecting a bulk cancellation would close the whole tunnel.
        return true;
    }
    if (cmd != USBIP_CMD_SUBMIT) return false;
    r->length = be32(in + 24);
    // Linux specifies -1 for non-ISO, some implementations send zero.
    uint32_t packets = be32(in + 32);
    // Bulk transfers are streamed, so their transfer buffer may be much larger
    // than the control limit; usbprint puts a whole test page in one OUT URB.
    uint32_t limit = ep ? USBIP_MAX_BULK : USBIP_MAX_PAYLOAD;
    if (r->length > limit || (packets && packets != UINT32_MAX)) return false;
    r->flags = be32(in + 20);
    memcpy(r->setup, in + 40, 8);
    if (!ep) {
        unsigned size = r->setup[6] | (r->setup[7] << 8);
        // For control with no data the direction bit does not affect framing.
        // Windows usbprint submits a 1024-byte transfer buffer for a 4-byte
        // GET_DEVICE_ID probe: the buffer may be larger than wLength, but it
        // must never be smaller.
        if (size > r->length || (size && r->in != ((r->setup[0] & 0x80) != 0)))
            r->rejection = -UIP_EINVAL;
        else if (size > USBIP_MAX_CONTROL)
            r->rejection = -UIP_EOPNOTSUPP;
    }
    return true;
}

void usbip_transfer_reply(uint8_t out[USBIP_HEADER], uint32_t cmd, uint32_t seq, int status, uint32_t actual)
{
    memset(out, 0, USBIP_HEADER);
    usbip_put32(out, cmd);
    usbip_put32(out + 4, seq);
    usbip_put32(out + 20, (uint32_t)status);
    if (cmd == USBIP_RET_SUBMIT) {
        usbip_put32(out + 24, actual);
        usbip_put32(out + 32, UINT32_MAX);
    }
}

unsigned usbip_printer_id_encode(uint8_t *out, unsigned capacity, const char *id, unsigned max_length)
{
    if (!out || !id || !id[0] || capacity < 2) return 0;
    size_t len = strlen(id);
    if (len > capacity - 2) len = capacity - 2;
    if (len > 0xFFFFu) len = 0xFFFFu;
    unsigned total = (unsigned)len + 2;
    // usbprint reads this prefix as the length of the IEEE 1284 string, then
    // reads that many bytes after the two prefix bytes and appends a NUL. The
    // value is the string length, not the transfer length; Windows verified
    // USBPRINT\BrotherMFC-7470D with 0x0050 for an 80-byte ID.
    out[0] = (uint8_t)(len >> 8);
    out[1] = (uint8_t)len;
    memcpy(out + 2, id, len);
    // A control IN must never return more than its wLength.
    return total < max_length ? total : max_length;
}

static const char kPjlEoj[] = "@PJL EOJ";
static const char kPsEof[] = "%%EOF";
static const char kPsMagic[] = "%!PS";

void usbip_eoj_reset(usbip_eoj_t *e)
{
    if (e) *e = (usbip_eoj_t){0};
}

bool usbip_eoj_feed(usbip_eoj_t *e, const uint8_t *data, size_t len)
{
    if (!e || !data) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned c = data[i];
        unsigned lower = c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c;
        if (lower == (unsigned char)kPjlEoj[e->match]) {
            if (++e->match == sizeof(kPjlEoj) - 1) {
                e->seen = true;
                e->ps = false;
                e->match = 0;
            }
        } else {
            e->match = lower == (unsigned char)kPjlEoj[0] ? 1 : 0;
        }
        // PostScript's DSC trailer is case sensitive and only five bytes. It
        // is only meaningful after a %!PS magic: a PCL or binary stream may
        // contain "%%EOF" by chance, and must not be closed early.
        if (e->ps_state == 0) {
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                // tolerate leading whitespace before the magic
            } else if (c == (unsigned char)kPsMagic[0]) {
                e->ps_state = 1;
                e->ps_head = 1;
            } else {
                e->ps_state = 2;
            }
        } else if (e->ps_state == 1 && e->ps_head < sizeof(kPsMagic) - 1) {
            if (c == (unsigned char)kPsMagic[e->ps_head]) ++e->ps_head;
            else e->ps_state = 2;
        }
        if (e->ps_state == 1 && e->ps_head >= sizeof(kPsMagic) - 1) {
            if (c == (unsigned char)kPsEof[e->ps_match]) {
                if (++e->ps_match == sizeof(kPsEof) - 1) {
                    e->seen = true;
                    e->ps = true;
                    e->ps_match = 0;
                }
            } else {
                e->ps_match = c == (unsigned char)kPsEof[0] ? 1 : 0;
            }
        }
    }
    return e->seen;
}

unsigned usbip_config_printer_only(uint8_t *out, unsigned cap, const uint8_t *cfg,
                                   unsigned cfg_len, unsigned printer_if)
{    if (!out || !cfg || cfg_len < 9 || cfg[0] < 9 || cfg[1] != 2 || cap < 9) return 0;
    unsigned total = (unsigned)cfg[2] | ((unsigned)cfg[3] << 8);
    if (total > cfg_len) total = cfg_len;
    for (unsigned p = 9; p + 2 <= total;) {
        unsigned len = cfg[p];
        if (len < 2 || p + len > total) return 0;
        if (cfg[p + 1] != 4 || cfg[p + 2] != printer_if || cfg[p + 3] != 0) {
            p += len;
            continue;
        }
        if (len < 9) return 0;
        unsigned endpoints = cfg[p + 4];
        if (9 + len > cap) return 0;
        memcpy(out, cfg, 9);
        memcpy(out + 9, cfg + p, len);
        out[9 + 2] = 0; // bInterfaceNumber: the printer is always interface 0
        unsigned n = 9 + len;
        p += len;
        unsigned copied = 0;
        while (copied < endpoints && p + 2 <= total) {
            unsigned elen = cfg[p];
            if (elen < 2 || p + elen > total || cfg[p + 1] != 5) return 0;
            if (n + elen > cap) return 0;
            memcpy(out + n, cfg + p, elen);
            n += elen;
            p += elen;
            ++copied;
        }
        if (copied != endpoints) return 0;
        out[2] = (uint8_t)n;
        out[3] = (uint8_t)(n >> 8);
        out[4] = 1;
        return n;
    }
    return 0;
}

// Copy one alt-0 interface (descriptor + endpoints) to out, renumbering it.
// Returns false for a malformed config or a missing interface.
static bool copy_interface(uint8_t *out, unsigned *n, unsigned cap,
                           const uint8_t *cfg, unsigned total,
                           unsigned ifnum, unsigned new_if)
{
    for (unsigned p = 9; p + 2 <= total;) {
        unsigned len = cfg[p];
        if (len < 2 || p + len > total) return false;
        if (cfg[p + 1] == 4 && cfg[p + 2] == ifnum && cfg[p + 3] == 0) {
            if (len < 9 || *n + len > cap) return false;
            unsigned endpoints = cfg[p + 4];
            memcpy(out + *n, cfg + p, len);
            out[*n + 2] = (uint8_t)new_if;
            *n += len;
            p += len;
            unsigned copied = 0;
            while (copied < endpoints && p + 2 <= total) {
                unsigned elen = cfg[p];
                if (elen < 2 || p + elen > total || cfg[p + 1] != 5) return false;
                if (*n + elen > cap) return false;
                memcpy(out + *n, cfg + p, elen);
                *n += elen;
                p += elen;
                ++copied;
            }
            return copied == endpoints;
        }
        p += len;
    }
    return false;
}

// Export the printer interface followed by one scanner interface. The remote
// host sees interface 0 as the printer and interface 1 as the scanner, which
// is what the vendor scanner drivers expect. Printer-only builds keep using
// usbip_config_printer_only().
unsigned usbip_config_printer_scanner(uint8_t *out, unsigned cap, const uint8_t *cfg,
                                      unsigned cfg_len, unsigned printer_if, unsigned scanner_if)
{
    if (!out || !cfg || cfg_len < 9 || cfg[0] < 9 || cfg[1] != 2 || cap < 9) return 0;
    if (printer_if == scanner_if) return 0;
    unsigned total = (unsigned)cfg[2] | ((unsigned)cfg[3] << 8);
    if (total > cfg_len) total = cfg_len;
    memcpy(out, cfg, 9);
    unsigned n = 9;
    if (!copy_interface(out, &n, cap, cfg, total, printer_if, 0)) return 0;
    if (!copy_interface(out, &n, cap, cfg, total, scanner_if, 1)) return 0;
    out[2] = (uint8_t)n;
    out[3] = (uint8_t)(n >> 8);
    out[4] = 2;
    return n;
}
