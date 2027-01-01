// ESP32-S3 print server for the Canon PIXMA MG2500 series.
//
// LED: network, printer/scan activity, recent errors and OTA (see README).
// BOOT button (and a second one on GPIO4, the same): press = scan an A4 page
//      at 150 dpi (kept on the device: every open web page shows it and saves
//      it to its Files), double press = print an A4 colour test page (dry run
//      without a printer), hold 2 s while printing or scanning = cancel. While
//      the screen is off, a press only turns it on.
// User button (GPIO5): wired and debounced, but does nothing yet: a free
//      button for your own feature (on_user_button below).
// While idle, release BOOT after 3-6 s for OTA or 6-10 s for Wi-Fi setup;
// hold 10 s for full factory reset (white fast blink, release to restart).
// AirPrint: uses provisioned Wi-Fi and serves IPP on port 631; the web UI
//      is at http://<host>/ (port 80, and 631).
// Screen: an optional I2C OLED shows the IP address, the printer and what it
//      is doing (oled.h); it sleeps when nothing changes, a press wakes it.
// MODE=debug: also the remote log, crash dumps and firmware updates over
//      WiFi (debug.h, tools/remote.py).
#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_pthread.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "airprint_esp.h"
#include "airprint.h"
#include "debug.h"
#include "local_config.h"
#include "log_capture.h"
#include "management.h"
#include "oled.h"
#include "print_job.h"
#include "printer_fw_store.h"
#include "printer_target.h"
#include "raw9100.h"
#include "raw9100_config.h"
#include "recovery.h"
#include "scan_service.h"
#include "sdkconfig.h"
#include "status_led.h"
#include "usb_printer.h"
#include "usbip_server.h"
#include "wifi.h"
#include "web_ota.h"
#include "cloud_control.h"

// PlatformIO can reuse an older sdkconfig.esp32s3 after defaults change.
#if !defined(PRINTSERVER_QEMU_SELFTEST) && (!CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP || !CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC)
#error "N16R8 needs Wi-Fi/lwIP and TLS allocations in PSRAM. Regenerate sdkconfig from sdkconfig.defaults."
#endif

static const char *TAG = "main";

#define LONG_PRESS_MS 2000
#define OTA_PRESS_MS 3000
#define SETUP_PRESS_MS 6000
#define FACTORY_PRESS_MS 10000
#define DOUBLE_PRESS_MS 400     // a second press within this is a double press
static atomic_bool s_restart_requested;
static atomic_bool s_busy;           // local test page task running
static atomic_bool s_airprint_busy;  // IPP/scan job callback
static atomic_bool s_services_up;
static atomic_bool s_confirming;
static bool s_dedicated_usbip;  // Set once at boot, before starting any task.

// This task reads scanner and AirPrint status while selecting the RGB pattern.
// Those helpers take mutexes and have a deeper call chain than the button task.
// 3072 bytes overflowed on the real N16R8 after the device became online,
// causing a reboot and eventually recovery-mode Wi-Fi clearing.
#define LED_STATE_TASK_STACK 6144

static bool print_jobs_active(void)
{
    return s_busy || s_airprint_busy || airprint_jobs_pending() || usbip_active() ||
           (usb_printer_job_active() && !usb_scanner_active()) || net_printer_job_active();
}

static bool jobs_active(void)
{
    return print_jobs_active() || scan_service_active();
}

static bool device_maintenance_begin(void)
{
    // Block new exports first, then local jobs, then network jobs.
    if (!usbip_maintenance_begin()) return false;
    if (!usb_printer_maintenance_begin()) {
        usbip_maintenance_end();
        return false;
    }
    if (!net_printer_maintenance_begin()) {
        usb_printer_maintenance_end();
        usbip_maintenance_end();
        return false;
    }
    return true;
}

static void device_maintenance_end(void)
{
    net_printer_maintenance_end();
    usb_printer_maintenance_end();
    usbip_maintenance_end();
}

static bool services_healthy(void)
{
    return wifi_connected() && s_services_up && airprint_web_listening() && airprint_ipp_listening();
}

static void led_state_task(void *arg)
{
    for (;;) {
        if (atomic_load(&s_restart_requested)) esp_restart();
        bool web = airprint_web_listening();
        scan_info_t scan;
        if (web) scan_service_get_info(&scan);
        bool scan_failed = web && scan.ended_ago >= 0 && scan.ended_ago < 3 && !strcmp(scan.state, "failed");
        status_led_set(led_state_choose((led_inputs_t){
            .resetting = recovery_factory_active(),
            .updating = web_ota_busy() || s_confirming,
            .armed = web_ota_armed(),
            .scanning = usb_scanner_active() || (web && !strcmp(scan.state, "scanning")),
            .printing = print_jobs_active(),
            .error = status_led_recent_error() || scan_failed || (web && airprint_recent_failure(3)),
            .setup = wifi_setup_active(),
            .online = services_healthy(),
            .printer = print_job_printer_ready() || usbip_attached(),
        }));
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

static void on_printer(bool connected, const usb_printer_info_t *info)
{
    if (connected) {
        ESP_LOGI(TAG, "printer attached: %s %s", info->manufacturer, info->product);
        print_job_set_printer(info);
        scan_service_recalibrate();     // maybe powered off and on: calibrate again
    } else {
        print_job_clear_printer();
        printer_fw_on_disconnect();
    }
    airprint_esp_driver_changed();    // refresh Bonjour even when the model has not changed
}

static void on_airprint_job(bool printing)
{
    s_airprint_busy = printing;
}

static void print_task(void *arg)
{
    bool dry_run = (bool)(intptr_t)arg;
    print_stats_t st;
    esp_err_t err = print_job_test_page(dry_run, print_job_default_dpi(), &st);
    if (dry_run)
        ESP_LOGI(TAG, "dry run done: %lu bytes, crc32 %08lx, %lu ms (%s)", (unsigned long)st.bytes,
                 (unsigned long)st.crc32, (unsigned long)st.ms, esp_err_to_name(err));
    else
        ESP_LOGI(TAG, "print job finished: %s, %lu bytes in %lu ms", esp_err_to_name(err), (unsigned long)st.bytes,
                 (unsigned long)st.ms);
    if (err != ESP_OK)
        status_led_report_error();
    s_busy = false;
    if (dry_run)
        device_maintenance_end();
    vTaskDelete(NULL);
}

static void on_press(void)
{
    if (web_ota_busy()) return;
    if (scan_service_active()) {
        ESP_LOGI(TAG, "busy; hold BOOT for 2 s to cancel");
        return;
    }
    const char *why;
    if (scan_service_start_button(&why) == 0) {
        ESP_LOGI(TAG, "button: scanning; the web pages receive the scan");
        return;
    }
    ESP_LOGW(TAG, "button: cannot scan: %s", why);
    status_led_report_error();
}

static void on_double_press(void)
{
    if (web_ota_busy()) return;
    if (jobs_active()) {
        ESP_LOGI(TAG, "busy; hold BOOT for 2 s to cancel");
        return;
    }
    bool dry_run = !print_job_printer_ready();
    if (dry_run && (s_dedicated_usbip || !device_maintenance_begin())) return;
    if (dry_run)
        ESP_LOGI(TAG, "no printer attached: dry run (generate the job, discard it, log its CRC)");
    s_busy = true;
    // lower priority than the USB tasks; rendering is CPU heavy
    if (xTaskCreatePinnedToCore(print_task, "print", 8192, (void *)(intptr_t)dry_run, 4, NULL, 1) != pdPASS) {
        ESP_LOGE(TAG, "cannot start print task");
        status_led_report_error();
        s_busy = false;
        if (dry_run) device_maintenance_end();
    }
}

// The second button (GPIO5): free for whatever you want it to do. Called once
// per press (debounced), on the button task: start long work in a task of its
// own. The press has already turned the screen on.
static void on_user_button(void)
{
    ESP_LOGI(TAG, "user button (GPIO%d) pressed: no action assigned", CONFIG_USER_BUTTON_GPIO);
}

static void input_pullup(int pin)
{
    if (pin < 0)
        return;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
}

static bool is_down(int pin)
{
    return pin >= 0 && gpio_get_level(pin) == 0;   // active low
}

// 30 ms of the same level; true when the stable state changes
static bool debounce(bool down, bool *stable, int *same)
{
    if (down == *stable) {
        *same = 0;
        return false;
    }
    if (++*same < 3)
        return false;
    *stable = down;
    *same = 0;
    return true;
}

static void button_task(void *arg)
{
    input_pullup(CONFIG_PRINT_BUTTON_GPIO);
    input_pullup(CONFIG_PRINT_BUTTON2_GPIO);
    input_pullup(CONFIG_USER_BUTTON_GPIO);

    // the print buttons (BOOT and its twin): one button for the logic below
    bool down = false;
    int same = 0;
    TickType_t pressed_at = 0, released_at = 0;
    bool long_fired = false;
    bool factory_fired = false;
    bool setup_blocked = false;  // a cancellation press never enters Wi-Fi setup
    bool pending = false;       // a press waiting to see whether a second one follows
    bool waking = false;        // this press turned the screen on: it does nothing else
    // the user button
    bool user_down = false;
    int user_same = 0;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (debounce(is_down(CONFIG_PRINT_BUTTON_GPIO) || is_down(CONFIG_PRINT_BUTTON2_GPIO), &down, &same)) {
            if (down) {
                pressed_at = xTaskGetTickCount();
                long_fired = false;
                factory_fired = false;
                setup_blocked = web_ota_busy() || s_confirming;
                waking = oled_wake();
                if (waking)
                    pending = false;
            } else if (!waking && !setup_blocked && !web_ota_busy()) {
                TickType_t held = xTaskGetTickCount() - pressed_at;
                if (held >= pdMS_TO_TICKS(OTA_PRESS_MS)) {
                    pending = false;
                    if (!jobs_active()) {
                        if (held >= pdMS_TO_TICKS(SETUP_PRESS_MS)) {
                            // Reserve the same gate as OTA; a job or upload can't race the reboot.
                            if (device_maintenance_begin()) {
                                esp_err_t err = wifi_request_setup();
                                if (err == ESP_OK) {
                                    ESP_LOGI(TAG, "button: restarting into Wi-Fi setup");
                                    esp_restart();
                                }
                                device_maintenance_end();
                                if (err != ESP_ERR_INVALID_STATE)
                                    ESP_LOGW(TAG, "cannot request Wi-Fi setup: %s", esp_err_to_name(err));
                            }
                        } else if (!services_healthy() || !web_ota_arm()) {
                            ESP_LOGW(TAG, "OTA unavailable: device must be online and fully started");
                        }
                    }
                    continue;
                }
                if (long_fired || held >= pdMS_TO_TICKS(LONG_PRESS_MS)) continue;
                if (pending) {
                    pending = false;
                    on_double_press();
                } else {
                    pending = true;
                    released_at = xTaskGetTickCount();
                }
            }
        }
        if (pending && !down && xTaskGetTickCount() - released_at >= pdMS_TO_TICKS(DOUBLE_PRESS_MS)) {
            pending = false;
            on_press();
        }
        if (down && !long_fired && !waking && xTaskGetTickCount() - pressed_at >= pdMS_TO_TICKS(LONG_PRESS_MS)) {
            long_fired = true;
            pending = false;
            if (jobs_active() && !web_ota_busy()) {
                setup_blocked = true;
                ESP_LOGW(TAG, "cancel requested");
                if (usbip_active()) usbip_cancel();
                else usb_printer_cancel();
                net_printer_cancel();
                scan_service_cancel();
            }
        }
        if (down && !factory_fired && !setup_blocked && !s_confirming && !web_ota_busy() &&
            xTaskGetTickCount() - pressed_at >= pdMS_TO_TICKS(FACTORY_PRESS_MS)) {
            factory_fired = true;
            setup_blocked = true; // release after 10 s must not run the 3 s / 6 s handler
            pending = false;
            if (!jobs_active() && device_maintenance_begin()) {
                if (!jobs_active() && printer_fw_claim_wipe()) {
                    ESP_LOGW(TAG, "button: 10 s hold -> factory reset (keeping prn_fw)");
                    if (recovery_factory_trigger(false))
                        continue;
                    printer_fw_release_wipe();
                }
                device_maintenance_end();
            }
            ESP_LOGW(TAG, "button: factory reset unavailable while busy");
            status_led_report_error();
        }

        if (debounce(is_down(CONFIG_USER_BUTTON_GPIO), &user_down, &user_same) && user_down && !oled_wake())
            on_user_button();
    }
}

static atomic_bool s_debug_server_up;

static bool device_busy(void)
{
    return jobs_active() || web_ota_busy();
}

// a freshly updated firmware is kept once the WiFi (and in debug mode the
// debug server, the way to fix things) has worked for a while
static bool healthy(void)
{
    bool wifi = wifi_connected();
    bool services = s_services_up;
    bool web = airprint_web_listening();
    bool ipp = airprint_ipp_listening();
    bool debug = strcmp(MODE, "debug") != 0 || s_debug_server_up;
    bool ok = wifi && services && web && ipp && debug;
    static TickType_t last;
    if (!ok && xTaskGetTickCount() - last >= pdMS_TO_TICKS(5000)) {
        last = xTaskGetTickCount();
        ESP_LOGW(TAG, "health: wifi=%d services=%d web=%d ipp=%d debug=%d", wifi, services, web, ipp, debug);
    }
    return ok;
}

static void ota_confirm_task(void *arg)
{
    debug_ota_confirm(healthy, 20, 180);
    web_ota_refresh_status();
    s_confirming = false;
    vTaskDelete(NULL);
}

#ifdef PRINTSERVER_QEMU_SELFTEST
// app_main is in qemu_selftest.c
void main_unused(void)
{
    (void)button_task;
    (void)led_state_task;
    (void)on_printer;
    (void)on_airprint_job;
    (void)ota_confirm_task;
    (void)device_busy;
}
#else
static bool settings_enter_restart(void)
{
    if (s_confirming || web_ota_busy() || jobs_active() || !device_maintenance_begin()) return false;
    if (jobs_active()) {
        device_maintenance_end();
        return false;
    }
    return true;
}

static void settings_restart(void)
{
    vTaskDelay(pdMS_TO_TICKS(1100)); // Let the browser receive the accepted response.
    // The existing internal-stack task handles reset even under heap pressure.
    atomic_store(&s_restart_requested, true);
    for (;;) vTaskDelay(portMAX_DELAY);
}

static management_hooks_t s_settings_hooks = {
    .default_hostname = HOSTNAME,
    .read_setup_network = wifi_get_setup_network,
    .read_network = wifi_get_network_config,
    .save_network = wifi_update_network_config,
    .enter_restart = settings_enter_restart,
    .leave_restart = device_maintenance_end,
    .restart = settings_restart,
};

static bool cloud_busy(void)
{
    return !services_healthy() || s_confirming || device_busy();
}

static bool s_airprint_started;
static void on_ap_ready(void)
{
    // The setup hotspot is up: printing services (IPP, AirPrint/mDNS, web) must
    // work on 192.168.4.1 too. Start the airprint stack once, here, and let the
    // station path reuse it after provisioning.
    if (!s_airprint_started &&
        airprint_esp_start(wifi_hostname(), wifi_discovery_name(), on_airprint_job) == ESP_OK)
        s_airprint_started = true;
}

static void network_task(void *arg)
{
    bool debug = (bool)(intptr_t)arg;
    // Use internal stacks by default for flash operations. The AirPrint
    // listener and scanner explicitly place their data workers in PSRAM.
    esp_pthread_cfg_t pcfg = esp_pthread_get_default_config();
    pcfg.stack_alloc_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    esp_pthread_set_cfg(&pcfg);
    // The setup portal can be reached before wifi_start() returns (on_ap_ready),
    // so the admin state, CSRF token and settings hooks must exist first. They
    // only need NVS, which is already initialised in app_main.
    s_settings_hooks.access_setup_only = s_dedicated_usbip;
    management_init(&s_settings_hooks);
    wifi_set_ap_ready_hook(on_ap_ready);
    if (wifi_start() == ESP_OK) {
        if (strcmp(MODE, "dev") != 0)
            printer_fw_online_init();
        if (!strcmp(MODE, "normal")) {
            // Dedicated USB/IP keeps the cloud link (catalog, diagnostics, OTA) but
            // never accepts cloud CUPS conversion or printer probes.
            cloud_set_usbip(s_dedicated_usbip);
            cloud_start(cloud_busy, device_maintenance_begin, device_maintenance_end);
        }
        bool raw_ok = strcmp(MODE, "dev") == 0 || !raw9100_configured() || raw9100_start(NULL) == ESP_OK;
        bool usbip_ok = true;
        if (!strcmp(MODE, "normal")) {
            usbip_preferences_init();
            usbip_scanner_export_enable(true);
            usbip_ok = usbip_start() == ESP_OK;
        }
        if (!usbip_ok)
            ESP_LOGE(TAG, "USB/IP failed to start");
        if (!raw_ok)
            ESP_LOGE(TAG, "RAW 9100 failed to start");
        bool web_ok = s_airprint_started || airprint_esp_start(wifi_hostname(), wifi_discovery_name(), on_airprint_job) == ESP_OK;
        if (!web_ok)
            ESP_LOGE(TAG, "AirPrint failed to start");
        s_services_up = raw_ok && web_ok && usbip_ok;
        // Harness budget: the scan/IPP worker threads need a contiguous
        // internal block (or PSRAM stacks). Record this on every boot.
        ESP_LOGI(TAG, "heap: internal free %u largest %u min %u, psram free %u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        if (debug)
            s_debug_server_up = debug_server_start(device_busy) == ESP_OK;
    } else {
        ESP_LOGE(TAG, "Wi-Fi startup failed; network services were not started");
    }
    vTaskDelete(NULL);
}

// Clear the crash counter once the device has stayed up for a minute.
static void recovery_health_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(60 * 1000));
    recovery_healthy();
    cloud_retry_start();
    vTaskDelete(NULL);
}

void app_main(void)
{
    // A BOOT hold through power-on, or three quick reboots, clears Wi-Fi,
    // cloud and driver settings and restarts into the setup hotspot.
    recovery_boot();
    // Dev/QEMU use synthetic I/O. Do not expose raw USB alongside the
    // deliberately unauthenticated legacy debug server, either.
#ifdef PRINTSERVER_USBIP
    _Static_assert(__builtin_strcmp(MODE, "normal") == 0,
                   "PRINTSERVER_USBIP requires MODE=normal");
    s_dedicated_usbip = true;
#else
    s_dedicated_usbip = !strcmp(USBIP, "1") && !strcmp(MODE, "normal");
#endif
    bool debug = strcmp(MODE, "debug") == 0;
    if (debug)
        debug_log_start(64 * 1024);
    else
        log_capture_start(8 * 1024);
    ESP_ERROR_CHECK(status_led_init());
    status_led_set(LED_CONNECTING);
    oled_start(HOSTNAME);
    // The proxy keeps the physical printer on the local USB driver and
    // forwards remote OUT data into local 9100, so the local USB host must be
    // started in USB/IP mode too (a second USB/IP client only reads it).
    ESP_ERROR_CHECK(usb_printer_start(on_printer));
    if (strcmp(MODE, "dev") != 0)
        web_ota_init(device_maintenance_begin, device_maintenance_end);
    if (strcmp(MODE, "dev") != 0)
        printer_fw_start();
    esp_ota_img_states_t state;
    const esp_partition_t *run = esp_ota_get_running_partition();
    s_confirming = run && esp_ota_get_state_partition(run, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
    ESP_ERROR_CHECK(xTaskCreate(led_state_task, "led_state", LED_STATE_TASK_STACK, NULL, 2, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(button_task, "button", 3072, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "ready: press BOOT (or GPIO%d) to scan, twice for a test page", CONFIG_PRINT_BUTTON2_GPIO);

    // These startup tasks write otadata or NVS while flash cache is disabled, so pin their stacks to internal RAM.
    ESP_ERROR_CHECK(xTaskCreateWithCaps(ota_confirm_task, "ota_confirm", 3072, NULL, 2, NULL,
                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    if (xTaskCreateWithCaps(network_task, "network", 6144, (void *)(intptr_t)debug, 4, NULL,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS)
        ESP_LOGE(TAG, "cannot start network task");
    if (xTaskCreateWithCaps(recovery_health_task, "recovery_ok", 2048, NULL, 1, NULL,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS)
        ESP_LOGW(TAG, "cannot start the recovery health task");
}
#endif
