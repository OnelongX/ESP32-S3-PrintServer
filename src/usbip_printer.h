#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "usb_printer.h"

// Imported printer backend (PRINTSERVER_USBIP_IMPORT): after usbip_client_start
// imported the virtual printer, this fetches its descriptors and 1284 id and
// provides control/info/write/read over the USB/IP URBs.
bool usbip_printer_import(const char *host, uint16_t port);
bool usbip_printer_info(usb_printer_info_t *out);
bool usbip_printer_control(uint8_t bm, uint8_t req, uint16_t value, uint16_t index,
                           uint8_t *data, uint16_t len, size_t *actual);
int usbip_printer_write(const uint8_t *data, size_t len);
int usbip_printer_read(uint8_t *buf, size_t cap, uint32_t timeout_ms);
