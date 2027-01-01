#include "setup_serial.h"
#include "wifi.h"
#include "access_control.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "local_config.h"
#include "nvs_flash.h"
#include "wifi_ipv4.h"
#include "wifi_portal.h"

#include <lwip/sockets.h>
#include <lwip/inet.h>
#include "wifi_setup_store.h"
#include "raw9100.h"
#include "raw9100_config.h"

#define STORED_TIMEOUT_MS 30000
#define TRIAL_TIMEOUT_MS 25000
#define SUCCESS_PAGE_MS 10000

static const char *TAG = "wifi_sta";
static atomic_bool s_link, s_retry, s_ready, s_configured, s_setup_active;
static TaskHandle_t s_captive_dns_task;
static atomic_bool s_captive_dns_stop;
static int s_retries;  // event loop only
static esp_netif_t *s_netif;
static esp_netif_t *s_ap_netif;
static void (*s_ap_ready_hook)(void);
static wifi_setup_network_t s_setup_network; // published before the AP HTTP service starts
static wifi_setup_network_t s_network; // immutable once s_ready is published
static SemaphoreHandle_t s_scan_lock;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        atomic_store(&s_link, false);
        if (atomic_load(&s_retry)) {
            const wifi_event_sta_disconnected_t *d = data;
            if (s_retries++ % 10 == 0)
                ESP_LOGW(TAG, "disconnected (reason %d), retrying", d->reason);
            esp_wifi_connect();
        }
    } else if ((base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) || (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP)) {
        atomic_store(&s_link, false);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        if (e->esp_netif != s_netif || !e->ip_info.ip.addr)
            return;
        ESP_LOGI(TAG, "connected, IP " IPSTR, IP2STR(&e->ip_info.ip));
        s_retries = 0;
        atomic_store(&s_link, true);
        // Repeater mode: the hotspot clients share the station uplink.
        if (s_ap_netif) {
            esp_err_t napt = esp_netif_napt_enable(s_ap_netif);
            if (napt == ESP_OK)
                ESP_LOGI(TAG, "NAPT enabled on the setup AP");
            else
                ESP_LOGW(TAG, "NAPT enable failed: %s", esp_err_to_name(napt));
        }
#ifdef CONFIG_LWIP_IPV6
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        esp_netif_create_ip6_linklocal(s_netif);
    } else if (base == IP_EVENT && id == IP_EVENT_GOT_IP6) {
        const ip_event_got_ip6_t *e = data;
        if (e->esp_netif == s_netif)
            ESP_LOGI(TAG, "IPv6 link-local " IPV6STR, IPV62STR(e->ip6_info.ip));
#endif
    }
}

static bool load_config(wifi_setup_config_t *out)
{
    if (wifi_setup_load(out))
        return true;
    // Legacy firmware with compile-time Wi-Fi can migrate without a visit to setup.
    wifi_setup_credentials_t *creds = &out->credentials;
    if (sizeof(WIFI_SSID) > sizeof(creds->ssid) || sizeof(WIFI_PASSWORD) > sizeof(creds->password))
        return false;
    snprintf(creds->ssid, sizeof(creds->ssid), "%s", WIFI_SSID);
    snprintf(creds->password, sizeof(creds->password), "%s", WIFI_PASSWORD);
    return wifi_setup_valid(creds);
}

esp_err_t wifi_request_setup(void)
{
    return atomic_load(&s_ready) ? wifi_setup_request_next_boot() : ESP_ERR_INVALID_STATE;
}

static esp_err_t station_config(const wifi_setup_config_t *config)
{
    ESP_RETURN_ON_ERROR(wifi_ipv4_apply(s_netif, &config->network, HOSTNAME), TAG, "station IPv4");
    const wifi_setup_credentials_t *cfg = &config->credentials;
    wifi_config_t sta = {0};
    memcpy(sta.sta.ssid, cfg->ssid, strlen(cfg->ssid));
    memcpy(sta.sta.password, cfg->password, strlen(cfg->password));
    sta.sta.threshold.authmode = cfg->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    sta.sta.pmf_cfg.capable = true;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &sta);
    wifi_setup_clear(&sta, sizeof(sta));
    return err;
}

static bool station_ip(char *buf, size_t n)
{
    esp_netif_ip_info_t ip;
    if (atomic_load(&s_link) && esp_netif_is_netif_up(s_netif) && esp_netif_get_ip_info(s_netif, &ip) == ESP_OK && ip.ip.addr) {
        snprintf(buf, n, IPSTR, IP2STR(&ip.ip));
        return true;
    }
    if (n)
        buf[0] = 0;
    return false;
}

static bool wait_for_station(const wifi_setup_config_t *cfg, int timeout_ms, char *ip, size_t n)
{
    const char *ssid = cfg->credentials.ssid;
    TickType_t start = xTaskGetTickCount();
    do {
        wifi_ap_record_t ap;
        if (atomic_load(&s_link) && esp_wifi_sta_get_ap_info(&ap) == ESP_OK &&
            memcmp(ap.ssid, ssid, strlen(ssid) + 1) == 0 && station_ip(ip, n) &&
            (!cfg->network.static_ip || !strcmp(ip, cfg->network.ip)))
            return true;
        vTaskDelay(pdMS_TO_TICKS(100));
    } while (xTaskGetTickCount() - start < pdMS_TO_TICKS(timeout_ms));
    return false;
}

static void build_ap_config(wifi_config_t *ap)
{
    uint8_t mac[6] = {0};
    (void)esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    memset(ap, 0, sizeof *ap);
    _Static_assert(sizeof(ap->ap.password) == WIFI_SETUP_AP_PASSWORD_SIZE, "unexpected AP password field size");
    (void)wifi_setup_ap_load((char *)ap->ap.password);
    int ssid_len = snprintf((char *)ap->ap.ssid, sizeof(ap->ap.ssid), "OnePrint-Setup-%02X%02X%02X",
                            mac[3], mac[4], mac[5]);
    ap->ap.ssid_len = (uint8_t)ssid_len;
    ap->ap.authmode = ap->ap.password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    // A fresh provisioning AP has no station channel to follow yet. Channel
    // zero made some clients miss the beacon entirely. Once STA connects in
    // APSTA mode, ESP32 may move the AP to the station channel as required.
    ap->ap.channel = 6;
    ap->ap.max_connection = 4;  // printing hotspot: several phones at once
    ap->ap.pmf_cfg.capable = true;
}

static esp_err_t setup_ap(void)
{
    wifi_config_t ap;
    build_ap_config(&ap);
    atomic_store(&s_retry, false);
    esp_err_t err = esp_wifi_stop();
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err == ESP_OK && s_ap_netif) {
        // Advertise the portal through DHCP option 114. Android, iOS and
        // recent Windows builds use this before issuing their HTTP probe.
        static const char portal_uri[] = "http://" WIFI_SETUP_IP "/";
        esp_err_t dhcp = esp_netif_dhcps_stop(s_ap_netif);
        if (dhcp == ESP_OK || dhcp == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
            dhcp = esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET,
                                          ESP_NETIF_CAPTIVEPORTAL_URI,
                                          (void *)portal_uri, sizeof(portal_uri) - 1);
            if (dhcp == ESP_OK)
                dhcp = esp_netif_dhcps_start(s_ap_netif);
        }
        if (dhcp != ESP_OK)
            ESP_LOGW(TAG, "captive portal DHCP option unavailable: %s", esp_err_to_name(dhcp));
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi setup: SSID %s; page: http://" WIFI_SETUP_IP "/", (char *)ap.ap.ssid);
    }
    wifi_setup_clear(&ap, sizeof(ap));
    return err;
}

// Phones often probe a hostname before sending the HTTP request. DHCP option
// 114 alone is insufficient on older iOS, Android and Windows builds. While
// setup is active, resolve every A query to the portal address.
static void captive_dns_task(void *arg)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) { vTaskDelete(NULL); return; }
    struct sockaddr_in bind_addr = {0};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(53);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
        close(fd); vTaskDelete(NULL); return;
    }
    struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    while (!atomic_load(&s_captive_dns_stop)) {
        uint8_t query[512];
        struct sockaddr_in peer = {0};
        socklen_t peer_len = sizeof(peer);
        int n = recvfrom(fd, query, sizeof(query), 0, (struct sockaddr *)&peer, &peer_len);
        if (n < 12 || atomic_load(&s_captive_dns_stop)) continue;
        size_t pos = 12;
        while (pos < (size_t)n && query[pos] != 0) {
            size_t jump = (size_t)query[pos] + 1;
            if (query[pos] & 0xc0 || jump > 64 || pos + jump > (size_t)n) { pos = 0; break; }
            pos += jump;
        }
        if (!pos || pos + 5 > (size_t)n) continue;
        pos += 5; // zero label, QTYPE and QCLASS
        if (pos > sizeof(query) - 16) continue;
        uint8_t reply[512];
        memcpy(reply, query, pos);
        reply[2] = 0x81; reply[3] = 0x80;
        reply[4] = 0; reply[5] = 1;
        reply[6] = 0; reply[7] = 1;
        reply[8] = reply[9] = reply[10] = reply[11] = 0;
        size_t out = pos;
        reply[out++] = 0xc0; reply[out++] = 0x0c;
        reply[out++] = 0; reply[out++] = 1;
        reply[out++] = 0; reply[out++] = 1;
        reply[out++] = 0; reply[out++] = 0; reply[out++] = 0; reply[out++] = 30;
        reply[out++] = 0; reply[out++] = 4;
        uint32_t portal = inet_addr(WIFI_SETUP_IP);
        memcpy(reply + out, &portal, sizeof(portal)); out += sizeof(portal);
        sendto(fd, reply, out, 0, (struct sockaddr *)&peer, peer_len);
    }
    close(fd);
    s_captive_dns_task = NULL;
    vTaskDelete(NULL);
}

static void captive_dns_start(void)
{
    if (s_captive_dns_task) return;
    atomic_store(&s_captive_dns_stop, false);
    xTaskCreate(captive_dns_task, "captive_dns", 3072, NULL, 3, &s_captive_dns_task);
}

static void captive_dns_stop(void)
{
    if (!s_captive_dns_task) return;
    atomic_store(&s_captive_dns_stop, true);
    for (int i = 0; i < 20 && s_captive_dns_task; ++i) vTaskDelay(pdMS_TO_TICKS(50));
}

static bool wait_for_netif_state(esp_netif_t *ap, bool up)
{
    TickType_t start = xTaskGetTickCount();
    do {
        if (esp_netif_is_netif_up(ap) == up)
            return true;
        vTaskDelay(pdMS_TO_TICKS(50));
    } while (xTaskGetTickCount() - start < pdMS_TO_TICKS(3000));
    return false;
}

// Blocking RF scan belongs to the provisioning task; the AP HTTP server
// stays responsive. The same task serializes scans with connection trials.
esp_err_t wifi_scan_nearby(setup_networks_t *list)
{
    if (!list)
        return ESP_ERR_INVALID_ARG;
    if (!s_scan_lock)
        return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_scan_lock, pdMS_TO_TICKS(15000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;

    memset(list, 0, sizeof(*list));
    ESP_LOGI(TAG, "Wi-Fi scan started, heap %u largest %u",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    // Limit time away from the AP between channels so the phone can keep
    // polling. Scanning just the AP's channel misses routers on other channels.
    (void)esp_wifi_scan_stop();
    wifi_scan_config_t cfg = {
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .show_hidden = true,
        .scan_time.active = {.min = 30, .max = 80},
        .home_chan_dwell_time = 100,
    };
    esp_err_t err = esp_wifi_scan_start(&cfg, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi scan start failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s_scan_lock);
        return err;
    }
    uint16_t count = 0;
    err = esp_wifi_scan_get_ap_num(&count);
    for (unsigned i = 0; err == ESP_OK && i < count; i++) {
        wifi_ap_record_t ap;
        err = esp_wifi_scan_get_ap_record(&ap);
        if (err != ESP_OK) break;
        if (ap.authmode == WIFI_AUTH_OPEN || ap.authmode == WIFI_AUTH_WPA2_PSK ||
            ap.authmode == WIFI_AUTH_WPA_WPA2_PSK || ap.authmode == WIFI_AUTH_WPA2_WPA3_PSK ||
            ap.authmode == WIFI_AUTH_WPA3_PSK)
            wifi_portal_add_network(list, (const char *)ap.ssid, ap.rssi, ap.authmode != WIFI_AUTH_OPEN);
    }
    esp_wifi_clear_ap_list(); // also free leftovers after a partial read
    ESP_LOGI(TAG, "Wi-Fi scan finished: %u networks, result %s, heap %u largest %u",
             list->count, esp_err_to_name(err),
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    xSemaphoreGive(s_scan_lock);
    return err;
}

static esp_err_t provision(const wifi_setup_config_t *saved, bool configured, bool physical)
{
    // A brand-new board, a factory reset or an explicit setup request never runs
    // the repeater branch below, so nothing has created the AP netif yet. The
    // portal cannot start without it (esp_netif_get_ip_info(NULL) fails).
    if (!s_ap_netif)
        s_ap_netif = esp_netif_create_default_wifi_ap();
    if (!s_ap_netif)
        return ESP_ERR_NO_MEM;

    esp_err_t err = setup_ap();
    esp_netif_t *ap = s_ap_netif;
    if (err == ESP_OK && ap)
        err = wait_for_netif_state(ap, true) ? ESP_OK : ESP_ERR_TIMEOUT;
    if (err == ESP_OK)
        captive_dns_start();
    // The portal can serve settings for minutes before the station is ready.
    // Keep this snapshot separate from the candidate being tried by provision().
    s_setup_network = saved->network;
    if (err == ESP_OK)
        err = wifi_portal_start(ap, s_netif, &saved->network, configured,
                                HOSTNAME, PRINTER_NAME, physical);
    if (err != ESP_OK) {
        esp_wifi_stop();
        return err;
    }
    // Publish setup before opening port 80. Even the first captive-portal
    // request must see the setup route and a form ready for submission.
    atomic_store(&s_setup_active, true);
    if (s_ap_ready_hook)
        s_ap_ready_hook();
    // RAW 9100 can run alongside the AP workbench on port 80 and
    // the recovery portal on 8080 (raw9100_start is idempotent).
    if (raw9100_configured() && raw9100_start(NULL) != ESP_OK)
        ESP_LOGW("wifi", "setup AP: RAW 9100 unavailable");
    while (true) {
        wifi_setup_config_t cfg;
        bool reuse_wifi;
        if (!wifi_portal_take(&cfg, &reuse_wifi)) {
            wifi_portal_poll_scan(wifi_scan_nearby);
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        // Let the browser receive the pending page before APSTA changes channel.
        vTaskDelay(pdMS_TO_TICKS(500));
        atomic_store(&s_link, false);
        if (reuse_wifi) cfg.credentials = saved->credentials;
        // A failed trial may still be delivering its disconnect event. Apply
        // the next mode only once STA is down, never to the provisioning AP.
        err = wait_for_netif_state(s_netif, false) ? station_config(&cfg) : ESP_ERR_TIMEOUT;
        if (err == ESP_OK) err = esp_wifi_connect();
        char ip[16];
        if (err == ESP_OK && !wait_for_station(&cfg, TRIAL_TIMEOUT_MS, ip, sizeof(ip)))
            err = ESP_ERR_TIMEOUT;
        if (err == ESP_OK) {
            err = wifi_setup_save(&cfg);
            if (err == ESP_OK) s_network = cfg.network;
        }
        wifi_setup_clear(&cfg, sizeof(cfg));
        if (err == ESP_OK) {
            atomic_store(&s_configured, true);
            wifi_portal_result(true, ip, NULL);
            vTaskDelay(pdMS_TO_TICKS(SUCCESS_PAGE_MS));
            break;
        }
        ESP_LOGW(TAG, "Wi-Fi configuration not saved: %s", esp_err_to_name(err));
        esp_wifi_disconnect();
        atomic_store(&s_link, false);
        // Keep APSTA for subsequent list refreshes; auto-retry is disabled.
        wifi_portal_result(false, NULL, esp_err_to_name(err));
    }
    err = wifi_portal_stop();
    captive_dns_stop();
    atomic_store(&s_setup_active, false);
    // Keep the AP up (APSTA): 192.168.4.1 stays reachable and NAPT gives the
    // hotspot clients internet through the station link.
    if (err != ESP_OK) {
        esp_wifi_stop();
        return err;
    }
    atomic_store(&s_retry, true);
    if (!atomic_load(&s_link))
        esp_wifi_connect();
    return ESP_OK;
}

void wifi_set_ap_ready_hook(void (*cb)(void))
{
    s_ap_ready_hook = cb;
}

esp_err_t wifi_start(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs erase");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs");
    s_scan_lock = xSemaphoreCreateMutex();
    if (!s_scan_lock)
        return ESP_ERR_NO_MEM;
    err = access_control_init();
    if (err != ESP_OK) ESP_LOGW(TAG, "access list invalid; jobs blocked until repaired in setup: %s", esp_err_to_name(err));
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");
    s_netif = esp_netif_create_default_wifi_sta();
    if (!s_netif)
        return ESP_ERR_NO_MEM;

    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("wifi_init", ESP_LOG_WARN);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "wifi storage");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "wifi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL), TAG, "IP events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_event, NULL), TAG, "IP lost events");
#ifdef CONFIG_LWIP_IPV6
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_GOT_IP6, on_event, NULL), TAG, "IPv6 events");
#endif
    // Choose the mode before starting. A configured device runs APSTA so the
    // hotspot stays up as a Wi-Fi repeater (NAPT) next to the station link.
    wifi_setup_config_t cfg = {0};
    bool online = false;
    bool requested = false;
    err = wifi_setup_take_request(&requested);
    if (err != ESP_OK)
        ESP_LOGW(TAG, "cannot consume setup flag: %s", esp_err_to_name(err));
    bool configured = load_config(&cfg);
    atomic_store(&s_configured, configured);
    bool repeater = configured && !requested;
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(repeater ? WIFI_MODE_APSTA : WIFI_MODE_STA), TAG, "mode");
    if (repeater) {
        if (!s_ap_netif)
            s_ap_netif = esp_netif_create_default_wifi_ap();
        if (!s_ap_netif)
            return ESP_ERR_NO_MEM;
        wifi_config_t ap;
        build_ap_config(&ap);
        err = esp_wifi_set_config(WIFI_IF_AP, &ap);
        wifi_setup_clear(&ap, sizeof(ap));
        ESP_RETURN_ON_ERROR(err, TAG, "AP config");
    }
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
#ifndef PRINTSERVER_QEMU_SELFTEST
    setup_serial_start();
#endif
    // A sleeping station answers mDNS and IPP slowly.
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "power save");
    if (repeater) {
        if (s_ap_netif)
            wait_for_netif_state(s_ap_netif, true);
        atomic_store(&s_retry, true);
        err = station_config(&cfg);
        if (err == ESP_OK) err = esp_wifi_connect();
        char ip[16];
        online = err == ESP_OK && wait_for_station(&cfg, STORED_TIMEOUT_MS, ip, sizeof(ip));
    }
    if (online)
        s_network = cfg.network;
    else
        err = provision(&cfg, configured, requested);
    wifi_setup_clear(&cfg, sizeof(cfg));
    ESP_RETURN_ON_ERROR(err, TAG, "Wi-Fi setup");
    while (!atomic_load(&s_link))
        vTaskDelay(pdMS_TO_TICKS(100));
    atomic_store(&s_ready, true);

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp);
    return ESP_OK;
}

const char *wifi_hostname(void)
{
    return atomic_load(&s_ready) && *s_network.hostname ? s_network.hostname : HOSTNAME;
}

const char *wifi_discovery_name(void)
{
    return atomic_load(&s_ready) && *s_network.name ? s_network.name : PRINTER_NAME;
}

bool wifi_uses_static_ip(void)
{
    return atomic_load(&s_ready) && s_network.static_ip;
}

void wifi_get_setup_network(wifi_setup_network_t *out)
{
    *out = s_setup_network;
}

bool wifi_get_network_config(wifi_setup_network_t *out)
{
    if (!out || !atomic_load(&s_ready)) return false;
    *out = s_network;
    return true;
}

esp_err_t wifi_update_network_config(const wifi_setup_network_t *network)
{
    if (!network || !wifi_setup_network_valid(network)) return ESP_ERR_INVALID_ARG;
    if (!atomic_load(&s_ready)) return ESP_ERR_INVALID_STATE;
    wifi_setup_config_t cfg = {0};
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (load_config(&cfg)) {
        cfg.network = *network;
        err = wifi_setup_save(&cfg);
    }
    wifi_setup_clear(&cfg, sizeof(cfg));
    return err;
}

esp_err_t wifi_update_ap_password(const char *password)
{
    if (!wifi_setup_ap_setting_valid(password)) return ESP_ERR_INVALID_ARG;
    esp_err_t err = wifi_setup_ap_save(password);
    if (err != ESP_OK) return err;
    if (!s_ap_netif || !atomic_load(&s_ready)) return ESP_OK;
    wifi_config_t ap;
    build_ap_config(&ap);
    err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    wifi_setup_clear(&ap, sizeof(ap));
    return err;
}

bool wifi_configured(void)
{
    return atomic_load(&s_configured);
}

bool wifi_setup_active(void)
{
    return atomic_load(&s_setup_active);
}

bool wifi_connected(void)
{
    return atomic_load(&s_ready) && atomic_load(&s_link);
}

bool wifi_get_ip(char *buf, size_t n)
{
    // During the success page grace period the workbench is already live.
    if (atomic_load(&s_ready) || wifi_portal_saved_ip())
        return station_ip(buf, n);
    if (n)
        buf[0] = 0;
    return false;
}

esp_netif_t *wifi_station_netif(void)
{
    return s_netif;
}

uint32_t wifi_ipv4_address(void)
{
    esp_netif_ip_info_t info;
    if (!wifi_connected() || !s_netif || !esp_netif_is_netif_up(s_netif) ||
        esp_netif_get_ip_info(s_netif, &info) != ESP_OK)
        return 0;
    return info.ip.addr;
}

bool wifi_ipv4_on_link(uint32_t local, uint32_t peer)
{
    esp_netif_ip_info_t info;
    if (!wifi_connected() || wifi_setup_active() || !s_netif ||
        !esp_netif_is_netif_up(s_netif) || esp_netif_get_ip_info(s_netif, &info) != ESP_OK ||
        !local || local != info.ip.addr || local == peer || !info.netmask.addr) return false;
    uint32_t hostmask = ~info.netmask.addr;
    return (local & info.netmask.addr) == (peer & info.netmask.addr) &&
           (peer & hostmask) != 0 && (peer & hostmask) != hostmask;
}

int wifi_rssi(void)
{
    int rssi = 0;
    if (!wifi_connected() || esp_wifi_sta_get_rssi(&rssi) != ESP_OK)
        return 0;
    return rssi;
}
