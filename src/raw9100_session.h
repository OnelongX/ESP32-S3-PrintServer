#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A gap in an active HP stream, not EOF. The socket keeps its original idle deadline.
#define RAW9100_IDLE (-2)

// One TCP connection is one binary job. All callbacks are called on the same task.
typedef struct {
    // Positive byte count, 0 for orderly EOF, RAW9100_IDLE or -1 for errors.
    int (*read)(void *ctx, uint8_t *data, size_t cap);
    int (*begin)(void *ctx);
    int (*write)(void *ctx, const uint8_t *data, size_t len);
    int (*flush)(void *ctx);
    void (*end)(void *ctx, int abort_job);
    // Optional binary IN endpoint, shared by CAPT and HP (different framing).
    bool (*capt)(void *ctx);
    int (*read_reply)(void *ctx, uint8_t *data, size_t cap, uint32_t timeout_ms);
    int (*send_reply)(void *ctx, const uint8_t *data, size_t len);
    bool (*hp_bidi)(void *ctx);
} raw9100_io_t;

typedef enum {
    RAW9100_OK,
    RAW9100_EMPTY,
    RAW9100_UNAVAILABLE,
    RAW9100_READ_ERROR,
    RAW9100_WRITE_ERROR,
    RAW9100_REPLY_ERROR,
} raw9100_result_t;

raw9100_result_t raw9100_session(const raw9100_io_t *io, void *ctx, uint8_t *buf, size_t cap);
bool raw9100_is_loopback_v4(const uint8_t ipv4[4]);
bool raw9100_is_loopback_v6(const uint8_t ipv6[16]);
