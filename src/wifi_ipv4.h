#pragma once
#include "esp_netif.h"
#include "wifi_setup_form.h"

// Call before associating the station, so only the selected mode can get IP.
esp_err_t wifi_ipv4_apply(esp_netif_t *netif, const wifi_setup_network_t *cfg, const char *hostname);
