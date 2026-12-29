// The printer driver (the one of the attached printer, else the one the
// firmware is built for: CONFIG_PRINTER_DRIVER), its handshake with the
// printer, and the button's test page job: the driver
// renders the page line by line and it goes to the printer (or, for a dry
// run, into a CRC so the output can be compared with the host harness:
// `host/bjl_host testpage <dpi> out.prn`).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "airprint.h"
#include "esp_err.h"
#include "printer_driver.h"
#include "usb_printer.h"

typedef struct {
    uint32_t bytes;     // stream size
    uint32_t crc32;     // stream CRC-32 (dry run only)
    uint32_t ms;        // wall time
} print_stats_t;

// The driver of the last printer plugged in, else the one chosen in
// menuconfig ("Printer server" menu).
const printer_driver_t *print_job_driver(void);
// Resolve one snapshot identically for job dispatch, diagnostics and cloud reports.
const printer_driver_t *print_job_match_usb(const usb_printer_info_t *info);
// No fallback: NULL for disconnected or unsupported hardware.
const printer_driver_t *print_job_usb_driver(void);
// USB scanner identity if the scan interface is usable (independent of print match).
const char *print_job_usb_scan_model(void);
// Current USB identity and the local backends, without network or USB I/O.
bool print_job_usb_status_http(airprint_http_t *h, const char *method, const char *path);
// Active target driver (network driver when in net mode, else matched USB driver).
const printer_driver_t *print_job_active_driver(void);
// True when the currently configured backend (USB or net) can accept a job.
bool print_job_printer_ready(void);
// A printer was plugged in: picks its driver (printer_driver_match). True if
// print_job_driver() changed.
void print_job_set_printer(const usb_printer_info_t *info);
// A printer was unplugged: clear the attached driver snapshot and handshake state.
void print_job_clear_printer(void);
// Clear any latched handshake state between jobs or printer swaps.
void print_job_reset_sync(void);
// A driver's handshake point (printer_io_t.sync): sends what is buffered and
// waits a while for the printer's reply to `what`; 0, or -1 if the printer is gone.
int print_job_sync(const char *what);
// Test page resolution chosen in menuconfig
int print_job_default_dpi(void);
esp_err_t print_job_test_page(bool dry_run, int dpi, print_stats_t *stats);
