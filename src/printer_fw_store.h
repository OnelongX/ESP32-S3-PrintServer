#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "airprint.h"
#include "usb_printer.h"

// Caller owns the USB print/scan gate; no recursive USB claim.
esp_err_t printer_fw_prepare_owned(const usb_printer_info_t *info);

// Try to initialize on attach/upload; every print entry also checks under the gate.
void printer_fw_maybe_upload_async(const usb_printer_info_t *info);

// Handles GET / POST / DELETE on /api/printer-fw; returns true if handled.
bool printer_fw_http(airprint_http_t *h, const char *method, const char *path);
