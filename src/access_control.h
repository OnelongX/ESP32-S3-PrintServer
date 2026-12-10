#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#include "airprint.h"
#include "esp_err.h"

#define ACCESS_MAX_DEVICES 12
#define ACCESS_FORM_MAX 4096
#define ACCESS_NAME_MAX 47
#define ACCESS_ADDRESS_SIZE 46
#define ACCESS_MAC_FAMILY 48
#define ACCESS_MAC_SIZE 6
#define ACCESS_PRINT 1
#define ACCESS_SCAN 2

typedef struct {
    uint8_t family; // 4, 6 or ACCESS_MAC_FAMILY; persisted byte, not a socket constant
    uint8_t bytes[16];
} access_address_t;

typedef struct {
    access_address_t address;
    uint8_t permissions;
    char name[ACCESS_NAME_MAX + 1];
} access_device_t;

typedef struct {
    uint8_t enabled, count;
    access_device_t devices[ACCESS_MAX_DEVICES];
} access_config_t;

// Init before starting the portal or any job listeners. Saving a live ACL
// publishes the complete snapshot only after the persistent write succeeds.
esp_err_t access_control_init(void);
void access_control_get(access_config_t *out);
esp_err_t access_control_save(const access_config_t *cfg);
bool access_control_allows(const struct sockaddr_storage *peer, const struct sockaddr_storage *local,
                           uint8_t permission);
// When the optional whitelist is enabled, USB access requires one rule granting both permissions.
bool access_control_allows_usbip(const struct sockaddr_storage *peer, const struct sockaddr_storage *local);
bool access_peer_mac(const struct sockaddr_storage *peer, const struct sockaddr_storage *local,
                     access_address_t *out);
bool access_control_parse(const char *body, size_t len, const char *token, access_config_t *out);
// IP literals only, including for management Host validation.
bool access_address_parse(const char *text, access_address_t *out);
bool access_address_text(const access_address_t *address, char out[ACCESS_ADDRESS_SIZE]);
bool access_control_http(void *ctx, airprint_http_t *h, const char *method, const char *path, bool ipp);
int access_control_status_json(void *ctx, char *buf, size_t n);
