#pragma once
#include "airprint.h"
#include "printer_driver.h"
#include "usb_printer.h"
void cloud_retry_start(void);
void cloud_start(bool (*busy)(void), bool (*enter)(void), void (*leave)(void));
// USB/IP builds keep the cloud link (catalog, diagnostics, OTA) but must not
// accept cloud CUPS conversion or run printer probes on the exported device.
void cloud_set_usbip(bool on);
bool cloud_system_active(void);
uint32_t cloud_system_route(airprint_http_t *h);
bool cloud_system_print(airprint_http_t *h,uint32_t serial,const char *format,bool (*cancel)(void *),void *ctx);
bool cloud_cups_http(airprint_http_t *h, const char *method);
bool cloud_http(airprint_http_t *h, const char *method, const char *path, const char *csrf);
bool cloud_driver_pack_http(airprint_http_t *h, const char *method, const char *path);
const printer_driver_t *cloud_profile_driver(const usb_printer_info_t *info, const printer_driver_t *base);
