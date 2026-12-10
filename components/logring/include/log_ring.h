// A bounded byte ring for recent console output. The normal-mode firmware
// keeps the newest lines in RAM so a cloud `diag` request can upload them
// without a debug build. The caller owns the buffer and serializes access
// (the ESP glue uses a portMUX critical section).
#ifndef LOG_RING_H
#define LOG_RING_H

#include <stddef.h>

void log_ring_reset(void *buf, size_t cap);
// Appends bytes, dropping the oldest when full. Returns the bytes dropped.
size_t log_ring_append(const char *data, size_t len);
// Copies the retained bytes, oldest first, as a NUL-terminated string.
// Returns the copied length (0 when empty or cap == 0).
size_t log_ring_copy(char *out, size_t cap);
size_t log_ring_size(void);
size_t log_ring_capacity(void);

#endif
