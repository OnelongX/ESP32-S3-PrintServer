#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "airprint.h"
#include "usb_printer.h"

// True when (vid, pid) is a RAM-firmware HP LaserJet without an active FWVER: tag in device_id.
bool printer_fw_needs_upload(uint16_t vid, uint16_t pid, const char *device_id);

// Checks the prn_fw Flash slot and asynchronously streams firmware over USB raw OUT if needed.
void printer_fw_maybe_upload_async(const usb_printer_info_t *info);

// Clears per-attach upload state when the USB printer disconnects.
void printer_fw_on_disconnect(void);

// Handles GET / POST / DELETE on /api/printer-fw; returns true if handled.
bool printer_fw_http(airprint_http_t *h, const char *method, const char *path);

// Start once after NVS/network initialization; cached delivery itself needs no Internet.
void printer_fw_start(void);
// One supervisor tick; also exercised by the deterministic host harness.
void printer_fw_poll(void);
