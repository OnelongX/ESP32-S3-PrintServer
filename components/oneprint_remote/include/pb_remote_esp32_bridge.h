// Public ESP32-S3 bridge API connecting OnePrint Remote Print v1 (pb_remote.c + pb_remote_esp32.c)
// to ESP32-S3-PrintServer's usb_printer.h, print_job.h, and airprint_esp.c HTTP router.
#pragma once

#include <stdbool.h>
#include "airprint.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Initializes FreeRTOS slot mutexes, binds pb_remote_ops_t to usb_printer.h / print_job.h,
// and starts the WSS control-plane and 64 KiB Range data-plane worker tasks.
// Must be called from an internal-SRAM startup task (e.g., app_main) after NVS & Wi-Fi init.
void pb_remote_esp32_bootstrap(void);

// Stops remote print worker tasks cleanly (e.g., prior to OTA reboot or deep sleep).
void pb_remote_esp32_shutdown(void);

// Call from usb_printer_start()'s connection callback whenever USB attaches or detaches
// so hello_caps immediately advertises the updated printer driver and slot mask.
void pb_remote_esp32_on_usb_changed(void);

// Persists a 64-hex-character OnePrint Cloud bearer token ("2:<64-hex>") into NVS "oneprint/cloud_v1".
esp_err_t pb_remote_esp32_save_cloud_token(const char *token_hex64);

// Dispatches GET /api/settings/remote and POST /api/settings/remote/token from airprint_esp.c.
bool pb_remote_esp32_http(airprint_http_t *h, const char *method, const char *path);

#ifdef __cplusplus
}
#endif
