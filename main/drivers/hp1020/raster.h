#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Reader returns the byte count, zero at end of document, or -1 on error.
// Emit owns the page buffer. Drain can release it before a low-memory retry.
int raster(void *context, int (*reader)(void *, uint8_t *, int),
           bool (*emit)(uint8_t *, size_t), bool (*drain)(void), bool hd);
void hp_ipp_raster_metrics(unsigned values[3]);
