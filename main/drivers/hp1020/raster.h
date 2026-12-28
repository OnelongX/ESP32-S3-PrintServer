// GPL-2.0-or-later
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
typedef struct { int dpi,bpp,bytes; bool dual; } raster_info_t;
// read returns bytes consumed, zero at EOF or -1 on error. emit owns every buffer.
int raster(void *ctx,int (*read)(void *,uint8_t *,int),bool (*emit)(uint8_t *,size_t),
           bool hd,raster_info_t *info);
