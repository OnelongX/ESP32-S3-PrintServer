#include "wifi_setup_store.h"
#include <string.h>
#include "nvs.h"

#define NVS_NS "net_setup"
#define CONFIG_KEY "wifi_v2"
#define LEGACY_KEY "wifi_v1"
#define SETUP_KEY "setup_once"
#define AP_PASSWORD_KEY "ap_pass_v1"

esp_err_t wifi_setup_ap_load(char out[WIFI_SETUP_AP_PASSWORD_SIZE])
{
    wifi_setup_clear(out, WIFI_SETUP_AP_PASSWORD_SIZE);
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &nvs);
    if (err == ESP_OK) {
        size_t len = WIFI_SETUP_AP_PASSWORD_SIZE;
        err = nvs_get_str(nvs, AP_PASSWORD_KEY, out, &len);
        nvs_close(nvs);
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        const char initial[] = WIFI_SETUP_AP_DEFAULT_PASSWORD;
        memcpy(out, initial, sizeof(initial));
        return ESP_OK;
    }
    if (err == ESP_OK && wifi_setup_ap_password_valid(out))
        return ESP_OK;
    wifi_setup_clear(out, WIFI_SETUP_AP_PASSWORD_SIZE);
    return err == ESP_OK ? ESP_ERR_INVALID_STATE : err;
}

esp_err_t wifi_setup_ap_save(const char *password)
{
    if (!wifi_setup_ap_password_valid(password))
        return ESP_ERR_INVALID_ARG;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK)
        return err;
    err = nvs_set_str(nvs, AP_PASSWORD_KEY, password);
    if (err == ESP_OK)
        err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

bool wifi_setup_load(wifi_setup_config_t *out)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &nvs);
    if (err == ESP_OK) {
        size_t len = sizeof(*out);
        err = nvs_get_blob(nvs, CONFIG_KEY, out, &len);
        bool valid = err == ESP_OK && len == sizeof(*out) && wifi_setup_valid(&out->credentials) &&
                     wifi_setup_network_valid(&out->network);
        if (!valid) {
            wifi_setup_clear(out, sizeof(*out));
            len = sizeof(out->credentials);
            err = nvs_get_blob(nvs, LEGACY_KEY, &out->credentials, &len);
            valid = err == ESP_OK && len == sizeof(out->credentials) && wifi_setup_valid(&out->credentials);
        }
        nvs_close(nvs);
        if (valid) return true;
    }
    wifi_setup_clear(out, sizeof(*out));
    return false;
}

esp_err_t wifi_setup_save(const wifi_setup_config_t *cfg)
{
    if (!wifi_setup_valid(&cfg->credentials) || !wifi_setup_network_valid(&cfg->network))
        return ESP_ERR_INVALID_ARG;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK)
        return err;
    err = nvs_set_blob(nvs, CONFIG_KEY, cfg, sizeof(*cfg));
    if (err == ESP_OK)
        err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

esp_err_t wifi_setup_take_request(bool *requested)
{
    *requested = false;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK)
        return err;
    uint8_t want = 0;
    err = nvs_get_u8(nvs, SETUP_KEY, &want);
    if (err == ESP_ERR_NVS_NOT_FOUND)
        err = ESP_OK;
    else if (err == ESP_OK) {
        *requested = want == 1;
        err = nvs_erase_key(nvs, SETUP_KEY);
        if (err == ESP_OK)
            err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return err;
}

esp_err_t wifi_setup_request_next_boot(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK)
        return err;
    err = nvs_set_u8(nvs, SETUP_KEY, 1);
    if (err == ESP_OK)
        err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}
