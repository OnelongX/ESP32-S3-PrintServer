#pragma once
#include "airprint.h"
#include "printer_driver.h"
#include "usb_printer.h"
void cloud_start(bool (*busy)(void), bool (*enter)(void), void (*leave)(void));
bool cloud_cups_http(airprint_http_t *h, const char *method);
bool cloud_http(airprint_http_t *h, const char *method, const char *path, const char *csrf);
const printer_driver_t *cloud_profile_driver(const usb_printer_info_t *info, const printer_driver_t *base);
