#pragma once

#include <stdbool.h>

#include "esp_err.h"

// Exclusive boot-time USB owner; never started alongside usb_printer_start.
esp_err_t usbip_start(void);
bool usbip_attached(void);
bool usbip_active(void);
void usbip_cancel(void);
bool usbip_maintenance_begin(void);
void usbip_maintenance_end(void);
