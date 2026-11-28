#pragma once

#include "esp_err.h"
#include "scan_target.h"

void scan_target_store_load(scan_target_config_t *out);
esp_err_t scan_target_store_save(const scan_target_config_t *cfg);
