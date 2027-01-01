#pragma once
#include <stdbool.h>
#include <stddef.h>

#define WIFI_SETUP_TOKEN_BYTES 32
#define WIFI_SETUP_FORM_MAX 768
#define WIFI_SETUP_AP_FORM_MAX 768
#define WIFI_SETUP_AP_PASSWORD_SIZE 64  // 8-63 printable ASCII characters + NUL
#define WIFI_SETUP_AP_DEFAULT_PASSWORD ""
#define WIFI_SETUP_IP "192.168.4.1"
#define WIFI_SETUP_HOST_MAX 32
#define WIFI_SETUP_NAME_MAX 63
#define WIFI_SETUP_IPV4_SIZE 16

typedef struct {
    char ssid[33];       // up to 32 octets, plus terminator
    char password[65];   // open, 8-63 ASCII bytes, or 64 hex digits
} wifi_setup_credentials_t;

// Persisted in NVS. Keep this wire layout stable and zero initialize it.
typedef struct {
    char static_ip; // 0 = DHCP; 1 = static IPv4
    char ip[WIFI_SETUP_IPV4_SIZE], mask[WIFI_SETUP_IPV4_SIZE];
    char gateway[WIFI_SETUP_IPV4_SIZE], dns[WIFI_SETUP_IPV4_SIZE];
    char hostname[WIFI_SETUP_HOST_MAX + 1];
    char name[WIFI_SETUP_NAME_MAX + 1];
} wifi_setup_network_t;

typedef struct {
    wifi_setup_credentials_t credentials;
    wifi_setup_network_t network;
} wifi_setup_config_t;

typedef struct {
    char current[WIFI_SETUP_AP_PASSWORD_SIZE];
    char replacement[WIFI_SETUP_AP_PASSWORD_SIZE];
} wifi_setup_ap_change_t;

bool wifi_setup_ap_password_valid(const char *password);
// Empty means an intentionally open setup hotspot. A non-empty value must be
// an 8-63 character printable ASCII WPA2 password.
bool wifi_setup_ap_setting_valid(const char *password);
bool wifi_setup_ap_parse(const char *body, size_t len, const char *token, wifi_setup_ap_change_t *out);
bool wifi_setup_valid(const wifi_setup_credentials_t *cfg);
bool wifi_setup_name_valid(const char *name);
bool wifi_setup_network_valid(const wifi_setup_network_t *cfg);
// Strict application/x-www-form-urlencoded parser; never modifies out on error.
bool wifi_setup_parse(const char *body, size_t len, const char *token, wifi_setup_config_t *out);
bool wifi_setup_network_parse(const char *body, size_t len, const char *token, wifi_setup_network_t *out);
typedef struct {
    const char *name;
    char *dst;
    size_t cap;
} wifi_setup_field_t;

// Parse an exact set of named form fields plus the portal token (up to 62 fields).
bool wifi_setup_parse_fields(const char *body, size_t len, size_t max, const char *token,
                             const wifi_setup_field_t *fields, size_t count);
void wifi_setup_clear(void *ptr, size_t n);

// Only automatic home navigation. An explicit workbench link stays usable offline.
#define WIFI_WORKBENCH_PATH "/?workbench=1"
const char *wifi_setup_home_redirect(const char *method, const char *path,
                                     bool active, bool saved, bool connecting);

bool setup_form(const char *body,size_t len,wifi_setup_credentials_t *cfg);
