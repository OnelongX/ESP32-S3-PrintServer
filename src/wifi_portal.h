#pragma once
#include "esp_err.h"
#include "esp_netif.h"
#include "wifi_setup_form.h"

#define WIFI_SETUP_MAX_NETWORKS 12
typedef struct {
    char ssid[33];
    int rssi;
    bool secure;
} setup_network_t;
typedef struct {
    unsigned count;
    setup_network_t rows[WIFI_SETUP_MAX_NETWORKS];
} setup_networks_t;
// Called only from the provisioning task, never on the HTTP server thread.
void wifi_portal_poll_scan(esp_err_t (*scan)(setup_networks_t *));
void wifi_portal_add_network(setup_networks_t *list, const char *ssid, int rssi, bool secure);

esp_err_t wifi_portal_start(esp_netif_t *ap, esp_netif_t *sta, const wifi_setup_network_t *current,
                            bool has_wifi, const char *hostname_default, const char *name_default, bool physical);
bool wifi_portal_take(wifi_setup_config_t *out, bool *reuse_wifi);
// Main-web setup page: queue a manual SSID/password and read the last scan.
bool wifi_portal_submit_manual(const char *ssid, const char *password);
const setup_networks_t *wifi_portal_last_networks(void);
void wifi_portal_request_scan(void);
// The portal's own page chrome/CSS, reused by the main web's setup page.
const char *wifi_portal_page_head(void);
const char *wifi_portal_page_shell(void);
const char *wifi_portal_page_foot(void);
void wifi_portal_escape(char *out, size_t cap, const char *value);
void wifi_portal_result(bool success, const char *ip);
esp_err_t wifi_portal_stop(void);
