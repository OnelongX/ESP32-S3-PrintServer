#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "airprint.h"
#include "usb_printer.h"

bool printer_fw_coldboot_model(uint16_t vid, uint16_t pid);

// True when (vid, pid) is a RAM-firmware HP LaserJet without an active FWVER: tag in device_id.
bool printer_fw_needs_upload(uint16_t vid, uint16_t pid, const char *device_id);

// Store a cloud-downloaded payload (only pinned model/length/SHA-256 reach the
// banks). `data` must have room for 3 padding bytes past `length`.
bool printer_fw_store_payload(uint16_t pid, uint8_t *data, size_t length);
// Same slot write with an explicit record name (cloud download and the built-in blob share it).
bool printer_fw_store_named(uint16_t pid, uint8_t *data, size_t length, const char *name);
// Surface a cloud download failure in the /api/printer-fw status (support aid).
void printer_fw_note_error(const char *message);

// Clears per-attach upload state when the USB printer disconnects.
void printer_fw_on_disconnect(void);

// Handles GET / POST / DELETE on /api/printer-fw; returns true if handled.
bool printer_fw_http(airprint_http_t *h, const char *method, const char *path);

// Start once after the USB host; cached delivery itself needs no network.
void printer_fw_start(void);
void printer_fw_online_init(void); // Restore consent after Wi-Fi/NVS startup.
// One supervisor tick; also exercised by the deterministic host harness.
void printer_fw_poll(void);

// For pinned HP models require FWVER or a complete transfer and stable port readiness on this attachment.
bool printer_fw_ready_for_jobs(void);
void printer_fw_cloud_json(const usb_printer_info_t *info,char *out,size_t cap);

// Atomically claim printer-firmware flash ownership before a factory reset so
// background downloads/uploads cannot race NVS or prn_fw erases.
bool printer_fw_claim_wipe(void);
void printer_fw_release_wipe(void);
// Erase the entire prn_fw partition after printer_fw_claim_wipe() succeeded.
// Returns true when erased or when the board has no prn_fw partition.
bool printer_fw_erase_claimed(void);
