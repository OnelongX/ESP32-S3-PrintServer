#include "management.h"

#include <arpa/inet.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "access_control.h"
#include "esp_random.h"
#include "events.h"
#include "printer_queues.h"

#define NETWORK_PATH "/api/settings/network"
#define ACCESS_PATH "/api/settings/access"
#define SETTINGS_TYPE "application/x-espprint-settings"
#define JSON_HEADERS "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"

static const management_hooks_t *s_hooks;
static char s_csrf[WIFI_SETUP_TOKEN_BYTES + 1];
static atomic_bool s_restarting;

void management_init(const management_hooks_t *hooks)
{
    unsigned char random[WIFI_SETUP_TOKEN_BYTES / 2];
    static const char hex[] = "0123456789abcdef";
    esp_fill_random(random, sizeof(random));
    for (size_t i = 0; i < sizeof(random); ++i) {
        s_csrf[i * 2] = hex[random[i] >> 4];
        s_csrf[i * 2 + 1] = hex[random[i] & 15];
    }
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

static void get_network(airprint_http_t *h)
{
    wifi_setup_network_t cfg;
    if (!s_hooks->read_network(&cfg)) {
        json(h, "503 Service Unavailable", "{\"error\":\"network_unavailable\"}");
        return;
    }
    char buf[640]; // Validated values are bounded; JSON at most doubles name bytes.
    size_t p = snprintf(buf, sizeof(buf), "{\"token\":\"%s\",\"mode\":\"%s\"",
                        s_csrf, cfg.static_ip ? "static" : "dhcp");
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
    size_t p = snprintf(buf, cap, "{\"token\":\"%s\",\"enabled\":%s,\"setupOnly\":%s,\"currentMac\":\"%s\",\"devices\":[",
                        s_csrf, cfg.enabled ? "true" : "false",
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
    access_config_t cfg;
    if (!access_control_parse(body, len, s_csrf, &cfg)) {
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
    wifi_setup_network_t cfg, current;
    if (!wifi_setup_network_parse(body, len, s_csrf, &cfg)) {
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
    if (!bracketed && s_hooks->read_network(&cfg)) {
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

bool management_http(airprint_http_t *h, const char *method, const char *path)
{
    bool network = !strcmp(path, NETWORK_PATH);
    bool queues = !strcmp(path, "/api/settings/printer-queues");
    if (!s_hooks || (!network && !queues && strcmp(path, ACCESS_PATH))) return false;
    // Future administrator authorization belongs here, on both reads and writes.
    // Without it, these routes are for trusted LANs only. The per-boot token
    // and non-simple media type prevent browser cross-origin form submissions.
    if (!local_authority(h)) {
        airprint_http_close_after_response(h);
        json(h, "403 Forbidden", "{\"error\":\"invalid_host\"}");
        return true;
    }
    if (!strcmp(method, "GET")) {
        if (network) get_network(h);
        else if (queues) printer_queues_list(h, s_csrf);
        else get_access(h);
    } else if (!strcmp(method, "POST")) {
        if (!network && !queues && s_hooks->access_setup_only) {
            // In USB/IP mode, the LAN management page offers no administrator
            // authentication. Only the physically entered setup AP may grant USB access.
            airprint_http_close_after_response(h);
            json(h, "403 Forbidden", "{\"error\":\"access_setup_only\"}");
            return true;
        }
        int64_t len = airprint_http_body_length(h);
        if (strcmp(airprint_http_content_type(h), SETTINGS_TYPE) || len <= 0 ||
            len > (network ? WIFI_SETUP_FORM_MAX : queues ? PRINTER_QUEUE_FORM_MAX : ACCESS_FORM_MAX)) {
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
        } else if (network) save_network(h, body, (size_t)len);
        else if (queues) {
            const char *error = printer_queues_update(h, body, (size_t)len, s_csrf);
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
