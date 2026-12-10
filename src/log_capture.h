// Normal-mode log capture for the cloud `diag` upload. The debug build keeps
// its own larger ring (debug.c); this one only runs when MODE is not debug.
#pragma once

#include <stdbool.h>
#include <stddef.h>

// Installs the ESP_LOG hook over a RAM ring of about `bytes`. Idempotent.
void log_capture_start(size_t bytes);
// Copies the retained log as a NUL-terminated string. 0 when not installed.
size_t log_capture_snapshot(char *out, size_t out_cap);
bool log_capture_active(void);
