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
// A 32-byte SSID needs at most 64 bytes after JSON escaping.
#define WIFI_SCAN_JSON_CAP (64 + WIFI_SETUP_MAX_NETWORKS * 120)
size_t wifi_portal_scan_json(char *body, size_t capacity);
esp_err_t wifi_portal_request_scan(bool standalone);
extern const char wifi_picker_html[] asm("_binary_wifi_picker_html_start");
// Called only from the provisioning task, never on the HTTP server thread.
void wifi_portal_poll_scan(esp_err_t (*scan)(setup_networks_t *));
void wifi_portal_add_network(setup_networks_t *list, const char *ssid, int rssi, bool secure);

esp_err_t wifi_portal_start(esp_netif_t *ap, esp_netif_t *sta, const wifi_setup_network_t *current,
                            bool has_wifi, const char *hostname_default, const char *name_default, bool physical);
bool wifi_portal_take(wifi_setup_config_t *out, bool *reuse_wifi);
// Main-web setup page: queue a manual SSID/password and read the last scan.
bool wifi_portal_submit_manual(const wifi_setup_credentials_t *credentials);
// The portal's own page chrome/CSS, reused by the main web's setup page.
const char *wifi_portal_page_head(void);
const char *wifi_portal_page_shell(void);
const char *wifi_portal_page_foot(void);
// The IP is published only after the station trial and NVS save both succeed.
const char *wifi_portal_saved_ip(void);
bool wifi_portal_connecting(void);
#define WIFI_SUCCESS_HTML_CAP 1024
void wifi_portal_success_html(char *html, size_t capacity, const char *ip);
void wifi_portal_result(bool success, const char *ip, const char *reason);
esp_err_t wifi_portal_stop(void);

bool wifi_portal_failed(void);
