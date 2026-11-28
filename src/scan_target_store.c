#include "scan_target_store.h"

#include <string.h>

#include "nvs.h"

#define NVS_NS "net_setup"
#define TARGET_KEY "scn_tgt_v1"

void scan_target_store_load(scan_target_config_t *out)
{
    scan_target_defaults(out);
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &nvs);
    if (err != ESP_OK)
        return;
    scan_target_config_t stored;
    size_t len = sizeof(stored);
    err = nvs_get_blob(nvs, TARGET_KEY, &stored, &len);
    nvs_close(nvs);
    if (err == ESP_OK && len == sizeof(stored) && stored.version == SCAN_TARGET_VERSION) {
        stored.host[sizeof(stored.host) - 1] = 0;
        stored.root[sizeof(stored.root) - 1] = 0;
        if (scan_target_validate(&stored, false, NULL, 0))
            *out = stored;
    }
}

esp_err_t scan_target_store_save(const scan_target_config_t *cfg)
{
    if (!cfg || !scan_target_validate(cfg, false, NULL, 0))
        return ESP_ERR_INVALID_ARG;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK)
        return err;
    err = nvs_set_blob(nvs, TARGET_KEY, cfg, sizeof(*cfg));
    if (err == ESP_OK)
        err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}
