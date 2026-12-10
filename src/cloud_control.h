#pragma once
#include "airprint.h"
#include "printer_driver.h"
#include "usb_printer.h"
void cloud_start(bool (*busy)(void), bool (*enter)(void), void (*leave)(void));
// Read-only link state for the status LED and workbench.
typedef enum { CLOUD_UNKNOWN, CLOUD_ONLINE, CLOUD_UNREACHABLE } cloud_status_t;
bool cloud_online(void);
bool cloud_enabled(void);
cloud_status_t cloud_status(void);
bool cloud_cups_http(airprint_http_t *h, const char *method);
bool cloud_http(airprint_http_t *h, const char *method, const char *path, const char *csrf);
const printer_driver_t *cloud_profile_driver(const usb_printer_info_t *info, const printer_driver_t *base);
