// Cloud printer catalog: a signed table of printer identities to the driver id
// that encodes for them. The firmware fetches it from the cloud so new models
// can be supported without a firmware release; this file only parses and
// matches the blob (the signature check stays in cloud_control.c).
//
// Layout (little endian):
//   0   "OPC1"
//   4   u32 version        >= 1, must increase
//   8   u32 count          1..PRINTER_CATALOG_MAX_ENTRIES
//   12  u32 body           bytes covered by the signature (16 + entries)
//   16  entries:
//         u16 vid, u16 pid         0:0 means "match by model name only"
//         u8 id_len, mfg_len, mdl_len, cmd_len
//         id[id_len] mfg[mfg_len] mdl[mdl_len] cmd[cmd_len]
//   body .. body+64: ECDSA P-256 signature over [0, body)
//
// Empty mfg/mdl/cmd fields match anything. A non-empty field must equal the
// device's IEEE-1284 value (trimmed, case-insensitive). The first entry wins.
#ifndef PRINTER_CATALOG_H
#define PRINTER_CATALOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PRINTER_CATALOG_HEADER 16
#define PRINTER_CATALOG_SIGNATURE 64
#define PRINTER_CATALOG_MAX_ENTRIES 128
#define PRINTER_CATALOG_MAX_ID 40
#define PRINTER_CATALOG_MAX_FIELD 40
#define PRINTER_CATALOG_MAX_SIZE                                                        \
    (PRINTER_CATALOG_HEADER +                                                          \
     PRINTER_CATALOG_MAX_ENTRIES * (8 + PRINTER_CATALOG_MAX_ID + 3 * PRINTER_CATALOG_MAX_FIELD) + \
     PRINTER_CATALOG_SIGNATURE)

typedef struct {
    const uint8_t *blob;
    uint32_t length;  // whole blob, signature included
    uint32_t version;
    uint32_t count;
    uint32_t body;  // signed bytes, signature starts here
} printer_catalog_t;

// Validates the header, every entry and the exact total length. It never
// verifies the signature.
bool printer_catalog_parse(const uint8_t *blob, size_t len, printer_catalog_t *out);

// Copies the matching driver id into id_out. Returns false when no entry
// matches or the matching driver id would not fit.
bool printer_catalog_match(const printer_catalog_t *cat, uint16_t vid, uint16_t pid, const char *device_id,
                           const char *product, char *id_out, size_t id_cap);

#endif
