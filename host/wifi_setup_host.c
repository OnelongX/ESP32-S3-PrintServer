#include "wifi_setup_form.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define TOKEN "0123456789abcdef0123456789abcdef"
#define AUTH "&token=" TOKEN

static void check(const char *body, const char *ssid, const char *pass)
{
    wifi_setup_credentials_t cfg;
    memset(&cfg, 0x5a, sizeof(cfg));
    assert(wifi_setup_parse(body, strlen(body), TOKEN, &cfg) == (ssid != NULL));
    if (ssid) {
        assert(!strcmp(cfg.ssid, ssid));
        assert(!strcmp(cfg.password, pass));
    } else {
        const unsigned char *p = (const unsigned char *)&cfg;
        for (size_t i = 0; i < sizeof(cfg); ++i)
            assert(p[i] == 0x5a);
    }
}

static void check_ap(const char *body, const char *expected)
{
    wifi_setup_ap_change_t result;
    memset(&result, 0x5a, sizeof(result));
    assert(wifi_setup_ap_parse(body, strlen(body), TOKEN, &result) == (expected != NULL));
    if (expected) {
        assert(!strcmp(result.current, WIFI_SETUP_AP_DEFAULT_PASSWORD));
        assert(!strcmp(result.replacement, expected));
    } else {
        const unsigned char *p = (const unsigned char *)&result;
        for (size_t i = 0; i < sizeof(result); ++i)
            assert(p[i] == 0x5a);
    }
}

static void check_ap_form(void)
{
    #define AP "current=" WIFI_SETUP_AP_DEFAULT_PASSWORD "&replacement="
    check_ap(AP "secret%26a%2B&confirm=secret%26a%2B" AUTH, "secret&a+");
    check_ap(AP "12345678&confirm=12345678" AUTH, "12345678");
    check_ap(AP "1234567&confirm=1234567" AUTH, NULL);
    check_ap(AP "12345678&confirm=87654321" AUTH, NULL);
    check_ap(AP "12345678&confirm=12345678", NULL);
    check_ap(AP "12345678&confirm=12345678&token=" TOKEN "a", NULL);
    check_ap(AP "12345678&confirm=12345678" AUTH "&current=12345678", NULL);
    check_ap(AP "12345678%00&confirm=12345678" AUTH, NULL);
    check_ap(AP "12345678%0A&confirm=12345678%0A" AUTH, NULL);
    check_ap(AP "12345678%E5%AE%B6&confirm=12345678%E5%AE%B6" AUTH, NULL);
    check_ap(AP TOKEN TOKEN "&confirm=" TOKEN TOKEN AUTH, NULL);
    char encoded[3 * 63 + 1], decoded[64], form[WIFI_SETUP_AP_FORM_MAX];
    memset(decoded, '&', 63);
    decoded[63] = 0;
    for (size_t i = 0; i < 63; ++i) memcpy(encoded + 3*i, "%26", 3);
    encoded[3 * 63] = 0;
    snprintf(form, sizeof(form), AP "%s&confirm=%s" AUTH, encoded, encoded);
    check_ap(form, decoded);
    #undef AP
}

int main(void)
{
    check("ssid=Open&password=" AUTH, "Open", "");
    check("password=pass%26a%3D%2B&token=" TOKEN "&ssid=+%E5%AE%B6+2.4G+", " \xe5\xae\xb6 2.4G ", "pass&a=+");
    check("ssid=01234567890123456789012345678901&password=" TOKEN TOKEN AUTH,
          "01234567890123456789012345678901", TOKEN TOKEN);
    check("ssid=012345678901234567890123456789012&password=" AUTH, NULL, NULL);
    check("ssid=&password=" AUTH, NULL, NULL);
    check("ssid=Open&password=1234567" AUTH, NULL, NULL);
    check("ssid=Open&password=" TOKEN TOKEN "0" AUTH, NULL, NULL);
    check("ssid=Open&password=" TOKEN TOKEN "&token=0123456789abcdef0123456789abcdee", NULL, NULL);
    check("ssid=Open&password=z123456789abcdef" TOKEN "0123456789abcdef" AUTH, NULL, NULL);
    check("ssid=Open&password=%E5%AE%B6longer" AUTH, NULL, NULL);
    check("ssid=name%00suffix&password=password" AUTH, NULL, NULL);
    check("ssid=name%0A&password=password" AUTH, NULL, NULL);
    check("ssid=name%ZZ&password=password" AUTH, NULL, NULL);
    check("ssid=name&password=password%" AUTH, NULL, NULL);
    check("ssid=name&password=password", NULL, NULL);
    check("ssid=name&password=password&token=short", NULL, NULL);
    check("ssid=name&ssid=another&password=" AUTH, NULL, NULL);
    check("ssid=name&password=" AUTH AUTH, NULL, NULL);
    check("ssid=name&password=" AUTH "&", NULL, NULL);
    check("ssid=name&password=" AUTH "&unexpected=x", NULL, NULL);
    char too_big[WIFI_SETUP_FORM_MAX + 2];
    memset(too_big, 'x', sizeof(too_big));
    too_big[sizeof(too_big) - 1] = 0;
    check(too_big, NULL, NULL);
    check_ap_form();
    puts("Wi-Fi setup and hotspot management forms passed");
    return 0;
}
