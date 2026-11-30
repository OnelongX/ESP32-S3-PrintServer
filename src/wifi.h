#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

// Run on a background task. Wait for station IPv4 (via setup if necessary)
// and for the setup AP/HTTP server to be closed before returning successfully.
esp_err_t wifi_start(void);
const char *wifi_hostname(void);
const char *wifi_discovery_name(void);
bool wifi_uses_static_ip(void);
// Request setup on the next boot without erasing the stored configuration.
esp_err_t wifi_request_setup(void);
bool wifi_connected(void);
bool wifi_configured(void);
bool wifi_setup_active(void);
bool wifi_get_ip(char *buf, size_t n);
int wifi_rssi(void);
