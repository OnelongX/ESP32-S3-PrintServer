// GPL-2.0-or-later
#pragma once
#include "drivers/hp1020/raster.h"
typedef struct {
 raster_info_t raster;
 int pages,total_ms,net_ms,convert_ms,usb_ms;
} native_metrics_t;
bool metrics(native_metrics_t *out);
bool printer_hd(void);
unsigned printer_generation(void);
bool native_begin(unsigned generation);
bool native_submit(uint8_t *p,size_t n);
bool native_running(void);
void native_cancel(void);
bool printer_wait_idle(void);
bool native_end(int *usb_ms,int *wait_ms);
