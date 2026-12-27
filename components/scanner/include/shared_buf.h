// One large buffer (most of the PSRAM on the ESP32) shared by jobs that never
// run at the same time: scans, the print capture of dev mode and the spool of
// some drivers. A user takes it for writing, which drops the previous content;
// what it leaves behind stays readable (e.g. the last scan) until the next user
// takes it.
//
// Two modes:
//   fixed      sbuf_init(): the caller owns the block for the whole run.
//   on demand  sbuf_set_allocator(): nothing is allocated until a user takes
//              the buffer, and the memory goes back as soon as it holds
//              nothing. This lets a job that needs memory of its own (a PDF
//              print) use the same PSRAM while no scan is running.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    SBUF_NONE = 0,
    SBUF_SCAN,
    SBUF_PRINT,
} sbuf_user_t;

// Fixed mode: a caller-owned block (NULL/0 = no buffer at all).
void sbuf_init(uint8_t *data, size_t size);

// On-demand mode. alloc() returns a block of at most `want` bytes (0 = as much
// as it can give) and reports its size in *got; NULL when nothing is available.
// Every user starts from a fresh block, so kept content never pins memory.
typedef uint8_t *(*sbuf_alloc_fn)(size_t want, size_t *got, void *ctx);
typedef void (*sbuf_free_fn)(uint8_t *data, void *ctx);
void sbuf_set_allocator(sbuf_alloc_fn alloc, sbuf_free_fn free_fn, void *ctx);

size_t sbuf_size(void);

// Exclusive write access. NULL while someone else writes or reads it, or when
// no memory can be had.
uint8_t *sbuf_acquire(sbuf_user_t user, size_t *size);
// A bounded writer requests exactly want bytes, or fails before consuming any data.
uint8_t *sbuf_acquire_sized(sbuf_user_t user, size_t want, size_t *size);
// Ends the write access; content_len bytes stay readable as `user`'s content.
// With nothing kept, an on-demand buffer is freed here.
void sbuf_release(sbuf_user_t user, size_t content_len);

// Read access to `user`'s content (blocks writers until sbuf_read_end).
// NULL if the buffer holds nothing from this user.
const uint8_t *sbuf_read_begin(sbuf_user_t user, size_t *len);
void sbuf_read_end(void);
// Length of `user`'s content, 0 if none.
size_t sbuf_content(sbuf_user_t user);

// Drops content nobody is writing or reading and frees an on-demand buffer;
// true when memory was released. For a job that needs the PSRAM for itself.
bool sbuf_drop_kept(void);