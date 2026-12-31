// OPD1 signed cloud-to-local driver & enhanced matching pack runtime.
// Parses immutable ECDSA-verified OPD1 blobs into parameterized local
// printer_driver_t instances and enhanced USB/IEEE-1284 matching rules.
// Portable C11 (zero ESP-IDF dependencies outside optional PSRAM alloc).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "printer_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OPD_MAGIC "OPD1"
#define OPD_HEADER_SIZE 16u
#define OPD_SIGNATURE_SIZE 64u
#define OPD_MAX_BLOB_SIZE 4096u
#define OPD_MAX_DEV_BLOB_SIZE 2048u
#define OPD_MAX_DRIVERS 12u
#define OPD_MAX_RULES 96u
#define OPD_MAX_STR 63u

enum {
    OPD_ENG_ALIAS     = 0,
    OPD_ENG_HBP_DELTA = 1,
    OPD_ENG_HBP_JBIG1 = 2,
    OPD_ENG_ESCP2     = 3,
    OPD_ENG_QPDL      = 4,
    OPD_ENG_GDI_JBIG  = 5,
    OPD_ENG_ZJSTREAM  = 6,
    OPD_ENG_PANTUM_PL = 7,
};

enum {
    OPD_DRV_COLOR          = 0x01u,
    OPD_DRV_DUPLEX_NORMAL  = 0x02u,
    OPD_DRV_DUPLEX_ROTATED = 0x04u,
    OPD_DRV_LANDSCAPE      = 0x08u,
    OPD_DRV_USB_IPP        = 0x10u,
    OPD_DRV_SCANNER        = 0x20u,
};

enum {
    OPD_PAPER_A4     = 0x01u,
    OPD_PAPER_LETTER = 0x02u,
    OPD_PAPER_A5     = 0x04u,
    OPD_PAPER_B5     = 0x08u,
    OPD_PAPER_4X6    = 0x10u,
};

enum {
    OPD_RULE_OVERRIDE_BUILTIN = 0x0001u,
    OPD_RULE_MDL_SUBSTR       = 0x0002u,
    OPD_RULE_MDL_PREFIX       = 0x0004u,
    OPD_RULE_HAS_IDENTITY     = 0x0008u,
    OPD_RULE_ALLOW_EMPTY_CMD  = 0x0010u,
    OPD_RULE_HP_MFG_ALIAS     = 0x0020u,
};

typedef enum {
    OPD_SCOPE_FLEET = 0,
    OPD_SCOPE_DEVICE = 1,
} opd_scope_t;

typedef struct {
    uint32_t version;
    uint8_t driver_count;
    uint8_t rule_count;
    uint32_t body_len;
} opd_pack_info_t;

// Validate an OPD1 blob (header, drivers, rules, trailing 64-byte signature slot).
// Signature verification is performed by the platform layer (mbedTLS / OpenSSL).
bool opd_pack_validate(const uint8_t *blob, size_t len, opd_pack_info_t *info_out);

// Install a validated immutable blob into the double-buffered active slot for `scope`.
// Caller MUST hold its update gate/lock and keep `blob` alive until at least two
// subsequent `opd_set_active_pack` calls on the same scope.
bool opd_set_active_pack(opd_scope_t scope, const uint8_t *blob, size_t len);
void opd_clear_active_pack(opd_scope_t scope);
bool opd_get_active_info(opd_scope_t scope, opd_pack_info_t *info_out);
uint32_t opd_active_version(opd_scope_t scope);

// Look up a dynamic pack driver by ID (DEVICE scope first, then FLEET scope).
const printer_driver_t *opd_find_driver(const char *id);
bool opd_is_pack_driver(const printer_driver_t *d);

// Evaluate matching rules for `scope`.
// `identity_sha256` may be NULL (rules with OPD_RULE_HAS_IDENTITY then do not match).
// Returns true if a rule matched (writing `*out_driver`, which is NULL when target=="none").
bool opd_match_scope(opd_scope_t scope, uint16_t vid, uint16_t pid,
                     const char *device_id, const char *usb_product,
                     const uint8_t identity_sha256[32],
                     const printer_driver_t *builtin_base,
                     const printer_driver_t **out_driver);

#ifdef __cplusplus
}
#endif
