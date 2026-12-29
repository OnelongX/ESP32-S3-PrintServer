// Bounded synthetic LBP3000 peer for QEMU only. This models the transaction
// boundaries and counters, not the physical USB device or the Hi-SCoA decoder.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef enum {
    CAPT_PEER_OK, CAPT_PEER_NO_IDENT, CAPT_PEER_SHORT_XSTATUS, CAPT_PEER_SHORT_JOB_ID, CAPT_PEER_REJECT_RESERVE
} qemu_capt_fault_t;

typedef struct {
    qemu_capt_fault_t fault;
    uint8_t prefix[8], reply[42];
    size_t seen, total, reply_len, reply_pos;
    uint16_t cmd, decoded, printed;
    unsigned reads, setups, fired, ended, errors;
    bool uninit, page_open, raster_seen;
} qemu_capt_peer_t;

static void qemu_capt_begin(qemu_capt_peer_t *p, qemu_capt_fault_t fault)
{
    // With only short acknowledgements the driver numbers pages locally.
    uint16_t base = fault == CAPT_PEER_SHORT_XSTATUS ? 0 : 7;
    *p = (qemu_capt_peer_t){.fault = fault, .uninit = true, .decoded = base, .printed = base};
}

static void qemu_capt_put16(uint8_t *dst, uint16_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
}

static int qemu_capt_packet(qemu_capt_peer_t *p)
{
    size_t n = 6;
    // Each control command has to consume the previous reply first.
    if (p->reply_pos != p->reply_len || p->ended)
        goto invalid;
    switch (p->cmd) {
    case 0xa1a1: // Identify; vary the payload size and split after six bytes.
        if (p->fault == CAPT_PEER_NO_IDENT)
            return 0;
        n = 14;
        break;
    case 0xa2a0:
        n = p->fault == CAPT_PEER_SHORT_JOB_ID ? 6 : 8;
        break;
    case 0xe0a0:
        break;
    case 0xa0a8:
        n = p->fault == CAPT_PEER_SHORT_XSTATUS ? 6 : sizeof(p->reply);
        break;
    case 0xa3a2: case 0xe0a3: case 0xe0a2: case 0xe0a4: case 0xe1a1:
        break;
    case 0xe0a5:
        p->uninit = false;
        break;
    case 0xe0a6:
        if (p->total != 6 || p->prefix[4] || p->prefix[5] || p->setups)
            goto invalid;
        ++p->setups;
        break;
    case 0xd0a9:
        if (p->setups != 1 || p->uninit || p->page_open || p->decoded != p->printed)
            goto invalid;
        p->page_open = true;
        p->raster_seen = false;
        if (p->fault == CAPT_PEER_SHORT_XSTATUS)
            break;
        return 0;
    case 0xc0a0:
        if (!p->page_open || p->total <= 4)
            goto invalid;
        p->raster_seen = true;
        if (p->fault == CAPT_PEER_SHORT_XSTATUS)
            break;
        return 0;
    case 0xc0a4:
        if (!p->page_open || !p->raster_seen || p->total != 4)
            goto invalid;
        p->page_open = false;
        ++p->decoded;
        if (p->fault == CAPT_PEER_SHORT_XSTATUS)
            break;
        return 0;
    case 0xe0a7:
        if (p->total != 6 || p->decoded == p->printed ||
            (p->prefix[4] | (p->prefix[5] << 8)) != p->decoded)
            goto invalid;
        p->printed = p->decoded;
        ++p->fired;
        break;
    case 0xe0a9:
        if (!p->fired || p->printed != p->decoded || p->total != 6 ||
            p->prefix[4] != 0x34 || p->prefix[5] != 0x12)
            goto invalid;
        ++p->ended;
        break;
    default:
        goto invalid;
    }
    memset(p->reply, 0, sizeof(p->reply));
    qemu_capt_put16(p->reply, p->cmd);
    qemu_capt_put16(p->reply + 2, (uint16_t)n);
    if (p->cmd == 0xa2a0 && n >= 8) {
        if (p->fault == CAPT_PEER_REJECT_RESERVE)
            p->reply[4] = 0x80;
        qemu_capt_put16(p->reply + 6, 0x1234);
    }
    if (p->cmd == 0xe0a0 || p->cmd == 0xa0a8)
        qemu_capt_put16(p->reply + 4, p->uninit ? 0x30 : 0);
    if (p->cmd == 0xa0a8 && n == sizeof(p->reply)) {
        qemu_capt_put16(p->reply + 18, p->decoded);
        qemu_capt_put16(p->reply + 22, p->printed);
        qemu_capt_put16(p->reply + 24, p->printed);
        qemu_capt_put16(p->reply + 38, p->decoded);
    }
    p->reply_pos = 0;
    p->reply_len = n;
    return 0;
invalid:
    ++p->errors;
    return -1;
}

static int qemu_capt_write(qemu_capt_peer_t *p, const uint8_t *buf, size_t len)
{
    while (len--) {
        if (p->seen < sizeof(p->prefix))
            p->prefix[p->seen] = *buf;
        ++buf;
        if (++p->seen == 4) {
            p->cmd = p->prefix[0] | (p->prefix[1] << 8);
            p->total = p->prefix[2] | (p->prefix[3] << 8);
            if (p->total < 4 || p->total > (p->cmd == 0xc0a0 ? 0xff00 + 4 : 16384)) {
                ++p->errors;
                return -1;
            }
        }
        if (p->seen == p->total && p->seen >= 4) {
            if (qemu_capt_packet(p))
                return -1;
            p->seen = p->total = 0;
        }
    }
    return 0;
}

static int qemu_capt_read(qemu_capt_peer_t *p, uint8_t *buf, size_t cap)
{
    ++p->reads;
    size_t n = p->reply_len - p->reply_pos;
    if (p->reply_pos < 6 && n > 6 - p->reply_pos)
        n = 6 - p->reply_pos;
    if (n > cap)
        n = cap;
    memcpy(buf, p->reply + p->reply_pos, n);
    p->reply_pos += n;
    return (int)n;
}
