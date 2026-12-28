#include "raw9100_session.h"

raw9100_result_t raw9100_session(const raw9100_io_t *io, void *ctx, uint8_t *buf, size_t cap)
{
    int n = io->read(ctx, buf, cap);
    if (n <= 0)
        return n == 0 ? RAW9100_EMPTY : RAW9100_READ_ERROR;
    // Do not reserve USB for port probes or clients that have not sent any data.
    if (io->begin(ctx) != 0)
        return RAW9100_UNAVAILABLE;

    raw9100_result_t result = RAW9100_OK;
    do {
        if (io->write(ctx, buf, (size_t)n) != 0) {
            result = RAW9100_WRITE_ERROR;
            break;
        }
        n = io->read(ctx, buf, cap);
    } while (n > 0);
    if (n < 0)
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
