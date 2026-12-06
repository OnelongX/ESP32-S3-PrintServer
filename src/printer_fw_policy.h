#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PFW_HP_VID 0x03f0u

typedef struct {
    uint16_t pid;
    const char *model;
} printer_fw_model_t;

const printer_fw_model_t *printer_fw_models(size_t *count);
bool printer_fw_model_supported(uint16_t vid, uint16_t pid);
// Require exactly four hex digits and a PID in the HP cold-start catalog.
bool printer_fw_parse_pid(const char *hex, uint16_t *pid);
bool printer_fw_has_version(const char *device_id);
bool printer_fw_binding_matches(uint16_t stored_vid, uint16_t stored_pid, uint16_t usb_vid, uint16_t usb_pid);
