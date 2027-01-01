#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "wifi_setup_form.h"
#include "wifi_portal.h"  // setup_networks_t for the scan helper

// Run on a background task. Wait for station IPv4 (via setup if necessary)
// and for the setup AP/HTTP server to be closed before returning successfully.
esp_err_t wifi_start(void);
// Called once the setup AP netif is up (before the portal loop), so printing
// services can start on the AP: IPP/AirPrint/mDNS need a netif to bind.
void wifi_set_ap_ready_hook(void (*cb)(void));
const char *wifi_hostname(void);
const char *wifi_discovery_name(void);
bool wifi_uses_static_ip(void);
// Network settings only: never expose the saved Wi-Fi credentials over HTTP.
void wifi_get_setup_network(wifi_setup_network_t *out);
bool wifi_get_network_config(wifi_setup_network_t *out);
esp_err_t wifi_update_network_config(const wifi_setup_network_t *network);
// Change the persistent AP password. An empty string keeps the setup hotspot
// open. When APSTA is active, apply the new security mode immediately.
esp_err_t wifi_update_ap_password(const char *password);
// Request setup on the next boot without erasing the stored configuration.
esp_err_t wifi_request_setup(void);
bool wifi_connected(void);
bool wifi_configured(void);
bool wifi_setup_active(void);
bool wifi_get_ip(char *buf, size_t n);
// The station netif used by mDNS and AirPrint discovery.
esp_netif_t *wifi_station_netif(void);
// Blocking scan for the setup page (also usable outside the hotspot).
esp_err_t wifi_scan_nearby(setup_networks_t *list);
// Network byte order; exact station address and a unicast peer on its IPv4 subnet.
bool wifi_ipv4_on_link(uint32_t local, uint32_t peer);
// Current station IPv4 in network byte order, or 0 when not connected.
uint32_t wifi_ipv4_address(void);
int wifi_rssi(void);
