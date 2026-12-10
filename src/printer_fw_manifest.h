#pragma once
#include "printer_fw_policy.h"
#define PFW_MIN_NETWORK_TIME INT64_C(1735689600) // 2025-01-01, before signed validity checks
#define PFW_WIRE_LIMIT 4096
#define PFW_MANIFEST_LIMIT 2048
#define PFW_ADAPTER_ROOT "https://oneprint.cloud"
#define PFW_DEVICE_ADAPTER_ROOT "https://oneprint.cloud/api/v1/device"
#define PFW_ADAPTER_DOMAIN "ONEPRINT-ADAPTER-V1"
typedef struct { uint32_t revision; uint64_t expires; char url[128]; } printer_fw_manifest_t;
typedef struct { char key[16]; uint8_t data[PFW_MANIFEST_LIMIT]; size_t length; uint8_t signature[64]; } printer_fw_envelope_t;
bool printer_fw_manifest_envelope(const char *json,size_t n,printer_fw_envelope_t *out);
bool printer_fw_manifest_payload(const char *json,size_t n,const printer_fw_profile_t *profile,
                                 uint64_t now,printer_fw_manifest_t *out);
