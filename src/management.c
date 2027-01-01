#include "management.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "web_ota.h"
#include "cloud_control.h"
#include "admin_auth.h"
#include "recovery.h"
#include "printer_fw_store.h"
#include "usbip_server.h"
#include "status_led.h"
#include "nvs.h"
#include "printer_driver.h"
#include <pthread.h>

#include <arpa/inet.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "access_control.h"
#include "esp_random.h"
#include "esp_system.h"
#include "events.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "printer_queues.h"
#include "wifi.h"
#include "wifi_setup_store.h"

#define NETWORK_PATH "/api/settings/network"
#define USBIP_PATH "/api/settings/usbip"
#define PRINT_PATH "/api/settings/print"
#define PRINT_NS "net_setup"
#define PRINT_KEY "print_dpi"
#define LED_PATH "/api/settings/led"
#define ACCESS_PATH "/api/settings/access"
#define HEALTH_PATH "/api/settings/health"
#define FACTORY_RESET_PATH "/api/settings/factory-reset"
#define DRIVER_PACK_PATH "/api/settings/driver-pack"
#define HOTSPOT_PATH "/api/settings/hotspot"
#define REBOOT_PATH "/api/reboot"
#define SETTINGS_TYPE "application/x-espprint-settings"
#define JSON_HEADERS "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"

static const management_hooks_t *s_hooks;
static char s_csrf[WIFI_SETUP_TOKEN_BYTES + 1];
static char s_login_csrf[WIFI_SETUP_TOKEN_BYTES + 1];
static atomic_bool s_restarting;
static atomic_uint s_settings_failures;
static pthread_mutex_t s_print_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_csrf_lock = PTHREAD_MUTEX_INITIALIZER;

static void rotate_csrf(void)
{
    char next[WIFI_SETUP_TOKEN_BYTES + 1];
    admin_random(next, WIFI_SETUP_TOKEN_BYTES / 2);
    pthread_mutex_lock(&s_csrf_lock);
    memcpy(s_csrf, next, sizeof(s_csrf));
    pthread_mutex_unlock(&s_csrf_lock);
    wifi_setup_clear(next, sizeof(next));
}

static void copy_csrf(char out[WIFI_SETUP_TOKEN_BYTES + 1])
{
    pthread_mutex_lock(&s_csrf_lock);
    memcpy(out, s_csrf, WIFI_SETUP_TOKEN_BYTES + 1);
    pthread_mutex_unlock(&s_csrf_lock);
}

void management_copy_csrf(char out[WIFI_SETUP_TOKEN_BYTES + 1])
{
    copy_csrf(out);
}

static bool path_eq(const char *path, size_t n, const char *route)
{
    return strlen(route) == n && !memcmp(path, route, n);
}

void management_note_worker_failure(void)
{
    atomic_fetch_add(&s_settings_failures, 1);
}

void management_init(const management_hooks_t *hooks)
{
    rotate_csrf();
    admin_random(s_login_csrf, WIFI_SETUP_TOKEN_BYTES / 2);
    admin_init();
    uint16_t dpi = 600;
    nvs_handle_t store;
    if (nvs_open(PRINT_NS, NVS_READONLY, &store) == ESP_OK) {
        if (nvs_get_u16(store, PRINT_KEY, &dpi) != ESP_OK || (dpi != 300 && dpi != 600))
            dpi = 600;
        nvs_close(store);
    }
    printer_set_preferred_dpi(dpi);
    s_hooks = hooks;
}

bool management_restarting(void)
{
    return atomic_load(&s_restarting);
}

static void json(airprint_http_t *h, const char *status, const char *body)
{
    airprint_http_send_ex(h, status, "application/json", JSON_HEADERS, body, strlen(body));
}

static void get_health(airprint_http_t *h)
{
    multi_heap_info_t ram, ps;
    heap_caps_get_info(&ram, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    heap_caps_get_info(&ps, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char body[384];
    snprintf(body, sizeof body,
             "{\"uptime\":%u,\"reset\":%u,\"otaFailures\":%u,\"settingsFailures\":%u,"
             "\"internal\":{\"free\":%u,\"minimum\":%u,\"largest\":%u},"
             "\"psram\":{\"free\":%u,\"minimum\":%u,\"largest\":%u}}",
             (unsigned)(esp_timer_get_time() / 1000000), (unsigned)esp_reset_reason(),
             web_ota_worker_failures(), atomic_load(&s_settings_failures), (unsigned)ram.total_free_bytes,
             (unsigned)ram.minimum_free_bytes, (unsigned)ram.largest_free_block,
             (unsigned)ps.total_free_bytes, (unsigned)ps.minimum_free_bytes,
             (unsigned)ps.largest_free_block);
    json(h, "200 OK", body);
}

static void get_network(airprint_http_t *h)
{
    wifi_setup_network_t cfg;
    bool setup_only = !s_hooks->read_network(&cfg);
    if (setup_only && s_hooks->read_setup_network) {
        s_hooks->read_setup_network(&cfg);
    } else if (setup_only) {
        json(h, "503 Service Unavailable", "{\"error\":\"network_unavailable\"}");
        return;
    }
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    char buf[672]; // Includes the optional setup flag and escaped names.
    size_t p = snprintf(buf, sizeof(buf), "{\"token\":\"%s\",\"mode\":\"%s\"",
                        csrf, cfg.static_ip ? "static" : "dhcp");
    if (setup_only) p += snprintf(buf + p, sizeof(buf) - p, ",\"setupOnly\":true");
    const struct { const char *key, *value; } fields[] = {
        {"ip", cfg.ip}, {"mask", cfg.mask}, {"gateway", cfg.gateway},
        {"dns", cfg.dns}, {"hostname", cfg.hostname}, {"name", cfg.name},
        {"defaultHostname", s_hooks->default_hostname},
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        p += snprintf(buf + p, sizeof(buf) - p, ",\"%s\":", fields[i].key);
        p = events_json_str(buf, p, sizeof(buf), fields[i].value);
    }
    buf[p++] = '}';
    buf[p] = 0;
    json(h, "200 OK", buf);
}

static void get_access(airprint_http_t *h)
{
    access_config_t cfg;
    access_control_get(&cfg);
    // Bounds include quoted/escaped notes, full IPv6 literals, and row keys.
    const size_t cap = 192 + ACCESS_MAX_DEVICES * (96 + ACCESS_ADDRESS_SIZE + 2 * ACCESS_NAME_MAX);
    char *buf = malloc(cap);
    if (!buf) {
        json(h, "503 Service Unavailable", "{\"error\":\"unavailable\"}");
        return;
    }
    struct sockaddr_storage peer, local;
    access_address_t mac;
    char current[ACCESS_ADDRESS_SIZE] = "";
    if (airprint_http_peer_sockaddr(h, &peer) && airprint_http_local_sockaddr(h, &local) &&
        access_peer_mac(&peer, &local, &mac)) access_address_text(&mac, current);
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    size_t p = snprintf(buf, cap, "{\"token\":\"%s\",\"enabled\":%s,\"setupOnly\":%s,\"currentMac\":\"%s\",\"devices\":[",
                        csrf, cfg.enabled ? "true" : "false",
                        s_hooks->access_setup_only ? "true" : "false", current);
    for (unsigned i = 0; i < cfg.count; ++i) {
        const access_device_t *d = &cfg.devices[i];
        char address[ACCESS_ADDRESS_SIZE];
        access_address_text(&d->address, address);
        p += snprintf(buf + p, cap - p, "%s{\"%s\":\"%s\",\"name\":", i ? "," : "",
                      d->address.family == ACCESS_MAC_FAMILY ? "mac" : "ip", address);
        p = events_json_str(buf, p, cap, d->name);
        p += snprintf(buf + p, cap - p, ",\"print\":%s,\"scan\":%s}",
                      d->permissions & ACCESS_PRINT ? "true" : "false",
                      d->permissions & ACCESS_SCAN ? "true" : "false");
    }
    memcpy(buf + p, "]}", 3);
    json(h, "200 OK", buf);
    free(buf);
}

static void save_access(airprint_http_t *h, const char *body, size_t len)
{
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    access_config_t cfg;
    if (!access_control_parse(body, len, csrf, &cfg)) {
        json(h, "400 Bad Request", "{\"error\":\"invalid_access\"}");
        return;
    }
    if (access_control_save(&cfg) != ESP_OK) {
        json(h, "500 Internal Server Error", "{\"error\":\"save_failed\"}");
        return;
    }
    events_poke();
    json(h, "200 OK", "{\"ok\":true}");
}

static bool same_network(const wifi_setup_network_t *a, const wifi_setup_network_t *b)
{
    return a->static_ip == b->static_ip && !strcmp(a->ip, b->ip) && !strcmp(a->mask, b->mask) &&
           !strcmp(a->gateway, b->gateway) && !strcmp(a->dns, b->dns) &&
           !strcmp(a->hostname, b->hostname) && !strcmp(a->name, b->name);
}

static void save_network(airprint_http_t *h, const char *body, size_t len)
{
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    wifi_setup_network_t cfg, current;
    if (!wifi_setup_network_parse(body, len, csrf, &cfg)) {
        json(h, "400 Bad Request", "{\"error\":\"invalid_network\"}");
        return;
    }
    if (!s_hooks->read_network(&current)) {
        json(h, "503 Service Unavailable", "{\"error\":\"network_unavailable\"}");
        return;
    }
    if (same_network(&current, &cfg)) {
        json(h, "200 OK", "{\"changed\":false}");
        return;
    }
    if (atomic_exchange(&s_restarting, true)) {
        json(h, "409 Conflict", "{\"error\":\"busy\"}");
        return;
    }
    if (!s_hooks->enter_restart()) {
        atomic_store(&s_restarting, false);
        json(h, "409 Conflict", "{\"error\":\"busy\"}");
        return;
    }
    if (s_hooks->save_network(&cfg) != ESP_OK) {
        s_hooks->leave_restart();
        atomic_store(&s_restarting, false);
        json(h, "500 Internal Server Error", "{\"error\":\"save_failed\"}");
        return;
    }
    airprint_http_close_after_response(h);
    json(h, "202 Accepted", "{\"changed\":true}");
    s_hooks->restart();
    // The real callback never returns. The emulator exercises save without a reboot.
    s_hooks->leave_restart();
    atomic_store(&s_restarting, false);
}

// Do not serve a CSRF token to an attacker-controlled DNS name rebound to
// this device. Accept the active .local hostname or the actual socket IP.
static bool local_authority(airprint_http_t *h)
{
    const char *host = airprint_http_host(h);
    bool bracketed = *host == '[';
    const char *end = bracketed ? strchr(++host, ']') : strchr(host, ':');
    if (!end) {
        if (bracketed) return false;
        end = host + strlen(host);
    }
    char label[80];
    size_t len = end - host;
    if (!len || len >= sizeof(label)) return false;
    memcpy(label, host, len);
    label[len] = 0;
    const char *port = end + bracketed;
    if (*port && (*port++ != ':' || !*port || port[strspn(port, "0123456789")])) return false;

    wifi_setup_network_t cfg;
    if (!bracketed && s_hooks && s_hooks->read_network && s_hooks->read_network(&cfg)) {
        char expected[80];
        int n = snprintf(expected, sizeof(expected), "%s.local",
                         *cfg.hostname ? cfg.hostname : s_hooks->default_hostname);
        if (n > 0 && n < sizeof(expected) && !strcasecmp(label, expected)) return true;
    }
    struct sockaddr_storage local;
    if (!airprint_http_local_sockaddr(h, &local)) return false;
    // Use the existing strict IP parser (including IPv4-mapped normalization).
    access_address_t supplied, actual = {0};
    if (!access_address_parse(label, &supplied)) return false;
    if (local.ss_family == AF_INET) {
        actual.family = 4;
        memcpy(actual.bytes, &((struct sockaddr_in *)&local)->sin_addr, 4);
#if CONFIG_LWIP_IPV6
    } else if (local.ss_family == AF_INET6) {
        const struct in6_addr *addr = &((struct sockaddr_in6 *)&local)->sin6_addr;
        if (IN6_IS_ADDR_V4MAPPED(addr)) {
            actual.family = 4;
            memcpy(actual.bytes, addr->s6_addr + 12, 4);
        } else {
            actual.family = 6;
            memcpy(actual.bytes, addr, 16);
        }
#endif
    }
    return !memcmp(&supplied, &actual, sizeof(actual));
}

bool management_local_authority(airprint_http_t *h)
{
    return local_authority(h);
}

// Signed OTA and physical recovery retain their independent authorization.
// Public queue selection, printer/scan capabilities, and document submission
// remain available under the separate print/scan access policy.
static void get_usbip(airprint_http_t *h)
{
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    char body[160];
    snprintf(body, sizeof(body), "{\"token\":\"%s\",\"enabled\":%s,\"automatic\":true,\"port\":3240}",
             csrf, usbip_enabled() ? "true" : "false");
    json(h, "200 OK", body);
}

static void get_hotspot(airprint_http_t *h)
{
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1], password[WIFI_SETUP_AP_PASSWORD_SIZE];
    copy_csrf(csrf);
    esp_err_t err = wifi_setup_ap_load(password);
    if (err != ESP_OK) {
        wifi_setup_clear(password, sizeof(password));
        json(h, "503 Service Unavailable", "{\"error\":\"hotspot_unavailable\"}");
        return;
    }
    char body[192];
    snprintf(body, sizeof(body), "{\"token\":\"%s\",\"open\":%s,\"active\":%s}",
             csrf, password[0] ? "false" : "true", wifi_setup_active() ? "true" : "false");
    wifi_setup_clear(password, sizeof(password));
    json(h, "200 OK", body);
}

static void save_hotspot(airprint_http_t *h, const char *body, size_t len)
{
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1], mode[10] = {0};
    char password[WIFI_SETUP_AP_PASSWORD_SIZE] = {0}, confirm[WIFI_SETUP_AP_PASSWORD_SIZE] = {0};
    copy_csrf(csrf);
    const wifi_setup_field_t fields[] = {
        {"mode", mode, sizeof(mode)}, {"password", password, sizeof(password)},
        {"confirm", confirm, sizeof(confirm)},
    };
    bool valid = wifi_setup_parse_fields(body, len, WIFI_SETUP_AP_FORM_MAX, csrf, fields, 3) &&
                 ((!strcmp(mode, "open") && !password[0] && !confirm[0]) ||
                  (!strcmp(mode, "password") && wifi_setup_ap_password_valid(password) && !strcmp(password, confirm)));
    if (!valid) {
        wifi_setup_clear(password, sizeof(password));
        wifi_setup_clear(confirm, sizeof(confirm));
        json(h, "400 Bad Request", "{\"error\":\"invalid_hotspot\"}");
        return;
    }
    esp_err_t err = wifi_update_ap_password(!strcmp(mode, "open") ? "" : password);
    wifi_setup_clear(password, sizeof(password));
    wifi_setup_clear(confirm, sizeof(confirm));
    if (err != ESP_OK) {
        json(h, "500 Internal Server Error", "{\"error\":\"save_failed\"}");
        return;
    }
    get_hotspot(h);
}

static void save_usbip(airprint_http_t *h, const char *body, size_t len)
{
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    char enabled[2];
    const wifi_setup_field_t fields[] = {{"enabled", enabled, sizeof(enabled)}};
    if (!wifi_setup_parse_fields(body, len, 160, csrf, fields, 1) ||
        (strcmp(enabled, "0") && strcmp(enabled, "1"))) {
        json(h, "400 Bad Request", "{\"error\":\"invalid_request\"}");
        return;
    }
    if (usbip_set_enabled(enabled[0] == '1') != ESP_OK) {
        json(h, "500 Internal Server Error", "{\"error\":\"save_failed\"}");
        return;
    }
    events_poke();
    get_usbip(h);
    // usbip_set_enabled applies the preference immediately.
}

static void get_print_quality(airprint_http_t *h)
{
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    char body[96];
    snprintf(body, sizeof body, "{\"token\":\"%s\",\"defaultDpi\":%d}", csrf, printer_preferred_dpi());
    json(h, "200 OK", body);
}

static void save_print_quality(airprint_http_t *h, const char *body, size_t len)
{
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    char value[4];
    const wifi_setup_field_t fields[] = {{"dpi", value, sizeof value}};
    if (!wifi_setup_parse_fields(body, len, 160, csrf, fields, 1) ||
        (strcmp(value, "300") && strcmp(value, "600"))) {
        json(h, "400 Bad Request", "{\"error\":\"invalid_request\"}");
        return;
    }
    int dpi = value[0] == '3' ? 300 : 600;
    esp_err_t err = ESP_OK;
    pthread_mutex_lock(&s_print_lock);
    if (dpi != printer_preferred_dpi()) {
        nvs_handle_t store;
        err = nvs_open(PRINT_NS, NVS_READWRITE, &store);
        if (err == ESP_OK) {
            err = nvs_set_u16(store, PRINT_KEY, dpi);
            if (err == ESP_OK) err = nvs_commit(store);
            nvs_close(store);
        }
        if (err == ESP_OK) printer_set_preferred_dpi(dpi);
    }
    pthread_mutex_unlock(&s_print_lock);
    if (err != ESP_OK) {
        json(h, "500 Internal Server Error", "{\"error\":\"save_failed\"}");
        return;
    }
    get_print_quality(h);
}

static void get_led(airprint_http_t *h)
{
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    char body[96];
    snprintf(body, sizeof(body), "{\"token\":\"%s\",\"enabled\":%s}",
             csrf, status_led_enabled() ? "true" : "false");
    json(h, "200 OK", body);
}

static void save_led(airprint_http_t *h, const char *body, size_t len)
{
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    char enabled[2];
    const wifi_setup_field_t fields[] = {{"enabled", enabled, sizeof(enabled)}};
    if (!wifi_setup_parse_fields(body, len, 160, csrf, fields, 1) ||
        (strcmp(enabled, "0") && strcmp(enabled, "1"))) {
        json(h, "400 Bad Request", "{\"error\":\"invalid_request\"}");
        return;
    }
    static pthread_mutex_t led_lock = PTHREAD_MUTEX_INITIALIZER;
    bool target = enabled[0] == '1';
    pthread_mutex_lock(&led_lock);
    esp_err_t err = status_led_enabled() == target ? ESP_OK : status_led_set_enabled(target);
    pthread_mutex_unlock(&led_lock);
    if (err != ESP_OK) {
        json(h, "500 Internal Server Error", "{\"error\":\"save_failed\"}");
        return;
    }
    events_poke();
    get_led(h);
}

static bool admin_route(const char *method, const char *path)
{
    bool read = !strcmp(method, "GET") || !strcmp(method, "HEAD");
    size_t n = strcspn(path, "?#");
    if (path_eq(path, n, PRINT_PATH) || path_eq(path, n, HEALTH_PATH) || path_eq(path, n, NETWORK_PATH) ||
        path_eq(path, n, USBIP_PATH) || path_eq(path, n, LED_PATH) || path_eq(path, n, ACCESS_PATH) ||
        path_eq(path, n, HOTSPOT_PATH) ||
        path_eq(path, n, "/api/settings/cloud") || path_eq(path, n, "/api/settings/recovery") ||
        path_eq(path, n, FACTORY_RESET_PATH) || path_eq(path, n, DRIVER_PACK_PATH) ||
        path_eq(path, n, "/api/usb-diagnostics")) return true;
    if (read) return false;
    return path_eq(path, n, REBOOT_PATH) || path_eq(path, n, "/api/settings/printer-queues") ||
           path_eq(path, n, "/api/printer-target") || path_eq(path, n, "/api/printer-target/test") ||
           path_eq(path, n, "/api/scan-target") || path_eq(path, n, "/api/scan-target/test") ||
           (n >= 15 && !memcmp(path, "/api/printer-fw", 15) && (n == 15 || path[15] == '/'));
}

static void admin_reply(airprint_http_t *h, const char *session)
{
    char headers[256];
    snprintf(headers, sizeof(headers), JSON_HEADERS "Set-Cookie: oneprint_admin=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=%d\r\n",
             session ? session : "", session ? 28800 : 0);
    const char body[] = "{\"ok\":true}";
    airprint_http_send_ex(h, "200 OK", "application/json", headers, body, sizeof(body)-1);
}

static bool admin_http(airprint_http_t *h, const char *method, const char *path)
{
    size_t n = strcspn(path, "?#");
    if (!path_eq(path, n, "/api/settings/admin")) return false;
    if (!local_authority(h)) {
        airprint_http_close_after_response(h);
        json(h, "403 Forbidden", "{\"error\":\"invalid_host\"}");
        return true;
    }
    admin_state_t state = admin_state();
    const char *session = airprint_http_admin_session(h);
    bool logged_in = admin_session_valid(session);
    if (!strcmp(method, "GET")) {
        char response[160];
        snprintf(response, sizeof(response), "{\"enabled\":%s,\"authenticated\":%s,\"available\":%s,\"csrf\":\"%s\"}",
                 state != ADMIN_OPEN ? "true" : "false", logged_in ? "true" : "false",
                 state != ADMIN_ERROR ? "true" : "false", s_login_csrf);
        json(h, "200 OK", response);
        return true;
    }
    if (strcmp(method, "POST")) {
        json(h, "405 Method Not Allowed", "{\"error\":\"invalid_request\"}");
        return true;
    }
    int64_t len = airprint_http_body_length(h);
    char body[512], action[12] = {0}, password[64] = {0};
    const wifi_setup_field_t fields[] = {{"action", action, sizeof(action)}, {"password", password, sizeof(password)}};
    bool valid = len > 0 && len <= sizeof(body) && !strcmp(airprint_http_content_type(h), SETTINGS_TYPE) &&
                 airprint_http_read_body(h, body, len) == len &&
                 wifi_setup_parse_fields(body, len, sizeof(body), s_login_csrf, fields, 2);
    wifi_setup_clear(body, sizeof(body));
    if (!valid) {
        airprint_http_close_after_response(h);
        json(h, "400 Bad Request", "{\"error\":\"invalid_request\"}");
    } else if (!strcmp(action, "logout")) {
        admin_logout(session);
        rotate_csrf();
        admin_reply(h, NULL);
    } else if (state != ADMIN_LOCKED) {
        json(h, "403 Forbidden", "{\"error\":\"admin_setup_required\"}");
    } else if (!strcmp(action, "login")) {
        char new_session[65] = {0};
        esp_err_t err = admin_login(password, new_session);
        if (err == ESP_OK) admin_reply(h, new_session);
        else if (err == ESP_ERR_TIMEOUT) json(h, "429 Too Many Requests", "{\"error\":\"admin_throttled\"}");
        else json(h, "401 Unauthorized", "{\"error\":\"admin_password_invalid\"}");
        wifi_setup_clear(new_session, sizeof(new_session));
    } else if (!strcmp(action, "change")) {
        if (!logged_in) json(h, "401 Unauthorized", "{\"error\":\"admin_required\"}");
        else if (!admin_password_valid(password)) json(h, "400 Bad Request", "{\"error\":\"admin_password_format\"}");
        else if (admin_set_password(password, session) != ESP_OK) json(h, "503 Service Unavailable", "{\"error\":\"save_failed\"}");
        else { rotate_csrf(); admin_reply(h, NULL); }
    } else json(h, "400 Bad Request", "{\"error\":\"invalid_request\"}");
    wifi_setup_clear(password, sizeof(password));
    return true;
}

// Local, CSRF-protected recovery: clears Wi-Fi, cloud and driver settings and
// restarts into the setup hotspot. Never reachable through the cloud.
static bool recovery_http(airprint_http_t *h, const char *method, const char *csrf)
{
    if (!local_authority(h)) {
        airprint_http_close_after_response(h);
        json(h, "403 Forbidden", "{\"error\":\"invalid_host\"}");
        return true;
    }
    int64_t len = airprint_http_body_length(h);
    char body[96];
    const size_t l = strlen(csrf);
    bool ok = !strcmp(method, "POST") && len > 0 && len < (int64_t)sizeof body &&
              !strcmp(airprint_http_content_type(h), SETTINGS_TYPE) &&
              airprint_http_read_body(h, body, len) == len &&
              (size_t)len == l + 1 + 8 && !memcmp(body, csrf, l) && body[l] == '\n' &&
              !memcmp(body + l + 1, "recovery", 8);
    wifi_setup_clear(body, sizeof body);
    if (!ok) {
        airprint_http_close_after_response(h);
        json(h, "400 Bad Request", "{\"error\":\"invalid_request\"}");
        return true;
    }
    if (!s_hooks || atomic_exchange(&s_restarting, true)) {
        json(h, "409 Conflict", "{\"error\":\"busy\"}");
        return true;
    }
    if (!s_hooks->enter_restart()) {
        atomic_store(&s_restarting, false);
        json(h, "409 Conflict", "{\"error\":\"busy\"}");
        return true;
    }
    if (!recovery_trigger()) {
        s_hooks->leave_restart();
        atomic_store(&s_restarting, false);
        json(h, "503 Service Unavailable", "{\"error\":\"unavailable\"}");
        return true;
    }
    airprint_http_close_after_response(h);
    json(h, "200 OK", "{\"ok\":true}");
    return true;
}

// Local, CSRF-protected factory reset for customer delivery: erases the entire
// NVS partition (including custom AP and LAN admin passwords), coredump, and
// optionally the prn_fw HP cold-boot firmware slot, then restarts into factory setup AP.
static bool factory_reset_http(airprint_http_t *h, const char *method, const char *csrf)
{
    if (!local_authority(h)) {
        airprint_http_close_after_response(h);
        json(h, "403 Forbidden", "{\"error\":\"invalid_host\"}");
        return true;
    }
    if (strcmp(method, "POST")) {
        json(h, "405 Method Not Allowed", "{\"error\":\"invalid_request\"}");
        return true;
    }
    int64_t len = airprint_http_body_length(h);
    char body[192], confirm[16] = {0}, clear_pfw[4] = {0};
    const wifi_setup_field_t fields[] = {
        {"confirm", confirm, sizeof(confirm)},
        {"clear_printer_fw", clear_pfw, sizeof(clear_pfw)},
    };
    bool ok = len > 0 && len <= (int64_t)sizeof(body) &&
              !strcmp(airprint_http_content_type(h), SETTINGS_TYPE) &&
              airprint_http_read_body(h, body, len) == len &&
              wifi_setup_parse_fields(body, (size_t)len, sizeof(body), csrf, fields, 2) &&
              !strcmp(confirm, "FACTORY-RESET") &&
              (!strcmp(clear_pfw, "0") || !strcmp(clear_pfw, "1"));
    wifi_setup_clear(body, sizeof(body));
    if (!ok) {
        airprint_http_close_after_response(h);
        json(h, "400 Bad Request", "{\"error\":\"invalid_request\"}");
        return true;
    }
    if (!s_hooks || atomic_exchange(&s_restarting, true)) {
        json(h, "409 Conflict", "{\"error\":\"busy\"}");
        return true;
    }
    if (!s_hooks->enter_restart()) {
        atomic_store(&s_restarting, false);
        json(h, "409 Conflict", "{\"error\":\"busy\"}");
        return true;
    }
    if (!printer_fw_claim_wipe()) {
        s_hooks->leave_restart();
        atomic_store(&s_restarting, false);
        json(h, "409 Conflict", "{\"error\":\"busy\"}");
        return true;
    }
    if (!recovery_factory_trigger(clear_pfw[0] == '1')) {
        printer_fw_release_wipe();
        s_hooks->leave_restart();
        atomic_store(&s_restarting, false);
        json(h, "503 Service Unavailable", "{\"error\":\"unavailable\"}");
        return true;
    }
    admin_logout(airprint_http_admin_session(h));
    rotate_csrf();
    airprint_http_close_after_response(h);
    admin_reply(h, NULL);
    return true;
}

bool management_http(airprint_http_t *h, const char *method, const char *path)
{
    if (s_hooks && admin_http(h, method, path)) return true;
    if (s_hooks && admin_state() != ADMIN_OPEN && admin_route(method, path)) {
        const char *type = airprint_http_content_type(h);
        if (!local_authority(h)) {
            airprint_http_close_after_response(h);
            json(h, "403 Forbidden", "{\"error\":\"invalid_host\"}");
            return true;
        }
        if (!admin_session_valid(airprint_http_admin_session(h))) {
            airprint_http_close_after_response(h);
            json(h, "401 Unauthorized", "{\"error\":\"admin_required\"}");
            return true;
        }
        // Cookie-authenticated writes must not accept browser-simple POSTs.
        if (!strcmp(method, "POST") && strcmp(type, SETTINGS_TYPE) &&
            strcmp(type, "application/json") && strcmp(type, "application/octet-stream")) {
            airprint_http_close_after_response(h);
            json(h, "415 Unsupported Media Type", "{\"error\":\"invalid_request\"}");
            return true;
        }
    }
    size_t n = strcspn(path, "?#");
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1];
    copy_csrf(csrf);
    if (path_eq(path, n, "/api/settings/recovery")) return recovery_http(h, method, csrf);
    if (path_eq(path, n, FACTORY_RESET_PATH)) return factory_reset_http(h, method, csrf);
    if (path_eq(path, n, HEALTH_PATH) && !strcmp(method, "GET")) {
        get_health(h);
        return true;
    }
    bool cups = path_eq(path, n, "/api/cups-print");
    bool cloud = path_eq(path, n, "/api/settings/cloud");
    bool drvpack = path_eq(path, n, DRIVER_PACK_PATH);
    bool usbip = path_eq(path, n, USBIP_PATH);
    if (path_eq(path, n, REBOOT_PATH)) {
        if (strcmp(method, "POST"))
            return false;
        // Require local Host and non-simple Content-Type (plus admin session when ADMIN_LOCKED).
        const char *type = airprint_http_content_type(h);
        if (!local_authority(h) ||
            (strcmp(type, SETTINGS_TYPE) && strcmp(type, "application/json"))) {
            airprint_http_close_after_response(h);
            json(h, "403 Forbidden", "{\"error\":\"invalid_request\"}");
            return true;
        }
        if (!s_hooks || atomic_exchange(&s_restarting, true)) {
            json(h, "409 Conflict", "{\"error\":\"busy\"}");
            return true;
        }
        if (!s_hooks->enter_restart()) {
            atomic_store(&s_restarting, false);
            json(h, "409 Conflict", "{\"error\":\"busy\"}");
            return true;
        }
        airprint_http_close_after_response(h);
        json(h, "202 Accepted", "{\"rebooting\":true}");
        s_hooks->restart();
        s_hooks->leave_restart();
        atomic_store(&s_restarting, false);
        return true;
    }
    bool network = path_eq(path, n, NETWORK_PATH);
    bool queues = path_eq(path, n, "/api/settings/printer-queues");
    bool quality = path_eq(path, n, PRINT_PATH);
    bool led = path_eq(path, n, LED_PATH);
    bool access = path_eq(path, n, ACCESS_PATH);
    bool hotspot = path_eq(path, n, HOTSPOT_PATH);
    if (!s_hooks || (!cups && !cloud && !drvpack && !usbip && !led && !quality && !network && !queues && !access && !hotspot)) return false;
    // Keep Host/CSRF and USB/IP setup restrictions even with administrator login.
    if (!local_authority(h)) {
        airprint_http_close_after_response(h);
        json(h, "403 Forbidden", "{\"error\":\"invalid_host\"}");
        return true;
    }
    if (cups) return cloud_cups_http(h, method);
    if (cloud) return cloud_http(h, method, path, csrf);
    if (drvpack) return cloud_driver_pack_http(h, method, path);
    if (!strcmp(method, "GET")) {
        if (usbip) get_usbip(h);
        else if (quality) get_print_quality(h);
        else if (led) get_led(h);
        else if (hotspot) get_hotspot(h);
        else if (network) get_network(h);
        else if (queues) printer_queues_list(h, admin_state() == ADMIN_OPEN || admin_session_valid(airprint_http_admin_session(h)) ? csrf : "");
        else get_access(h);
    } else if (!strcmp(method, "POST")) {
        if (access && s_hooks->access_setup_only) {
            // In dedicated USB/IP mode the LAN allowlist is read-only; changing
            // it requires connecting directly to the physical setup hotspot.
            airprint_http_close_after_response(h);
            json(h, "403 Forbidden", "{\"error\":\"access_setup_only\"}");
            return true;
        }
        int64_t len = airprint_http_body_length(h);
        if (strcmp(airprint_http_content_type(h), SETTINGS_TYPE) || len <= 0 ||
            len > (usbip || led || quality ? 160 : hotspot ? WIFI_SETUP_AP_FORM_MAX : network ? WIFI_SETUP_FORM_MAX : queues ? PRINTER_QUEUE_FORM_MAX : ACCESS_FORM_MAX)) {
            airprint_http_close_after_response(h);
            json(h, "400 Bad Request", "{\"error\":\"invalid_request\"}");
            return true;
        }
        char *body = malloc((size_t)len);
        if (!body) {
            airprint_http_close_after_response(h);
            json(h, "503 Service Unavailable", "{\"error\":\"unavailable\"}");
            return true;
        }
        if (airprint_http_read_body(h, body, (size_t)len) != len) {
            airprint_http_close_after_response(h);
            json(h, "400 Bad Request", "{\"error\":\"invalid_request\"}");
        } else if (usbip) save_usbip(h, body, (size_t)len);
        else if (quality) save_print_quality(h, body, (size_t)len);
        else if (led) save_led(h, body, (size_t)len);
        else if (hotspot) save_hotspot(h, body, (size_t)len);
        else if (network) save_network(h, body, (size_t)len);
        else if (queues) {
            const char *error = printer_queues_update(h, body, (size_t)len, csrf);
            if (error) {
                char response[96];
                snprintf(response, sizeof(response), "{\"error\":\"%s\"}", error);
                json(h, "400 Bad Request", response);
            }
        } else save_access(h, body, (size_t)len);
        free(body);
    } else {
        airprint_http_send_ex(h, "405 Method Not Allowed", "application/json",
                              JSON_HEADERS "Allow: GET, POST\r\n", "{}", 2);
    }
    return true;
}
