// Host stub for the ESP32 IPP-over-USB transport (src/usb_ipp.c).
// Native builds have no ESP32 USB host layer: the transport is never active
// and every call fails, so USB-only drivers stay linkable but unusable.
#include "usb_ipp_transport.h"

int usb_ipp_open(unsigned vid, unsigned pid, int bus, int address, bool standard)
{
    (void)vid;
    (void)pid;
    (void)bus;
    (void)address;
    (void)standard;
    return -1;
}

int usb_ipp_open_wait(unsigned vid, unsigned pid, int bus, int address, bool standard,
                      bool (*stop)(void *), void *stop_ctx)
{
    (void)stop;
    (void)stop_ctx;
    return usb_ipp_open(vid, pid, bus, address, standard);
}

int usb_ipp_port_status(unsigned vid, unsigned pid, unsigned *port)
{
    (void)vid;
    (void)pid;
    if (port)
        *port = 0;
    return -1;
}

void usb_ipp_request_cancel(void) {}

int usb_ipp_write(const uint8_t *data, size_t len)
{
    (void)data;
    (void)len;
    return -1;
}

int usb_ipp_read(uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
    (void)buf;
    (void)cap;
    (void)timeout_ms;
    return -1;
}

int usb_ipp_sync(void) { return -1; }

void usb_ipp_close(void) {}

bool usb_ipp_active(void) { return false; }

bool usb_ipp_wrote(void) { return false; }
