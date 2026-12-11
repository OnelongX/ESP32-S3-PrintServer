#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// USB/IP import: the ESP32 acts as a client and imports a printer exported by
// a PC-side USB/IP server (tools/virtual-printer/usbip_hp1020.py). The virtual
// device layer sits under usb_printer.c; the export path is untouched.
//
// Gated by PRINTSERVER_USBIP_IMPORT (default OFF) so production builds are
// byte-identical to today.

bool usbip_client_start(const char *host, uint16_t port);
void usbip_client_stop(void);
bool usbip_client_imported(uint16_t *vid, uint16_t *pid);
// Submit one URB. `setup` is a 8-byte USB setup packet for ep 0, else NULL.
bool usbip_client_submit(uint8_t ep, bool in, const uint8_t setup[8],
                         const void *data, size_t len, size_t *actual);
