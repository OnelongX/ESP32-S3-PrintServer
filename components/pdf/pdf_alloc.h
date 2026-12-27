// PDF parser/render allocations are bulk buffers on ESP32. Prefer PSRAM so a
// large mobile PDF cannot exhaust the small, fragmented internal heap that is
// also needed by Wi-Fi, USB and the IPP connection.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"

static inline void *pdf_heap_malloc(size_t n)
{
    return heap_caps_malloc_prefer(n, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
}

static inline void *pdf_heap_calloc(size_t count, size_t size)
{
    if (size && count > SIZE_MAX / size)
        return NULL;
    void *p = pdf_heap_malloc(count * size);
    if (p)
        memset(p, 0, count * size);
    return p;
}

static inline void *pdf_heap_realloc(void *p, size_t n)
{
    return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

#define malloc pdf_heap_malloc
#define calloc pdf_heap_calloc
#define realloc pdf_heap_realloc
#endif
