#undef NDEBUG
#include "wifi_setup_form.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define TOKEN "0123456789abcdef0123456789abcdef"
#define AUTH "&token=" TOKEN

static void check(const char *body, const char *ssid, const char *pass)
{
    wifi_setup_config_t cfg;
    memset(&cfg, 0x5a, sizeof(cfg));
    assert(wifi_setup_parse(body, strlen(body), TOKEN, &cfg) == (ssid != NULL));
    if (ssid) {
        assert(!strcmp(cfg.credentials.ssid, ssid));
        assert(!strcmp(cfg.credentials.password, pass));
        assert(!cfg.network.static_ip && !*cfg.network.name && !*cfg.network.hostname);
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

static void network(const char *body, bool valid, bool use_static)
{
    wifi_setup_network_t cfg;
    memset(&cfg, 0x5a, sizeof(cfg));
    assert(wifi_setup_network_parse(body, strlen(body), TOKEN, &cfg) == valid);
    if (valid) {
        assert(cfg.static_ip == use_static && wifi_setup_network_valid(&cfg));
        assert(!use_static || !strcmp(cfg.ip, "192.168.1.50"));
    } else {
        for (size_t i = 0; i < sizeof(cfg); ++i) assert(((const unsigned char *)&cfg)[i] == 0x5a);
    }
}

static void check_network(void)
{
    #define MODE "mode=static&ip="
    #define HOST "&hostname=print-Lab-2&name="
    #define GW "&gateway=192.168.1.1&dns=1.1.1.1"
    #define IP_MASK MODE "192.168.1.50&mask=255.255.255.0"
    #define NAME "%E5%AE%B6%E7%94%A8+7470D"
    network(IP_MASK GW HOST NAME AUTH, true, true);
    network(IP_MASK "&gateway=192.168.1.1&dns=" HOST NAME AUTH, true, true);
    network("mode=dhcp&ip=192.168.1.50&mask=255.255.255.0" GW HOST NAME AUTH, true, false);
    network("mode=dhcp&ip=&mask=&gateway=&dns=&hostname=&name=" AUTH, true, false);
    network(IP_MASK GW "&hostname=print.local&name=x" AUTH, false, false);
    network(IP_MASK GW "&hostname=-print&name=x" AUTH, false, false);
    network(IP_MASK GW "&hostname=print-&name=x" AUTH, false, false);
    network(IP_MASK GW HOST "bad%00name" AUTH, false, false);
    network(IP_MASK GW HOST "bad%0Dname" AUTH, false, false);
    network(IP_MASK GW HOST "%ED%A0%80" AUTH, false, false);
    network(IP_MASK GW HOST "%E5%AE" AUTH, false, false);
    network(IP_MASK GW HOST "+space" AUTH, false, false);
    network(IP_MASK GW HOST TOKEN TOKEN AUTH, false, false);
    network(IP_MASK GW HOST "ok" AUTH "&name=duplicated", false, false);
    network(IP_MASK GW HOST "ok&token=bad", false, false);
    network(IP_MASK "&gateway=192.168.2.1&dns=" HOST "ok" AUTH, false, false);
    network(IP_MASK "&gateway=192.168.1.50&dns=" HOST "ok" AUTH, false, false);
    network(IP_MASK "&gateway=192.168.1.1&dns=0.0.0.0" HOST "ok" AUTH, false, false);
    network(MODE "192.168.1.50&mask=255.0.255.0" GW HOST "ok" AUTH, false, false);
    network(MODE "192.168.1.50&mask=255.255.255.254" GW HOST "ok" AUTH, false, false);
    network(MODE "192.168.1.255&mask=255.255.255.0" GW HOST "ok" AUTH, false, false);
    network(MODE "192.168.1.0&mask=255.255.255.0" GW HOST "ok" AUTH, false, false);
    network(MODE "192.168.1.050&mask=255.255.255.0" GW HOST "ok" AUTH, false, false);
    network(MODE WIFI_SETUP_IP "&mask=255.255.255.0&gateway=192.168.4.2&dns=" HOST "ok" AUTH, false, false);
    wifi_setup_config_t full;
    const char *body = "ssid=WiFi&password=password&" IP_MASK GW HOST NAME AUTH;
    assert(wifi_setup_parse(body, strlen(body), TOKEN, &full));
    assert(full.network.static_ip && !strcmp(full.network.hostname, "print-Lab-2"));
    assert(!strcmp(full.network.name, "\xe5\xae\xb6\xe7\x94\xa8 7470D") && !strcmp(full.credentials.ssid, "WiFi"));
    check("ssid=WiFi&password=password&mode=dhcp" AUTH, NULL, NULL); // incomplete new field group
    #undef MODE
    #undef HOST
    #undef GW
    #undef IP_MASK
    #undef NAME
}

static void check_home_redirect(void)
{
    assert(!strcmp(wifi_setup_home_redirect("GET", "/", true, false, false), "/setup"));
    assert(!strcmp(wifi_setup_home_redirect("HEAD", "/index.html?t=1", true, false, false), "/setup"));
    assert(!strcmp(wifi_setup_home_redirect("GET", "/?t=1", true, false, true), "/setup/result"));
    assert(!strcmp(wifi_setup_home_redirect("GET", "/generate_204", true, false, false), "/setup"));
    assert(!strcmp(wifi_setup_home_redirect("GET", "/hotspot-detect.html", true, false, true), "/setup/result"));
    assert(!strcmp(wifi_setup_home_redirect("GET", "/generate_204", true, true, false), "/"));
    assert(!wifi_setup_home_redirect("GET", "/", false, false, false));
    assert(!wifi_setup_home_redirect("GET", "/", true, true, false));
    assert(!wifi_setup_home_redirect("POST", "/", true, false, false));
    const char *paths[] = {WIFI_WORKBENCH_PATH, "/setup", "/setup/result", "/update",
                           "/api/settings/network", "/assets/app.js", "/index.html.bak"};
    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; ++i)
        assert(!wifi_setup_home_redirect("GET", paths[i], true, false, false));
}

int main(void)
{
    check_home_redirect();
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
    check_network();
    puts("Wi-Fi setup, IPv4, discovery names and hotspot management forms passed");
    return 0;
}
