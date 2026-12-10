#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "wifi_setup_form.h"

// Run on a background task. Wait for station IPv4 (via setup if necessary)
// and for the setup AP/HTTP server to be closed before returning successfully.
esp_err_t wifi_start(void);
const char *wifi_hostname(void);
const char *wifi_discovery_name(void);
bool wifi_uses_static_ip(void);
// Network settings only: never expose the saved Wi-Fi credentials over HTTP.
bool wifi_get_network_config(wifi_setup_network_t *out);
esp_err_t wifi_update_network_config(const wifi_setup_network_t *network);
// Request setup on the next boot without erasing the stored configuration.
esp_err_t wifi_request_setup(void);
bool wifi_connected(void);
bool wifi_configured(void);
bool wifi_setup_active(void);
bool wifi_get_ip(char *buf, size_t n);
// Network byte order; exact station address and a unicast peer on its IPv4 subnet.
bool wifi_ipv4_on_link(uint32_t local, uint32_t peer);
// Current station IPv4 in network byte order, or 0 when not connected.
uint32_t wifi_ipv4_address(void);
int wifi_rssi(void);
