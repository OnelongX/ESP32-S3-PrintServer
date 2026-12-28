#pragma once
#include "airprint.h"
#include "wifi_setup_form.h"
#include "esp_err.h"

typedef struct {
    const char *default_hostname;
    bool access_setup_only;
    void (*read_setup_network)(wifi_setup_network_t *out);
    bool (*read_network)(wifi_setup_network_t *out);
    esp_err_t (*save_network)(const wifi_setup_network_t *cfg);
    bool (*enter_restart)(void);
    void (*leave_restart)(void);
    void (*restart)(void);
} management_hooks_t;

void management_init(const management_hooks_t *hooks);
bool management_restarting(void);
bool management_http(airprint_http_t *h, const char *method, const char *path);
bool management_local_authority(airprint_http_t *h);
void management_copy_csrf(char out[WIFI_SETUP_TOKEN_BYTES + 1]);

void management_note_worker_failure(void);
