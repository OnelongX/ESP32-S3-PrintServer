#pragma once
#include <stdint.h>
#include <stdbool.h>
#define OTA_SIGNED_PREFIX 140
bool ota_signed_header(const uint8_t header[OTA_SIGNED_PREFIX], uint32_t image_size, const char current[32]);
// Recovery portal: the package may be equal to or older than the running app.
bool ota_signed_header_any(const uint8_t header[OTA_SIGNED_PREFIX], uint32_t image_size);
bool ota_cloud_grant(const uint8_t nonce[32], uint8_t flags, const uint8_t signature[64]);
