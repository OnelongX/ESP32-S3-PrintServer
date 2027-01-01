#include "recovery.h"
#include <stdatomic.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "printer_fw_store.h"
#include "sdkconfig.h"
#include "status_led.h"

static const char *TAG = "recovery";
static atomic_bool s_factory_active;
#define NS_SETUP "net_setup"
#define NS_CLOUD "cloud_v1"
#define NS_ONEPRINT "oneprint"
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

// Keep the hardware identity and cloud enrollment across a recoverable reset.
// The deviceRef and signing key are derived from or owned by the eFuse MAC.
// Erasing cloud_v1 wholesale used to regenerate the signing key on the next
// boot and made the server reject the same device with HTTP 409. A true factory
// reset still erases the whole NVS in recovery_factory_clear_nvs().
static void clear_cloud_runtime(void)
{
    static const char *const runtime_keys[] = {
        // Keep config, token and flags. They carry the cloud enrollment and
        // permissions needed to resume remote service after Wi-Fi is restored.
        "receipt", "pending", "profile", "opd_dev", "drvpack", "print_optin",
    };
    nvs_handle_t h;
    if (nvs_open(NS_CLOUD, NVS_READWRITE, &h) != ESP_OK)
        return;
    for (size_t i = 0; i < sizeof(runtime_keys) / sizeof(runtime_keys[0]); ++i)
        (void)nvs_erase_key(h, runtime_keys[i]);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "cloud runtime cleared; device signing identity preserved");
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
    // Preserve sign_p256 and sign_bound.  They are the device's durable cloud
    // identity.  Only volatile cloud settings and old task state are reset.
    clear_cloud_runtime();
    if (nvs_open(NS_ONEPRINT, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool recovery_factory_clear_nvs(void)
{
    esp_err_t deinit = nvs_flash_deinit();
    if (deinit != ESP_OK && deinit != ESP_ERR_NVS_NOT_INITIALIZED)
        ESP_LOGW(TAG, "nvs_flash_deinit: %s", esp_err_to_name(deinit));
    if (nvs_flash_erase() != ESP_OK)
        return false;
    return nvs_flash_init() == ESP_OK;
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

    ESP_LOGW(TAG, "recovery mode (%s): clearing Wi-Fi, cloud runtime and driver settings",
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

static void erase_coredump_partition(void)
{
    (void)esp_core_dump_image_erase();
    const esp_partition_t *cd = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, "coredump");
    if (cd && cd->size > 0 && (cd->size % 4096u) == 0)
        (void)esp_partition_erase_range(cd, 0, cd->size);
}

static bool print_buttons_held(void)
{
    bool held = false;
#if CONFIG_PRINT_BUTTON_GPIO >= 0
    if (gpio_get_level(CONFIG_PRINT_BUTTON_GPIO) == 0)
        held = true;
#endif
#if CONFIG_PRINT_BUTTON2_GPIO >= 0
    if (gpio_get_level(CONFIG_PRINT_BUTTON2_GPIO) == 0)
        held = true;
#endif
    return held;
}

// Holding GPIO0 (BOOT) across esp_restart() enters ROM serial-download mode,
// and holding GPIO4 re-triggers recovery_boot(). Wait until buttons are released.
static void wait_buttons_released(void)
{
    if (!print_buttons_held())
        return;
    ESP_LOGI(TAG, "factory reset complete: release button to restart");
    int64_t deadline = esp_timer_get_time() + 30LL * 1000 * 1000;
    int high_samples = 0;
    while (esp_timer_get_time() < deadline) {
        if (!print_buttons_held()) {
            if (++high_samples >= 3)
                return;
        } else {
            high_samples = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void factory_reset_task(void *arg)
{
    bool clear_pfw = (uintptr_t)arg != 0;
    vTaskDelay(pdMS_TO_TICKS(300)); // let the HTTP response leave first
    ESP_LOGW(TAG, "factory reset: wiping NVS, coredump%s",
             clear_pfw ? " and prn_fw" : " (keeping prn_fw)");
    if (!recovery_factory_clear_nvs())
        ESP_LOGE(TAG, "factory NVS erase failed");
    erase_coredump_partition();
    if (clear_pfw && !printer_fw_erase_claimed())
        ESP_LOGE(TAG, "prn_fw factory erase failed");
    wait_buttons_released();
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

bool recovery_factory_active(void)
{
    return atomic_load(&s_factory_active);
}

bool recovery_factory_trigger(bool clear_printer_fw)
{
    atomic_store(&s_factory_active, true);
    status_led_force_on();
    status_led_set(LED_IDENTIFY);
    // Factory reset erases NVS, coredump and optionally prn_fw while flash cache is disabled.
    if (xTaskCreateWithCaps(factory_reset_task, "factory_rst", 8192,
                            (void *)(uintptr_t)(clear_printer_fw ? 1u : 0u), 5, NULL,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
        atomic_store(&s_factory_active, false);
        ESP_LOGE(TAG, "cannot start the factory reset task");
        return false;
    }
    return true;
}
