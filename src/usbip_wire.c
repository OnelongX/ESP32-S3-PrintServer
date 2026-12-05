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
        return ep == 0 && dir == 0;
    }
    if (cmd != USBIP_CMD_SUBMIT) return false;
    r->length = be32(in + 24);
    // Linux specifies -1 for non-ISO, some implementations send zero.
    uint32_t packets = be32(in + 32);
    if (r->length > USBIP_MAX_PAYLOAD || (packets && packets != UINT32_MAX)) return false;
    r->flags = be32(in + 20);
    memcpy(r->setup, in + 40, 8);
    if (!ep) {
        unsigned size = r->setup[6] | (r->setup[7] << 8);
        // For control with no data the direction bit does not affect framing.
        if (size != r->length || (size && r->in != ((r->setup[0] & 0x80) != 0)))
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
