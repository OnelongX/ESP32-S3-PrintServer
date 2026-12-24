// HP GDI cold-boot payload envelope classification. Portable, no vendor bytes.
// Envelope facts cross-checked against the MIT-licensed hp1020-macos
// "hp1020-fwinspect" classifier and the MIT hp-laserjet-1020-linux firmware notes.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    PFW_FMT_UNKNOWN = 0,
    PFW_FMT_ACL_PJL,          // ESC %-12345X + "@PJL ENTER LANGUAGE=ACL": the only pushable form
    PFW_FMT_PJL_OTHER,        // PJL universal exit naming another language
    PFW_FMT_BARE_ELF,         // 7f 45 4c 46: accepted and echoed, never executes
    PFW_FMT_BEEF,             // be ef: arm2hpdl output for a bare ELF
    PFW_FMT_DATE_ELF,         // 8-digit date immediately followed by an ELF header
    PFW_FMT_HP_RAW_IMAGE,     // 8-digit date + raw body: needs arm2hpdl conversion first
    PFW_FMT_ARM2HPDL_WRAPPED  // 00 ac c0 de / 00 ac intermediate wrapper
} printer_fw_format_t;

// Classify from the leading bytes; 256 bytes are enough for every known form.
printer_fw_format_t printer_fw_format_classify(const uint8_t *data, size_t len);
const char *printer_fw_format_name(printer_fw_format_t format);
// Only an ACL/PJL envelope may be written to a cold-boot printer.
bool printer_fw_format_pushable(printer_fw_format_t format);
