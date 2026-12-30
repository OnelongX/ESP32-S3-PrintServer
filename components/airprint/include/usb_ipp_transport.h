// IPP-over-USB transport for printer drivers with printer_driver_t.usb_ipp.
//
// A driver with .usb_ipp emits complete HTTP/IPP requests (POST /ipp/print,
// Content-Type: application/ipp, optionally Transfer-Encoding: chunked) through
// the printer_io_t callbacks the platform binds to this transport:
//   io.write -> usb_ipp_write(), io.sync -> usb_ipp_sync(),
//   io.read  -> usb_ipp_read().
// write() buffers up to 512 KiB in reversible PSRAM blocks; if a chunked
// request fits, sync() converts it to Content-Length, sends it over bulk OUT
// and reads the HTTP response. When a Transfer-Encoding: chunked request
// exceeds the spool (or PSRAM is tight), write() flushes the spooled prefix
// and streams remaining HTTP chunks directly over bulk OUT with no 4 MiB cap.
// read() returns the IPP body with HTTP headers and chunk framing removed.
//
// Single-job contract: usb_ipp_open() takes main's USB job gate
// (usb_printer_job_begin_wait) and usb_ipp_close() releases it
// (usb_printer_job_end). While the transport is open the platform must not
// call usb_printer_job_begin*() or usb_printer_job_end() for the same job.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Opens the transport on the attached USB device and holds the USB job gate.
// bus/address are ignored (ESP32 has one OTG host port and main tracks the
// attached device); vid:pid 0 matches any device. Set standard for a 7/1/4
// interface, clear it for a matched vendor-specific IPP interface.
// Returns 0 on success, -1 on error. The next open resets the cancel flag.
int usb_ipp_open(unsigned vid, unsigned pid, int bus, int address, bool standard);
// Same as usb_ipp_open(), passing an optional stop callback to the USB job gate wait.
int usb_ipp_open_wait(unsigned vid, unsigned pid, int bus, int address, bool standard,
                      bool (*stop)(void *), void *stop_ctx);
// Standard USB printer-class GET_PORT_STATUS over EP0, for idle IPP-over-USB
// devices which expose no usblp node (e.g. HP LaserJet Pro M15w).
// Returns 0 and stores the status byte in *port, or -1.
int usb_ipp_port_status(unsigned vid, unsigned pid, unsigned *port);
// Called from the IPP Cancel-Job handler so a blocked HTTP response wait can
// release the print worker promptly; also cancels the active USB job through
// usb_printer_cancel(). The next open resets the flag.
void usb_ipp_request_cancel(void);
// Appends bytes to the current HTTP request (spooled up to 512 KiB, then
// streamed directly over USB for chunked requests). Returns 0, or -1 when the
// transport is not open, the job was cancelled/aborted, a non-chunked request
// exceeds the spool, or a USB write fails.
int usb_ipp_write(const uint8_t *data, size_t len);
// Returns the IPP response body bytes (> 0), 0 when the current reply is
// exhausted or timed out, or -1 on error/cancel.
int usb_ipp_read(uint8_t *buf, size_t cap, uint32_t timeout_ms);
// Flushes the spooled or streamed request over USB and reads the HTTP response.
// Returns 0 for HTTP 200/201, -1 on transport failure, cancellation or another
// HTTP status. The DeskJet 2700 also requires a complete, successful IPP
// Print-Job reply.
int usb_ipp_sync(void);
// Frees transport buffers and releases the USB job gate.
void usb_ipp_close(void);
// True between a successful usb_ipp_open() and usb_ipp_close().
bool usb_ipp_active(void);
// True once the current open session has written any request bytes to USB.
bool usb_ipp_wrote(void);

#ifdef __cplusplus
}
#endif
