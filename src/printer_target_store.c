#include "printer_target_store.h"

#include <string.h>

#include "nvs.h"

#define NVS_NS "net_setup"
#define TARGET_KEY "prt_tgt_v1"

void printer_target_store_load(printer_target_config_t *out)
{
    printer_target_defaults(out);
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &nvs);
    if (err != ESP_OK)
        return;
    printer_target_config_t stored;
    size_t len = sizeof(stored);
    err = nvs_get_blob(nvs, TARGET_KEY, &stored, &len);
    nvs_close(nvs);
    if (err == ESP_OK && len == sizeof(stored) && stored.version == PRINTER_TARGET_VERSION) {
        stored.host[sizeof(stored.host) - 1] = 0;
        stored.driver_id[sizeof(stored.driver_id) - 1] = 0;
        if (printer_target_validate(&stored, false, NULL, 0))
            *out = stored;
    }
}

esp_err_t printer_target_store_save(const printer_target_config_t *cfg)
{
    if (!cfg || !printer_target_validate(cfg, false, NULL, 0))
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
