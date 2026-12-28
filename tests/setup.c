#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "wifi_setup_form.h"

static wifi_setup_credentials_t cfg;
static bool parse(const char *s){
    memset(&cfg,0,sizeof cfg);
    return setup_form(s,strlen(s),&cfg);
}
int main(void){
    assert(parse("ssid=Lab+%26+%2B%25&password="));
    assert(!strcmp(cfg.ssid,"Lab & +%")&&!cfg.password[0]);
    assert(parse("password=1234%2B678&ssid=%E4%B8%AD%E6%96%87"));
    assert(!strcmp(cfg.password,"1234+678")&&strlen(cfg.ssid)==6);
    assert(parse("ssid=12345678901234567890123456789012&password=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
    assert(!parse("ssid=123456789012345678901234567890123&password="));
    assert(!parse("ssid=test&password=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg"));
    assert(!parse("ssid=x&ssid=y&password="));
    assert(!parse("ssid=x%00&password="));
    assert(!parse("ssid=x&password=7"));
    assert(!parse("ssid=x&password=&"));
    assert(!parse("ssid=x&password=%GG"));
    assert(!parse("ssid=&password="));
    assert(!parse("ssid=x"));
    puts("OnePrint setup form OK");
}
