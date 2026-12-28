// Portable admission policy. Hash pins are reviewed artifacts, NOT vendor signatures.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct {
    uint16_t pid;
    size_t length;
    const char *model;
    uint8_t sha256[32];
    // Runtime build the printer must report after a successful delivery.
    // NULL means no build is pinned for this model, so any FWVER is accepted.
    const char *fwver;
} printer_fw_profile_t;
const printer_fw_profile_t *printer_fw_profile(uint16_t vid, uint16_t pid);
// Look a pinned profile up by the payload SHA-256 (cloud dl tasks carry a SHA).
const printer_fw_profile_t *printer_fw_profile_by_sha(const uint8_t sha[32]);
// Decode a complete IEEE 1284 USB reply; its big-endian length includes the two length bytes.
bool printer_fw_decode_device_id(const uint8_t *data, size_t got, char *out, size_t cap);
// Preserve complete fields and firmware evidence from a validated long HP reply.
bool printer_fw_decode_hp_device_id(const uint8_t *data, size_t got, char *out, size_t cap);
// 1 = found, 0 = absent, -1 = malformed/duplicate/oversized. Decode exactly once.
int printer_fw_query(const char *path, const char *key, char *out, size_t cap);
bool printer_fw_parse_pid(const char *path, uint16_t *pid);
const char *printer_fw_payload_error(uint16_t vid, uint16_t pid, size_t length, const uint8_t digest[32]);
// Extract the FWVER value from a complete IEEE 1284 device ID.
// 1 = present (trimmed value copied), 0 = absent, -1 = malformed or duplicated.
int printer_fw_device_fwver(const char *device_id, char *out, size_t cap);
// True when the reported FWVER equals the pinned runtime build for the model, or
// when the model pins no build. A cold printer (no FWVER) is never ok: a reported
// FWVER alone is not proof of a working build, older builds print blank pages.
bool printer_fw_fwver_ok(uint16_t vid, uint16_t pid, const char *device_id);
// True when a USB product descriptor identifies a different reviewed HP model.
bool printer_fw_conflicting_model(uint16_t vid, uint16_t pid, const char *product);
