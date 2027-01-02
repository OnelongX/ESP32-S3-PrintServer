#pragma once
#include "airprint.h"
#include "brother_scan.h"
#include "printer_driver.h"

// Protocol metadata only. No API accepting arbitrary USB buffers, raster, log lines or filenames.
typedef enum {
    UD_HOST, UD_ATTACH, UD_IDS, UD_OPEN_FAIL, UD_NO_PRINT, UD_SETUP_FAIL,
    UD_PRINT_IF, UD_SCAN_IF, UD_NO_SCAN, UD_SCAN_CLAIM_FAIL, UD_DRIVER,
    UD_DETACH, UD_TRANSFER, UD_TIMEOUT, UD_RECONNECT, UD_SCAN_FAILED, UD_IGNORED,
    UD_BROTHER_REJECT, UD_BROTHER_WAIT, UD_RAW_RESULT, UD_SCAN_DRIVER, UD_COUNT
} usb_diag_kind_t;
void usb_diag_event(usb_diag_kind_t kind, int a, int b);
void usb_diag_raw_result(int result, int bytes, bool hp, bool replied);
void usb_diag_control_failed(unsigned bmRequestType, unsigned bRequest, int status);
void usb_diag_fw_delivery(bool fallback, bool descriptor, unsigned bytes, int result);
void usb_diag_fw_probe(unsigned attempt, int error);
void usb_diag_fw_id(int actual, int declared);
void usb_diag_driver(uint16_t vid, uint16_t pid, const printer_driver_t *driver);
void usb_diag_scan_failed(const char *phase, int error, unsigned ep);
void usb_diag_brother_wait(const brother_wait_t *detail);
void usb_diag_brother_rejected(const brother_rejection_t *detail);
bool usb_diag_http(airprint_http_t *h, const char *method, const char *path);

char *usb_diag_json(void); // caller frees; protocol metadata only
