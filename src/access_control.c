#include "access_control.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "access_neighbor.h"
#include "lwip/inet.h"
#include "nvs.h"
#include "wifi_setup_form.h"

#define ACCESS_NS "net_setup"
#define ACCESS_KEY "acl_v1"
#define ACCESS_FIELD_COUNT (1 + ACCESS_MAX_DEVICES * 4)

// Preserve existing entries without rewriting NVS on boot. Older firmware
// fails closed on the new address family instead of disabling an active ACL.
_Static_assert(sizeof(access_config_t) == 794, "ACL v1 persisted layout");
static access_config_t s_cfg;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

// Unspecified, multicast, loopback and broadcast are not device addresses.
// Normalize IPv4-mapped IPv6 both when storing a rule and for a socket peer.
static bool address_valid(access_address_t *a)
{
    static const uint8_t zero[16] = {0};
    static const uint8_t mapped[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255};
    static const uint8_t loopback[16] = {[15] = 1};
    if (a->family == 6 && !memcmp(a->bytes, mapped, sizeof(mapped))) {
        memmove(a->bytes, a->bytes + 12, 4);
        memset(a->bytes + 4, 0, 12);
        a->family = 4;
    }
    if (a->family == 4)
        return a->bytes[0] && a->bytes[0] != 127 && a->bytes[0] < 224 && !memcmp(a->bytes + 4, zero, 12);
    return a->family == 6 && a->bytes[0] != 255 && memcmp(a->bytes, zero, 16) && memcmp(a->bytes, loopback, 16);
}

// lwIP accepts abbreviated IPv4 and trailing text in some IP literals.
static bool parse_ipv4(const char *text, struct in_addr *out)
{
    char canonical[ACCESS_ADDRESS_SIZE];
    return inet_pton(AF_INET, text, out) == 1 &&
           inet_ntop(AF_INET, out, canonical, sizeof(canonical)) && !strcmp(text, canonical);
}

#if CONFIG_LWIP_IPV6
static bool ipv6_literal(const char *text)
{
    unsigned parts = 0;
    bool compressed = text[0] == ':' && text[1] == ':';
    if (compressed) text += 2;
    while (*text) {
        size_t n = strspn(text, "0123456789abcdefABCDEF");
        if (text[n] == '.') {
            struct in_addr v4;
            if (!parse_ipv4(text, &v4)) return false;
            parts += 2;
            break;
        }
        if (!n || n > 4) return false;
        ++parts;
        text += n;
        if (!*text) break;
        if (*text++ != ':') return false;
        if (*text == ':') {
            if (compressed) return false;
            compressed = true;
            ++text;
        } else if (!*text) return false;
    }
    return compressed ? parts < 8 : parts == 8;
}
#endif

bool access_address_parse(const char *text, access_address_t *out)
{
    access_address_t a = {0};
    struct in_addr ip4;
    if (!text || !out || strlen(text) >= ACCESS_ADDRESS_SIZE) return false;
    if (!strchr(text, ':') && parse_ipv4(text, &ip4)) {
        a.family = 4;
        memcpy(a.bytes, &ip4, 4);
    } else {
#if CONFIG_LWIP_IPV6
        struct in6_addr ip6;
        if (!ipv6_literal(text) || inet_pton(AF_INET6, text, &ip6) != 1) return false;
        a.family = 6;
        memcpy(a.bytes, &ip6, 16);
#else
        return false;
#endif
    }
    if (!address_valid(&a)) return false;
    *out = a;
    return true;
}

static bool access_address_peer(const struct sockaddr_storage *peer, access_address_t *out)
{
    access_address_t a = {0};
    if (!peer || !out) return false;
    if (peer->ss_family == AF_INET) {
        a.family = 4;
        memcpy(a.bytes, &((const struct sockaddr_in *)peer)->sin_addr, 4);
#if CONFIG_LWIP_IPV6
    } else if (peer->ss_family == AF_INET6) {
        a.family = 6;
        memcpy(a.bytes, &((const struct sockaddr_in6 *)peer)->sin6_addr, 16);
#endif
    } else return false;
    if (!address_valid(&a)) return false;
    *out = a;
    return true;
}

static int hex_digit(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool mac_parse(const char *text, access_address_t *out)
{
    if (strlen(text) != 17 || (text[2] != ':' && text[2] != '-')) return false;
    access_address_t a = {.family = ACCESS_MAC_FAMILY};
    for (unsigned i = 0; i < ACCESS_MAC_SIZE; ++i) {
        int hi = hex_digit(text[3*i]), lo = hex_digit(text[3*i+1]);
        if (hi < 0 || lo < 0 || (i < ACCESS_MAC_SIZE - 1 && text[3*i+2] != text[2])) return false;
        a.bytes[i] = (hi << 4) | lo;
    }
    if (!access_mac_valid(a.bytes)) return false;
    *out = a;
    return true;
}

bool access_address_text(const access_address_t *a, char out[ACCESS_ADDRESS_SIZE])
{
    const char *text = NULL;
    if (!a || !out) return false;
    if (a->family == ACCESS_MAC_FAMILY) {
        const uint8_t *b = a->bytes;
        snprintf(out, ACCESS_ADDRESS_SIZE, "%02X:%02X:%02X:%02X:%02X:%02X",
                 b[0], b[1], b[2], b[3], b[4], b[5]);
        return true;
    }
    if (a->family == 4) {
        struct in_addr ip;
        memcpy(&ip, a->bytes, sizeof(ip));
        text = inet_ntop(AF_INET, &ip, out, ACCESS_ADDRESS_SIZE);
#if CONFIG_LWIP_IPV6
    } else if (a->family == 6) {
        struct in6_addr ip;
        memcpy(&ip, a->bytes, sizeof(ip));
        text = inet_ntop(AF_INET6, &ip, out, ACCESS_ADDRESS_SIZE);
#endif
    }
    if (!text) out[0] = 0;
    return text != NULL;
}

static int access_control_find(const access_config_t *cfg, const access_address_t *address)
{
    if (!cfg || !address) return -1;
    for (int i = 0; i < cfg->count; ++i)
        if (!memcmp(&cfg->devices[i].address, address, sizeof(*address))) return i;
    return -1;
}

static bool access_name_valid(const char *name)
{
    if (!name) return false;
    size_t len = strnlen(name, ACCESS_NAME_MAX + 1);
    return len && len <= ACCESS_NAME_MAX && wifi_setup_name_valid(name);
}

static bool config_valid(const access_config_t *cfg)
{
    if (!cfg || cfg->enabled > 1 || cfg->count > ACCESS_MAX_DEVICES || (cfg->enabled && !cfg->count)) return false;
    for (int i = 0; i < cfg->count; ++i) {
        const access_device_t *d = &cfg->devices[i];
        access_address_t a = d->address;
        static const uint8_t padding[16 - ACCESS_MAC_SIZE] = {0};
        bool valid = a.family == ACCESS_MAC_FAMILY
            ? access_mac_valid(a.bytes) && !memcmp(a.bytes + ACCESS_MAC_SIZE, padding, sizeof(padding))
            : address_valid(&a) && !memcmp(&a, &d->address, sizeof(a));
        if (!valid ||
            !d->permissions || (d->permissions & ~(ACCESS_PRINT | ACCESS_SCAN)) ||
            !access_name_valid(d->name) || access_control_find(cfg, &a) != i) return false;
    }
    return true;
}

bool access_control_parse(const char *body, size_t len, const char *token, access_config_t *out)
{
    if (!out) return false;
    access_config_t cfg = {0};
    char enabled[2];
    struct {
        char ip[ACCESS_ADDRESS_SIZE], name[ACCESS_NAME_MAX + 1], print[2], scan[2];
    } rows[ACCESS_MAX_DEVICES];
    char keys[ACCESS_MAX_DEVICES][4][8];
    wifi_setup_field_t fields[ACCESS_FIELD_COUNT] = {{"enabled", enabled, sizeof(enabled)}};
    for (unsigned i = 0; i < ACCESS_MAX_DEVICES; ++i) {
        static const char *const prefixes[] = {"ip", "name", "print", "scan"};
        const wifi_setup_field_t row_fields[] = {
            {keys[i][0], rows[i].ip, sizeof(rows[i].ip)}, {keys[i][1], rows[i].name, sizeof(rows[i].name)},
            {keys[i][2], rows[i].print, sizeof(rows[i].print)}, {keys[i][3], rows[i].scan, sizeof(rows[i].scan)},
        };
        for (unsigned j = 0; j < 4; ++j)
            snprintf(keys[i][j], sizeof(keys[i][j]), "%s%u", prefixes[j], i);
        memcpy(&fields[1 + 4*i], row_fields, sizeof(row_fields));
    }
    if (!wifi_setup_parse_fields(body, len, ACCESS_FORM_MAX, token, fields, ACCESS_FIELD_COUNT) ||
        (strcmp(enabled, "0") && strcmp(enabled, "1"))) return false;
    cfg.enabled = enabled[0] == '1';
    for (unsigned i = 0; i < ACCESS_MAX_DEVICES; ++i) {
        if ((strcmp(rows[i].print, "0") && strcmp(rows[i].print, "1")) ||
            (strcmp(rows[i].scan, "0") && strcmp(rows[i].scan, "1"))) return false;
        unsigned permissions = (rows[i].print[0] == '1' ? ACCESS_PRINT : 0) |
                               (rows[i].scan[0] == '1' ? ACCESS_SCAN : 0);
        // Leave both fields empty and turn off both permissions to remove a row.
        if (!rows[i].ip[0] && !rows[i].name[0] && !permissions) continue;
        access_device_t *dev = &cfg.devices[cfg.count++];
        // Keep the old form key; canonical bytes prevent duplicate MAC rules.
        if ((!mac_parse(rows[i].ip, &dev->address) && !access_address_parse(rows[i].ip, &dev->address)) ||
            !access_name_valid(rows[i].name)) return false;
        memcpy(dev->name, rows[i].name, strlen(rows[i].name) + 1);
        dev->permissions = permissions;
    }
    if (!config_valid(&cfg)) return false;
    *out = cfg;
    return true;
}

esp_err_t access_control_init(void)
{
    access_config_t cfg = {0};
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(ACCESS_NS, NVS_READONLY, &nvs);
    if (err == ESP_OK) {
        size_t len = sizeof(cfg);
        err = nvs_get_blob(nvs, ACCESS_KEY, &cfg, &len);
        nvs_close(nvs);
        if (err == ESP_OK && (len != sizeof(cfg) || !config_valid(&cfg))) err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK) s_cfg = cfg;
    else if (err == ESP_ERR_NVS_NOT_FOUND) s_cfg = (access_config_t){0};
    else s_cfg = (access_config_t){.enabled = 1};
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

void access_control_get(access_config_t *out)
{
    pthread_mutex_lock(&s_lock);
    *out = s_cfg;
    pthread_mutex_unlock(&s_lock);
}

esp_err_t access_control_save(const access_config_t *cfg)
{
    if (!config_valid(cfg)) return ESP_ERR_INVALID_ARG;
    pthread_mutex_lock(&s_lock);
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(ACCESS_NS, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_blob(nvs, ACCESS_KEY, cfg, sizeof(*cfg));
        if (err == ESP_OK) err = nvs_commit(nvs);
        nvs_close(nvs);
        if (err == ESP_OK) s_cfg = *cfg;
    }
    pthread_mutex_unlock(&s_lock);
    return err;
}

bool access_peer_mac(const struct sockaddr_storage *peer, const struct sockaddr_storage *local,
                     access_address_t *out)
{
    access_address_t remote, source, mac = {.family = ACCESS_MAC_FAMILY};
    uint32_t peer_scope = 0, local_scope = 0;
    if (!access_address_peer(peer, &remote) || !access_address_peer(local, &source) ||
        remote.family != source.family) return false;
#if CONFIG_LWIP_IPV6
    if (remote.family == 6) {
        peer_scope = ((const struct sockaddr_in6 *)peer)->sin6_scope_id;
        local_scope = ((const struct sockaddr_in6 *)local)->sin6_scope_id;
    }
#endif
    if (!access_neighbor_mac(&remote, &source, peer_scope, local_scope, mac.bytes)) return false;
    *out = mac;
    return true;
}

static bool rule_allows(const access_address_t *address, uint8_t permission)
{
    int index = access_control_find(&s_cfg, address);
    return index >= 0 && (s_cfg.devices[index].permissions & permission) == permission;
}

static bool access_allows(const struct sockaddr_storage *peer, const struct sockaddr_storage *local,
                          uint8_t permission, bool require_enabled)
{
    access_address_t address;
    bool ip_ok = access_address_peer(peer, &address);
    pthread_mutex_lock(&s_lock);
    bool allowed = s_cfg.enabled ? ip_ok && rule_allows(&address, permission) : !require_enabled;
    bool need_mac = false;
    for (unsigned i = 0; s_cfg.enabled && ip_ok && !allowed && local && i < s_cfg.count; ++i) {
        const access_device_t *d = &s_cfg.devices[i];
        if (d->address.family == ACCESS_MAC_FAMILY && (d->permissions & permission) == permission) {
            need_mac = true;
            break;
        }
    }
    pthread_mutex_unlock(&s_lock);
    if (!need_mac) return allowed;

    // Recheck the live ACL after lookup; never hold the ACL mutex while
    // waiting for the TCP/IP core to read its neighbor tables.
    access_address_t mac;
    bool resolved = access_peer_mac(peer, local, &mac);
    pthread_mutex_lock(&s_lock);
    allowed = s_cfg.enabled ? rule_allows(&address, permission) ||
                             (resolved && rule_allows(&mac, permission)) : !require_enabled;
    pthread_mutex_unlock(&s_lock);
    return allowed;
}

bool access_control_allows(const struct sockaddr_storage *peer, const struct sockaddr_storage *local,
                           uint8_t permission)
{
    return access_allows(peer, local, permission, false);
}

bool access_control_allows_usbip(const struct sockaddr_storage *peer, const struct sockaddr_storage *local)
{
    // USB/IP follows the same policy as local printing: when the ACL is
    // disabled, an on-link peer is allowed; when enabled, only matching rules.
    return access_allows(peer, local, ACCESS_PRINT | ACCESS_SCAN, false);
}

bool access_control_http(void *ctx, airprint_http_t *h, const char *method, const char *path, bool ipp)
{
    (void)ctx;
    (void)method;
    size_t plen = strcspn(path, "?#");
    const bool scan = !strncmp(path, "/eSCL/", 6) ||
                      (plen >= 5 && !memcmp(path, "/scan", 5) && (plen == 5 || path[5] == '/'));
    ipp = ipp || (plen == 15 && !memcmp(path, "/api/cups-print", 15));
    if (!ipp && !scan) return true;
    struct sockaddr_storage peer, local;
    bool has_peer = airprint_http_peer_sockaddr(h, &peer);
    bool has_local = has_peer && airprint_http_local_sockaddr(h, &local);
    return access_control_allows(has_peer ? &peer : NULL, has_local ? &local : NULL,
                                 ipp ? ACCESS_PRINT : ACCESS_SCAN);
}

int access_control_status_json(void *ctx, char *buf, size_t n)
{
    (void)ctx;
    pthread_mutex_lock(&s_lock);
    bool enabled = s_cfg.enabled;
    unsigned count = s_cfg.count;
    pthread_mutex_unlock(&s_lock);
    int p = snprintf(buf, n, "{\"enabled\":%s,\"count\":%u}", enabled ? "true" : "false", count);
    return p < 0 || (size_t)p >= n ? -1 : p;
}
