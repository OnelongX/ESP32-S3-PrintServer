#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

// Uses the host library installed by usb_printer_start. Interfaces are handed
// over only for an imported session, through the shared local FIFO.
void usbip_preferences_init(void);
bool usbip_enabled(void);
esp_err_t usbip_set_enabled(bool enabled);
esp_err_t usbip_start(void);
bool usbip_listening(void);
void usbip_discovery_registered(bool ok);
// Read-only workbench snapshot; no client addresses or USB traffic.
int usbip_status_json(void *ctx, char *buf, size_t n);
bool usbip_attached(void);
bool usbip_active(void);
// True only while a client holds the USB/IP export (not local share).
bool usbip_exported(void);
void usbip_cancel(void);
bool usbip_maintenance_begin(void);
void usbip_maintenance_end(void);
