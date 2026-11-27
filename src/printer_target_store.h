#pragma once

#include "esp_err.h"
#include "printer_target.h"

void printer_target_store_load(printer_target_config_t *out);
esp_err_t printer_target_store_save(const printer_target_config_t *cfg);
