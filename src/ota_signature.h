#pragma once
#include <stdint.h>
#include <stdbool.h>
#define OTA_SIGNED_PREFIX 140
bool ota_signed_header(const uint8_t header[OTA_SIGNED_PREFIX], uint32_t image_size, const char current[32]);
