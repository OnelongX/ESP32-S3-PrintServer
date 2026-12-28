#include "recovery.h"
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "recovery";
#define NS_SETUP "net_setup"
#define NS_CLOUD "cloud_v1"
#define NS_PFW_AUTO "printer_fw_auto"
#define NS_PFW_AUTH "printer_fw_auth"
#define NS_RECOVERY "recovery"
// GPIO0 (BOOT) cannot be used here: holding it through reset enters the ROM
// serial-download mode and the app never runs. The second button is a normal
// input pin and is safe to hold at power-on.
#define BOOT_GPIO CONFIG_PRINT_BUTTON2_GPIO
#define HOLD_MS 2500
#define CRASH_LIMIT 3

static void ensure_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
}

// Holding the second button (active low) through power-on is the deliberate
// recovery path. A short press, or a floating pin, must not trigger it.
static bool button_held(void)
{
#if CONFIG_PRINT_BUTTON2_GPIO >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BOOT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&io) != ESP_OK)
        return false;
    int64_t until = esp_timer_get_time() + HOLD_MS * 1000;
    while (esp_timer_get_time() < until) {
        if (gpio_get_level(BOOT_GPIO))
            return false;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
#else
    return false;
#endif
}

void recovery_clear_settings(void)
{
    ensure_nvs();
    nvs_handle_t h;
    // Deliberately preserve ap_pass_v1 (in net_setup) and lan_admin/password_v1
    // so physical recovery cannot strip hotspot or administrator protection.
    if (nvs_open(NS_SETUP, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "wifi_v2");
        nvs_erase_key(h, "wifi_v1");
        nvs_erase_key(h, "usbip_v1");
        nvs_erase_key(h, "print_dpi");
        nvs_erase_key(h, "prt_tgt_v1");
        nvs_erase_key(h, "scn_tgt_v1");
        nvs_erase_key(h, "prt_queues_v1");
        nvs_erase_key(h, "acl_v1");
        nvs_erase_key(h, "setup_once");
        uint8_t one = 1;
        nvs_set_u8(h, "setup_once", one); // next boot starts the setup hotspot
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("status_led", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "enabled");
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open("usbip", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "enabled");
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open(NS_PFW_AUTO, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open(NS_PFW_AUTH, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nvs_open(NS_CLOUD, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
}

void recovery_clear_crash_count(void)
{
    nvs_handle_t h;
    if (nvs_open(NS_RECOVERY, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "boots");
        nvs_commit(h);
        nvs_close(h);
    }
}

uint8_t recovery_note_boot(void)
{
    ensure_nvs();
    uint8_t boots = 0;
    nvs_handle_t h;
    if (nvs_open(NS_RECOVERY, NVS_READWRITE, &h) == ESP_OK) {
        nvs_get_u8(h, "boots", &boots);
        if (boots < 255)
            boots++;
        nvs_set_u8(h, "boots", boots);
        nvs_commit(h);
        nvs_close(h);
    }
    return boots;
}

bool recovery_due(uint8_t boots)
{
    return boots >= CRASH_LIMIT;
}

bool recovery_boot(void)
{
    ensure_nvs();
    uint8_t boots = recovery_note_boot();
    bool held = button_held();
    if (!held && !recovery_due(boots))
        return false;

    ESP_LOGW(TAG, "recovery mode (%s): clearing Wi-Fi, cloud and driver settings",
             held ? "second button held at power-on" : "repeated crashes");
    recovery_clear_settings();
    recovery_clear_crash_count();
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    return true;
}

void recovery_healthy(void)
{
    ensure_nvs();
    recovery_clear_crash_count();
}

static void recovery_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(300)); // let the HTTP response leave first
    ensure_nvs();
    recovery_clear_settings();
    recovery_clear_crash_count();
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
}

bool recovery_trigger(void)
{
    // Recovery erases NVS keys while flash cache is disabled, so its stack must reside in internal RAM.
    if (xTaskCreateWithCaps(recovery_task, "recovery", 4096, NULL, 5, NULL,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "cannot start the recovery task");
        return false;
    }
    return true;
}
