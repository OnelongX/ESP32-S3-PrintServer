#include "wifi_setup_form.h"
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

typedef struct {
    const char *name;
    char *dst;
    size_t cap;
} field_t;

static bool parse_fields(const char *body, size_t len, size_t max, const char *token,
                         field_t *fields, size_t count)
{
    if (!body || !token || strlen(token) != WIFI_SETUP_TOKEN_BYTES || !len || len > max || body[len - 1] == '&')
        return false;
    char csrf[WIFI_SETUP_TOKEN_BYTES + 1] = {0};
    unsigned seen = 0;
    const unsigned token_bit = 1U << count;
    const char *limit = body + len;
    for (const char *p = body; p < limit;) {
        const char *end = memchr(p, '&', (size_t)(limit - p));
        if (!end) end = limit;
        const char *equal = memchr(p, '=', (size_t)(end - p));
        if (!equal) return false;
        size_t name_len = (size_t)(equal - p);
        unsigned bit = token_bit;
        char *dst = csrf;
        size_t cap = sizeof(csrf);
        if (name_len != 5 || memcmp(p, "token", 5)) {
            size_t i = 0;
            while (i < count && (strlen(fields[i].name) != name_len || memcmp(p, fields[i].name, name_len)))
                ++i;
            if (i == count) return false;
            bit = 1U << i;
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

bool wifi_setup_parse(const char *body, size_t len, const char *token, wifi_setup_credentials_t *out)
{
    wifi_setup_credentials_t cfg = {0};
    field_t fields[] = { {"ssid", cfg.ssid, sizeof(cfg.ssid)}, {"password", cfg.password, sizeof(cfg.password)} };
    bool ok = out && parse_fields(body, len, WIFI_SETUP_FORM_MAX, token, fields, 2) && wifi_setup_valid(&cfg);
    if (ok) *out = cfg;
    wifi_setup_clear(&cfg, sizeof(cfg));
    return ok;
}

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

bool wifi_setup_ap_parse(const char *body, size_t len, const char *token, wifi_setup_ap_change_t *out)
{
    wifi_setup_ap_change_t change = {0};
    char confirm[WIFI_SETUP_AP_PASSWORD_SIZE] = {0};
    field_t fields[] = { {"current", change.current, sizeof(change.current)},
                         {"replacement", change.replacement, sizeof(change.replacement)},
                         {"confirm", confirm, sizeof(confirm)} };
    bool ok = out && parse_fields(body, len, WIFI_SETUP_AP_FORM_MAX, token, fields, 3) &&
              wifi_setup_ap_password_valid(change.current) && wifi_setup_ap_password_valid(change.replacement) &&
              !strcmp(change.replacement, confirm);
    if (ok) *out = change;
    wifi_setup_clear(&change, sizeof(change));
    wifi_setup_clear(confirm, sizeof(confirm));
    return ok;
}
