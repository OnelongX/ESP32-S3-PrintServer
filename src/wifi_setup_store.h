#pragma once
#include "esp_err.h"
#include "wifi_setup_form.h"

// Wi-Fi credentials are stored only after a verified connection.
bool wifi_setup_load(wifi_setup_credentials_t *out);
esp_err_t wifi_setup_save(const wifi_setup_credentials_t *cfg);
// The setup hotspot password is independent of the router credentials.
esp_err_t wifi_setup_ap_load(char out[WIFI_SETUP_AP_PASSWORD_SIZE]);
esp_err_t wifi_setup_ap_save(const char *password);
// One-shot physical setup request; independent of the saved credentials.
esp_err_t wifi_setup_request_next_boot(void);
esp_err_t wifi_setup_take_request(bool *requested);
