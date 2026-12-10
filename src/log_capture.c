#include "log_capture.h"

#include <stdarg.h>
#include <stdio.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#include "log_ring.h"

static void *ring_buf;
static portMUX_TYPE ring_lock = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t previous_vprintf;

static int ring_hook(const char *fmt, va_list ap)
{
    char line[384];
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(line, sizeof line, fmt, copy);
    va_end(copy);
    if (n > 0) {
        size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
        portENTER_CRITICAL(&ring_lock);
        log_ring_append(line, len);
        portEXIT_CRITICAL(&ring_lock);
    }
    return previous_vprintf ? previous_vprintf(fmt, ap) : 0;
}

void log_capture_start(size_t bytes)
{
    if (ring_buf || !bytes)
        return;
    ring_buf = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ring_buf)
        ring_buf = malloc(bytes);
    if (!ring_buf)
        return;
    log_ring_reset(ring_buf, bytes);
    previous_vprintf = esp_log_set_vprintf(ring_hook);
}

size_t log_capture_snapshot(char *out, size_t out_cap)
{
    if (!ring_buf)
        return 0;
    portENTER_CRITICAL(&ring_lock);
    size_t n = log_ring_copy(out, out_cap);
    portEXIT_CRITICAL(&ring_lock);
    return n;
}

bool log_capture_active(void)
{
    return ring_buf != NULL;
}
