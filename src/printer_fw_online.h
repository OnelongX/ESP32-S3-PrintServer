// Fixed reviewed sources. This module never writes Flash or sends USB data.
#pragma once
#include "printer_fw_policy.h"
typedef bool (*printer_fw_progress_t)(size_t received, size_t total, void *arg);
const char *printer_fw_source(uint16_t vid, uint16_t pid);
// Caller provides profile->length bytes. Return NULL only on a complete response.
// Payload hash/admission and commit remain the store's responsibility.
const char *printer_fw_download(const printer_fw_profile_t *profile, uint8_t *data,
                               printer_fw_progress_t progress, void *arg);
bool printer_fw_auto_load(void);
bool printer_fw_auto_save(bool enabled);
