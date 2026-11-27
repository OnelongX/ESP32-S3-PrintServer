#pragma once
#include <stdbool.h>
#include <stddef.h>

#define WIFI_SETUP_TOKEN_BYTES 32
#define WIFI_SETUP_FORM_MAX 512
#define WIFI_SETUP_AP_FORM_MAX 768
#define WIFI_SETUP_AP_PASSWORD_SIZE 64  // 8-63 printable ASCII characters + NUL
#define WIFI_SETUP_AP_DEFAULT_PASSWORD "12345678"

typedef struct {
    char ssid[33];       // up to 32 octets, plus terminator
    char password[65];   // open, 8-63 ASCII bytes, or 64 hex digits
} wifi_setup_credentials_t;

typedef struct {
    char current[WIFI_SETUP_AP_PASSWORD_SIZE];
    char replacement[WIFI_SETUP_AP_PASSWORD_SIZE];
} wifi_setup_ap_change_t;

bool wifi_setup_ap_password_valid(const char *password);
bool wifi_setup_ap_parse(const char *body, size_t len, const char *token, wifi_setup_ap_change_t *out);
bool wifi_setup_valid(const wifi_setup_credentials_t *cfg);
// Strict application/x-www-form-urlencoded parser; never modifies out on error.
bool wifi_setup_parse(const char *body, size_t len, const char *token, wifi_setup_credentials_t *out);
void wifi_setup_clear(void *ptr, size_t n);
