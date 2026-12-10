#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

// Exclusive boot-time USB owner; never started alongside usb_printer_start.
void usbip_preferences_init(void);
bool usbip_enabled(void);
esp_err_t usbip_set_enabled(bool enabled);
esp_err_t usbip_start(void);
bool usbip_listening(void);
void usbip_discovery_registered(bool ok);
int usbip_status_json(void *ctx, char *buf, size_t n);
bool usbip_attached(void);
bool usbip_active(void);
bool usbip_exported(void);
void usbip_cancel(void);
bool usbip_maintenance_begin(void);
void usbip_maintenance_end(void);
// Opt in to exposing one scanner interface (and forwarding its URBs) in the
// virtual USB device. Off by default until the Windows driver/ownership tests
// pass; also exposed for the host session test.
void usbip_scanner_export_enable(bool on);
