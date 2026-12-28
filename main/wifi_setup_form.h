#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char ssid[33];       // up to 32 octets, plus terminator
    char password[65];   // open, 8-63 ASCII bytes, or 64 hex digits
} wifi_setup_credentials_t;

bool wifi_setup_valid(const wifi_setup_credentials_t *cfg);
bool setup_form(const char *body, size_t len, wifi_setup_credentials_t *cfg);
void wifi_setup_clear(void *ptr, size_t n);
