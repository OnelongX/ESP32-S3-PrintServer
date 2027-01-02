#include "raw9100_session.h"
#include <string.h>

typedef struct {
    bool enabled, started, ack_data;
    uint8_t header[4];
    size_t have, remaining;
} capt_stream_t;

static uint16_t le16(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1] << 8);
}

static bool capt_query(uint16_t cmd)
{
    return cmd == 0xa1a0 || cmd == 0xa1a1 || cmd == 0xe0a0 || cmd == 0xa0a8 || cmd == 0xa0a1;
}

static bool capt_data(uint16_t cmd)
{
    return cmd == 0xc0a0 || cmd == 0xc0a4 || cmd == 0xd0a9;
}

static bool capt_control(uint16_t cmd)
{
    switch (cmd) {
    case 0xa2a0: case 0xa3a2: case 0xe0a2: case 0xe0a3: case 0xe0a4:
    case 0xe0a5: case 0xe0a6: case 0xe0a7: case 0xe0a9: case 0xe0ba:
    case 0xe1a1: case 0xe1a2:
        return true;
    default:
        return false;
    }
}

// Do not fabricate acknowledgements. Keep a single bounded reply separate
// from any commands already waiting in the TCP input buffer.
static raw9100_result_t capt_reply(const raw9100_io_t *io, void *ctx, capt_stream_t *s, uint16_t cmd)
{
    if (io->flush(ctx))
        return RAW9100_WRITE_ERROR;
    uint8_t reply[512];
    size_t have = 0, want = 4;
    bool ambiguous = false;
    while (have < want) {
        size_t space = have < 4 ? sizeof(reply) - have : want - have;
        int n = io->read_reply(ctx, reply + have, space, ambiguous ? 25 : 15000);
        if (!n && ambiguous)
            break;
        if (n <= 0 || (size_t)n > space)
            return RAW9100_REPLY_ERROR;
        have += n;
        ambiguous = false;
        if (have < 4)
            continue;
        // A1A0 returns an IEEE 1284 ID with a big-endian inclusive length.
        if (cmd == 0xa1a0)
            want = ((size_t)reply[0] << 8) | reply[1];
        else if (le16(reply) == cmd)
            want = le16(reply + 2);
        else
            return RAW9100_REPLY_ERROR;
        if (want < 6 || want > sizeof(reply) || have > want)
            return RAW9100_REPLY_ERROR;
        // IDENT alone can use packed decimal (e.g. 0x56 means 56).
        // As in the local encoder, a short read distinguishes that from 86.
        if (cmd == 0xa1a1 && want >= 0x10 && want <= 0x99 && (want & 15) <= 9) {
            size_t decimal = 10 * (want >> 4) + (want & 15);
            ambiguous = have == decimal;
        }
    }
    if (cmd == 0xa0a8)
        s->ack_data = have < 4 + 36;
    return io->send_reply(ctx, reply, have) ? RAW9100_REPLY_ERROR : RAW9100_OK;
}

// Recognize only a query at offset zero, then follow declared frame lengths.
// Never search raster payloads for opcodes or hold an entire page in RAM.
static raw9100_result_t forward(const raw9100_io_t *io, void *ctx, capt_stream_t *s,
                                const uint8_t *data, size_t len)
{
    while (len) {
        size_t n = 0;
        if (s->enabled && s->have < 4) {
            n = 4 - s->have;
            if (n > len)
                n = len;
            memcpy(s->header + s->have, data, n);
            s->have += n;
            if (s->have == 4) {
                uint16_t cmd = le16(s->header), size = le16(s->header + 2);
                if (capt_query(cmd) ? size != 4 :
                    !s->started || size < 4 || (!capt_control(cmd) && !capt_data(cmd))) {
                    // Unrecognized RAW streams keep their original one-way behavior.
                    s->enabled = false;
                } else {
                    s->started = true;
                    s->remaining = size - 4;
                }
            }
        }
        if (!s->enabled) {
            n = len;
        } else if (s->have == 4) {
            size_t payload = len - n < s->remaining ? len - n : s->remaining;
            s->remaining -= payload;
            n += payload;
        }
        if (io->write(ctx, data, n))
            return RAW9100_WRITE_ERROR;
        data += n;
        len -= n;
        if (s->enabled && s->have == 4 && !s->remaining) {
            uint16_t cmd = le16(s->header);
            s->have = 0;
            if (!capt_data(cmd) || s->ack_data) {
                raw9100_result_t result = capt_reply(io, ctx, s, cmd);
                if (result != RAW9100_OK)
                    return result;
            }
        }
    }
    return RAW9100_OK;
}

// A Windows monitor may wait for a reply before writing the next bytes or FIN.
// Drain only during a TCP gap, never scan/rewrite ZjStream or invent PJL replies.
// Reuse the already forwarded input buffer and bound each turn even on noisy USB.
static raw9100_result_t hp_turn(const raw9100_io_t *io, void *ctx, uint8_t *buf, size_t cap)
{
    if (io->flush(ctx))
        return RAW9100_WRITE_ERROR;
    for (int i = 0; i < 8; ++i) {
        int n = io->read_reply(ctx, buf, cap, i ? 50 : 250);
        if (!n)
            break; // no status is normal for a one-way RAW job
        if (n < 0 || (size_t)n > cap || io->send_reply(ctx, buf, (size_t)n))
            return RAW9100_REPLY_ERROR;
    }
    return RAW9100_OK;
}

raw9100_result_t raw9100_session(const raw9100_io_t *io, void *ctx, uint8_t *buf, size_t cap)
{
    int n = io->read(ctx, buf, cap);
    if (n <= 0)
        return n == 0 ? RAW9100_EMPTY : RAW9100_READ_ERROR;
    // Do not reserve USB for port probes or clients that have not sent any data.
    if (io->begin(ctx) != 0)
        return RAW9100_UNAVAILABLE;

    capt_stream_t capt = {.enabled = io->capt && io->read_reply && io->send_reply && io->capt(ctx)};
    const bool hp = !capt.enabled && io->hp_bidi && io->read_reply && io->send_reply && io->hp_bidi(ctx);
    raw9100_result_t result = RAW9100_OK;
    do {
        result = forward(io, ctx, &capt, buf, (size_t)n);
        if (result != RAW9100_OK)
            break;
        do {
            n = io->read(ctx, buf, cap);
            if (!hp || (n != RAW9100_IDLE && n != 0))
                break;
            result = hp_turn(io, ctx, buf, cap);
            // A peer may close its receive side after sending the job. Never
            // soft-reset a printer that has already accepted all output on FIN.
            if (n == 0 || result != RAW9100_OK) {
                io->end(ctx, result != RAW9100_OK && !(n == 0 && result == RAW9100_REPLY_ERROR));
                return result;
            }
        } while (n == RAW9100_IDLE);
    } while (n > 0);
    if (n < 0 || (result == RAW9100_OK && capt.enabled && capt.started && capt.have))
        result = RAW9100_READ_ERROR;
    if (result == RAW9100_OK && io->flush(ctx) != 0)
        result = RAW9100_WRITE_ERROR;
    io->end(ctx, result != RAW9100_OK);
    return result;
}

bool raw9100_is_loopback_v4(const uint8_t ipv4[4])
{
    return ipv4 != NULL && ipv4[0] == 127;
}

bool raw9100_is_loopback_v6(const uint8_t ipv6[16])
{
    if (!ipv6)
        return false;
    for (int i = 0; i < 10; i++) {
        if (ipv6[i] != 0)
            return false;
    }
    if (ipv6[10] == 0 && ipv6[11] == 0 && ipv6[12] == 0 &&
        ipv6[13] == 0 && ipv6[14] == 0 && ipv6[15] == 1)
        return true;
    if (ipv6[10] == 0xff && ipv6[11] == 0xff && ipv6[12] == 127)
        return true;
    return false;
}
