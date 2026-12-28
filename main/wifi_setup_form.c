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
