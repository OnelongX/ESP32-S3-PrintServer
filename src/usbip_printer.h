#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "usb_printer.h"

// Imported printer backend (PRINTSERVER_USBIP_IMPORT): after usbip_client_start
// imported the virtual printer, this fetches its descriptors and 1284 id and
// provides info/write/read over the USB/IP URBs. It is not yet routed through
// usb_printer.c (docs/usbip-import.md, milestone 2).
bool usbip_printer_import(const char *host, uint16_t port);
bool usbip_printer_info(usb_printer_info_t *out);
int usbip_printer_write(const uint8_t *data, size_t len);
int usbip_printer_read(uint8_t *buf, size_t cap, uint32_t timeout_ms);
