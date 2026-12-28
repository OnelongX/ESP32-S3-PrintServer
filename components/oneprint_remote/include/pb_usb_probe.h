// Minimal pb_usb_probe.h shim matching pb_remote.h on ESP32-S3.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "printer_driver.h"

typedef struct {
    char busid[32];
    uint16_t vid, pid;
    char product[128];
    char device_id[512];
    char interface[48];
    bool ipp_usb;
} pb_usb_printer_t;
