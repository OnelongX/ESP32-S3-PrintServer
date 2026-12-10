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
// Opt in to exposing one scanner interface (and forwarding its URBs) in the
// virtual USB device. Off by default until the Windows driver/ownership tests
// pass; also exposed for the host session test.
void usbip_scanner_export_enable(bool on);
