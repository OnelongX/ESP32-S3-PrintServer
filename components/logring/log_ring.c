#include "log_ring.h"

#include <string.h>

// The ring holds the newest `cap` bytes; `head` is the write offset, `len` the
// retained count (len <= cap). Bytes [head-len, head) are the oldest first.
static unsigned char *ring;
static size_t ring_cap;
static size_t ring_head;
static size_t ring_len;

void log_ring_reset(void *buf, size_t cap)
{
    ring = buf;
    ring_cap = buf ? cap : 0;
    ring_head = 0;
    ring_len = 0;
}

size_t log_ring_append(const char *data, size_t len)
{
    if (!ring || !ring_cap || !data || !len)
        return 0;
    size_t dropped = 0;
    if (len >= ring_cap) {
        // Keep only the tail of an oversized write.
        data += len - ring_cap;
        dropped = ring_len + (len - ring_cap);
        len = ring_cap;
        ring_head = 0;
        ring_len = 0;
    }
    size_t room = ring_cap - ring_len;
    if (len > room) {
        dropped += len - room;
        ring_len -= len - room;
    }
    for (size_t i = 0; i < len; i++) {
        ring[ring_head] = (unsigned char)data[i];
        ring_head = (ring_head + 1) % ring_cap;
        if (ring_len < ring_cap)
            ring_len++;
    }
    return dropped;
}

size_t log_ring_copy(char *out, size_t cap)
{
    if (!out || !cap)
        return 0;
    // No ring yet (PSRAM allocation failed, or nothing logged): the modulo
    // below divides by ring_cap, so an empty ring must leave the caller with an
    // empty string instead of trapping.
    if (!ring || !ring_cap || !ring_len || cap == 1) {
        out[0] = 0;
        return 0;
    }
    size_t n = ring_len < cap - 1 ? ring_len : cap - 1;
    size_t start = (ring_head + ring_cap - ring_len) % ring_cap;
    for (size_t i = 0; i < n; i++)
        out[i] = (char)ring[(start + i) % ring_cap];
    out[n] = 0;
    return n;
}

size_t log_ring_size(void)
{
    return ring_len;
}

size_t log_ring_capacity(void)
{
    return ring_cap;
}
