#include "wifi_setup_form.h"
#include <stdint.h>
#include <string.h>

void wifi_setup_clear(void *ptr, size_t n)
{
    volatile unsigned char *p = ptr;
    while (n--)
        *p++ = 0;
}

static int hex(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool wifi_setup_valid(const wifi_setup_credentials_t *cfg)
{
    const char *ssid_end = memchr(cfg->ssid, 0, sizeof(cfg->ssid));
    const char *pass_end = memchr(cfg->password, 0, sizeof(cfg->password));
    if (!ssid_end || ssid_end == cfg->ssid || !pass_end)
        return false;
    for (const unsigned char *s = (const unsigned char *)cfg->ssid; *s; ++s)
        if (*s < 0x20 || *s == 0x7f)
            return false;
    const size_t len = (size_t)(pass_end - cfg->password);
    if (len && len < 8)
        return false;
    for (const unsigned char *p = (const unsigned char *)cfg->password; *p; ++p)
        if (len == 64 ? hex(*p) < 0 : (*p < 0x20 || *p > 0x7e))
            return false;
    return true;
}

static bool ascii_alnum(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool hostname_valid(const char *s)
{
    if (!*s) return true; // use firmware default
    if (!ascii_alnum(*s)) return false;
    for (; *s; ++s)
        if (!ascii_alnum(*s) && (*s != '-' || !s[1])) return false;
    return true;
}

// DNS-SD instance labels are UTF-8 and limited in bytes, not characters.
bool wifi_setup_name_valid(const char *name)
{
    if (!*name) return true;
    if (*name == ' ' || name[strlen(name) - 1] == ' ') return false;
    const unsigned char *p = (const unsigned char *)name;
    while (*p) {
        unsigned c = *p++, n = 0, min = 0;
        if (c >= 0xc2 && c <= 0xdf) { c &= 0x1f; n = 1; min = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { c &= 0xf; n = 2; min = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { c &= 7; n = 3; min = 0x10000; }
        else if (c >= 0x80) return false;
        while (n--) {
            if ((*p & 0xc0) != 0x80) return false;
            c = (c << 6) | (*p++ & 0x3f);
        }
        if (c < min || c < 32 || (c >= 127 && c <= 159) || (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff)
            return false;
    }
    return true;
}

// Strict dotted decimal. No octal, zero padding, shorthand or extra text.
static bool ipv4(const char *s, uint32_t *out)
{
    uint32_t ip = 0;
    for (int i = 0; i < 4; ++i) {
        if (*s < '0' || *s > '9') return false;
        unsigned part = *s++ - '0';
        if (!part && *s >= '0' && *s <= '9') return false;
        while (*s >= '0' && *s <= '9') {
            part = part * 10 + (*s++ - '0');
            if (part > 255) return false;
        }
        ip = (ip << 8) | part;
        if (*s++ != (i == 3 ? '\0' : '.')) return false;
    }
    *out = ip;
    return true;
}

static bool unicast(uint32_t ip)
{
    unsigned first = ip >> 24;
    return first > 0 && first < 224 && first != 127;
}

bool wifi_setup_network_valid(const wifi_setup_network_t *cfg)
{
    if (!memchr(cfg->hostname, 0, sizeof(cfg->hostname)) || !hostname_valid(cfg->hostname) ||
        !memchr(cfg->name, 0, sizeof(cfg->name)) || !wifi_setup_name_valid(cfg->name)) return false;
    if (!cfg->static_ip) return !cfg->ip[0] && !cfg->mask[0] && !cfg->gateway[0] && !cfg->dns[0];
    if (cfg->static_ip != 1 || !memchr(cfg->ip, 0, sizeof(cfg->ip)) || !memchr(cfg->mask, 0, sizeof(cfg->mask)) ||
        !memchr(cfg->gateway, 0, sizeof(cfg->gateway)) || !memchr(cfg->dns, 0, sizeof(cfg->dns))) return false;
    uint32_t ip, mask, gateway, dns;
    if (!ipv4(cfg->ip, &ip) || !unicast(ip) || !strcmp(cfg->ip, WIFI_SETUP_IP) ||
        !ipv4(cfg->mask, &mask) || !ipv4(cfg->gateway, &gateway) || !unicast(gateway) || ip == gateway ||
        (*cfg->dns && (!ipv4(cfg->dns, &dns) || !unicast(dns)))) return false;
    uint32_t host = ~mask;
    if (!mask || host < 3 || (host & (host + 1)) || (ip & mask) != (gateway & mask)) return false;
    uint32_t device = ip & host, router = gateway & host;
    return device && device != host && router && router != host;
}

static bool decode(char *dst, size_t size, const char *p, const char *end)
{
    size_t n = 0;
    while (p < end) {
        unsigned char c = (unsigned char)*p++;
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            if (end - p < 2)
                return false;
            int hi = hex((unsigned char)p[0]), lo = hex((unsigned char)p[1]);
            if (hi < 0 || lo < 0)
                return false;
            c = (unsigned char)(hi * 16 + lo);
            p += 2;
        }
        if (!c || n >= size - 1)
            return false;
        dst[n++] = (char)c;
    }
    dst[n] = 0;
    return true;
}

bool wifi_setup_parse_fields(const char *body, size_t len, size_t max, const char *token,
                             const wifi_setup_field_t *fields, size_t count)
{
    if (count > 62 || !body || !token || strlen(token) != WIFI_SETUP_TOKEN_BYTES || !len || len > max || body[len - 1] == '&')
        return false;
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1] = {0};
    uint64_t seen = 0;
    const uint64_t token_bit = UINT64_C(1) << count;
    const char *limit = body + len;
    for (const char *p = body; p < limit;) {
        const char *end = memchr(p, '&', (size_t)(limit - p));
        if (!end) end = limit;
        const char *equal = memchr(p, '=', (size_t)(end - p));
        if (!equal) return false;
        size_t name_len = (size_t)(equal - p);
        uint64_t bit = token_bit;
        char *dst = csrf;
        size_t cap = sizeof(csrf);
        if (name_len != 5 || memcmp(p, "token", 5)) {
            size_t i = 0;
            while (i < count && (strlen(fields[i].name) != name_len || memcmp(p, fields[i].name, name_len)))
                ++i;
            if (i == count) return false;
            bit = UINT64_C(1) << i;
            dst = fields[i].dst;
            cap = fields[i].cap;
        }
        if ((seen & bit) || !decode(dst, cap, equal + 1, end))
            return false;
        seen |= bit;
        p = end == limit ? end : end + 1;
    }
    unsigned diff = 0;
    for (size_t i = 0; i < WIFI_SETUP_TOKEN_BYTES; ++i)
        diff |= (unsigned char)csrf[i] ^ (unsigned char)token[i];
    return seen == (token_bit << 1) - 1 && diff == 0;
}

// The advanced field group must be complete. The old router form without
// that group still works and selects DHCP and the firmware's default names.
#define NET_FIELDS(n, m) \
    {"mode", (m), sizeof(m)}, {"ip", (n).ip, sizeof((n).ip)}, {"mask", (n).mask, sizeof((n).mask)}, \
    {"gateway", (n).gateway, sizeof((n).gateway)}, {"dns", (n).dns, sizeof((n).dns)}, \
    {"hostname", (n).hostname, sizeof((n).hostname)}, {"name", (n).name, sizeof((n).name)}

static bool finish_network(wifi_setup_network_t *n, const char *mode)
{
    if (!strcmp(mode, "static")) n->static_ip = 1;
    else if (!strcmp(mode, "dhcp")) {
        memset(n->ip, 0, sizeof(n->ip));
        memset(n->mask, 0, sizeof(n->mask));
        memset(n->gateway, 0, sizeof(n->gateway));
        memset(n->dns, 0, sizeof(n->dns));
    } else return false;
    return wifi_setup_network_valid(n);
}

bool wifi_setup_parse(const char *body, size_t len, const char *token, wifi_setup_config_t *out)
{
    wifi_setup_config_t cfg = {0};
    char mode[7] = {0};
    const wifi_setup_field_t fields[] = {{"ssid", cfg.credentials.ssid, sizeof(cfg.credentials.ssid)},
                              {"password", cfg.credentials.password, sizeof(cfg.credentials.password)},
                              NET_FIELDS(cfg.network, mode)};
    bool ok = out && (wifi_setup_parse_fields(body, len, WIFI_SETUP_FORM_MAX, token, fields, sizeof(fields)/sizeof(*fields))
                            ? finish_network(&cfg.network, mode)
                            : wifi_setup_parse_fields(body, len, WIFI_SETUP_FORM_MAX, token, fields, 2)) &&
                wifi_setup_valid(&cfg.credentials);
    if (ok) *out = cfg;
    wifi_setup_clear(&cfg, sizeof(cfg));
    return ok;
}

bool wifi_setup_network_parse(const char *body, size_t len, const char *token, wifi_setup_network_t *out)
{
    wifi_setup_network_t cfg = {0};
    char mode[7] = {0};
    const wifi_setup_field_t fields[] = {NET_FIELDS(cfg, mode)};
    if (!out || !wifi_setup_parse_fields(body, len, WIFI_SETUP_FORM_MAX, token, fields, sizeof(fields)/sizeof(*fields)) ||
        !finish_network(&cfg, mode)) return false;
    *out = cfg;
    return true;
}
#undef NET_FIELDS

bool wifi_setup_ap_password_valid(const char *password)
{
    if (!password) return false;
    for (size_t i = 0; i < WIFI_SETUP_AP_PASSWORD_SIZE; ++i) {
        unsigned char c = (unsigned char)password[i];
        if (!c) return i >= 8;
        if (c < 0x20 || c > 0x7e) return false;
    }
    return false;
}

bool wifi_setup_ap_setting_valid(const char *password)
{
    return password && (!password[0] || wifi_setup_ap_password_valid(password));
}

bool wifi_setup_ap_parse(const char *body, size_t len, const char *token, wifi_setup_ap_change_t *out)
{
    wifi_setup_ap_change_t change = {0};
    char confirm[WIFI_SETUP_AP_PASSWORD_SIZE] = {0};
    wifi_setup_field_t fields[] = { {"current", change.current, sizeof(change.current)},
                         {"replacement", change.replacement, sizeof(change.replacement)},
                         {"confirm", confirm, sizeof(confirm)} };
    bool ok = out && wifi_setup_parse_fields(body, len, WIFI_SETUP_AP_FORM_MAX, token, fields, 3) &&
              (!change.current[0] || wifi_setup_ap_password_valid(change.current)) &&
              wifi_setup_ap_password_valid(change.replacement) &&
              !strcmp(change.replacement, confirm);
    if (ok) *out = change;
    wifi_setup_clear(&change, sizeof(change));
    wifi_setup_clear(confirm, sizeof(confirm));
    return ok;
}

const char *wifi_setup_home_redirect(const char *method, const char *path,
                                     bool active, bool saved, bool connecting)
{
    if (strcmp(method, "GET") && strcmp(method, "HEAD")) return NULL;
    if (!strcmp(path, WIFI_WORKBENCH_PATH)) return NULL;
    const char *setup = connecting ? "/setup/result" : "/setup";
    size_t len = strcspn(path, "?#");
    if ((len == 1 && path[0] == '/') ||
        (len == sizeof("/index.html") - 1 && !memcmp(path, "/index.html", len)))
        return active && !saved ? setup : NULL;

    // Captive-portal checks should reach the same page without an extra hop.
    static const char *const probes[] = {
        "/generate_204", "/gen_204", "/hotspot-detect.html", "/connecttest.txt",
        "/ncsi.txt", "/success.txt", "/canonical.html", "/mobile/status.php",
        "/fwlink", "/redirect", "/library/test/success.html", "/.well-known/captive-portal"
    };
    for (size_t i = 0; i < sizeof probes / sizeof probes[0]; ++i)
        if (len == strlen(probes[i]) && !memcmp(path, probes[i], len))
            return active && !saved ? setup : "/";
    return NULL;
}

// OnePrint's basic DHCP form over HTTP or a physical serial connection.
bool setup_form(const char *body, size_t len, wifi_setup_credentials_t *cfg)
{
    if (!len || body[len-1]=='&') return false;
    const char *end=body+len;
    unsigned seen=0;
    while (body<end) {
        const char *p=memchr(body,'&',end-body);
        if (!p) p=end;
        if (p-body>=5 && !memcmp(body,"ssid=",5) && !(seen&1)) {
            if (!decode(cfg->ssid,sizeof cfg->ssid,body+5,p)) return false;
            seen|=1;
        } else if (p-body>=9 && !memcmp(body,"password=",9) && !(seen&2)) {
            if (!decode(cfg->password,sizeof cfg->password,body+9,p)) return false;
            seen|=2;
        } else return false;
        body=p==end?p:p+1;
    }
    return seen==3 && wifi_setup_valid(cfg);
}
