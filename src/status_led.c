// Status LED driver: WS2812 on RMT (ESP32-S3) or monochrome GPIO LED (ESP32-WROOM-32),
// plus a small task that animates the current state.
#include "status_led.h"

#include <stdatomic.h>

#include "sdkconfig.h"
#if defined(CONFIG_IDF_TARGET_ESP32) || defined(PRINTSERVER_NO_USB)
#define STATUS_LED_SIMPLE_GPIO 1
#include "driver/gpio.h"
#else
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_check.h"
#endif
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#ifndef STATUS_LED_SIMPLE_GPIO
static const char *TAG = "led";
#define RMT_RES_HZ (10 * 1000 * 1000)   // 0.1 us per tick
static rmt_channel_handle_t s_chan;
static rmt_encoder_handle_t s_enc;
#endif

static _Atomic led_state_t s_state = LED_OFF;
static atomic_bool s_identify;
static atomic_uint s_last_error_s;
static atomic_bool s_enabled = true;
static TaskHandle_t s_task;

#define LED_NVS_NAMESPACE "status_led"
#define LED_NVS_KEY "enabled"

static bool led_write(uint8_t r, uint8_t g, uint8_t b)
{
#ifdef STATUS_LED_SIMPLE_GPIO
#if CONFIG_STATUS_LED_GPIO >= 0
    gpio_set_level(CONFIG_STATUS_LED_GPIO, (r || g || b) ? 1 : 0);
#else
    (void)r; (void)g; (void)b;
#endif
    return true;
#else
    // brightness cap applies to every colour
    const uint32_t pct = CONFIG_STATUS_LED_BRIGHTNESS;
    uint8_t grb[3] = {(uint8_t)(g * pct / 100), (uint8_t)(r * pct / 100), (uint8_t)(b * pct / 100)};
    rmt_transmit_config_t tx = {.loop_count = 0};
    if (rmt_transmit(s_chan, s_enc, grb, sizeof(grb), &tx) != ESP_OK)
        return false;
    // RMT owns the stack buffer until the transaction completes.
    return rmt_tx_wait_all_done(s_chan, -1) == ESP_OK;
#endif
}

static void led_task(void *arg)
{
    (void)arg;
    bool phase = true;
    unsigned identify_phases = 0;
    led_state_t last = LED_OFF;
    for (;;) {
        if (!atomic_load(&s_enabled)) {
            identify_phases = 0;
            atomic_store(&s_identify, false);
            if ((last != LED_OFF || phase) && !led_write(0, 0, 0)) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
                continue;
            }
            last = LED_OFF;
            phase = false;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }
        led_state_t st = s_state;
        bool requested = atomic_exchange(&s_identify, false);
        if (st != LED_READY && st != LED_WAITING)
            identify_phases = 0;
        else if (requested)
            identify_phases = 10;
        if (identify_phases) {
            st = LED_IDENTIFY;
            --identify_phases;
        }
        if (st != last) phase = true;
        last = st;
        led_pattern_t pat = led_pattern(st);
        if (phase || !pat.half_period_ms)
            led_write(pat.r, pat.g, pat.b);
        else
            led_write(0, 0, 0);
        phase = !phase;
        ulTaskNotifyTake(pdTRUE, pat.half_period_ms ? pdMS_TO_TICKS(pat.half_period_ms) : portMAX_DELAY);
    }
}

void status_led_load_preference(void)
{
    nvs_handle_t nvs;
    uint8_t enabled = 1;
    if (nvs_open(LED_NVS_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        if (nvs_get_u8(nvs, LED_NVS_KEY, &enabled) != ESP_OK || enabled > 1) enabled = 1;
        nvs_close(nvs);
    }
    atomic_store(&s_enabled, enabled != 0);
}

esp_err_t status_led_init(void)
{
    status_led_load_preference();
#ifdef STATUS_LED_SIMPLE_GPIO
#if CONFIG_STATUS_LED_GPIO >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_STATUS_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK)
        return err;
#endif
    led_write(0, 0, 0);
    if (xTaskCreate(led_task, "status_led", 2048, NULL, 3, &s_task) != pdPASS)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
#else
    rmt_tx_channel_config_t chan_cfg = {
        .gpio_num = CONFIG_STATUS_LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_RES_HZ,
        .mem_block_symbols = 64,
        .trans_queue_depth = 2,
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&chan_cfg, &s_chan), TAG, "rmt channel");
    // WS2812: 0 = 0.3 us high + 0.9 us low, 1 = 0.9 us high + 0.3 us low
    rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = {.level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9},
        .bit1 = {.level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3},
        .flags.msb_first = 1,
    };
    ESP_RETURN_ON_ERROR(rmt_new_bytes_encoder(&enc_cfg, &s_enc), TAG, "encoder");
    ESP_RETURN_ON_ERROR(rmt_enable(s_chan), TAG, "rmt enable");
    led_write(0, 0, 0);
    if (xTaskCreate(led_task, "status_led", 3072, NULL, 3, &s_task) != pdPASS)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
#endif
}

void status_led_identify(void)
{
    if (!atomic_load(&s_enabled)) return;
    s_identify = true;
    if (s_task)
        xTaskNotifyGive(s_task);
}

void status_led_set(led_state_t state)
{
    if (s_state == state)
        return;
    s_state = state;
    if (s_task)
        xTaskNotifyGive(s_task);
}

bool status_led_enabled(void)
{
    return atomic_load(&s_enabled);
}

esp_err_t status_led_set_enabled(bool enabled)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(LED_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK)
        return err;
    err = nvs_set_u8(nvs, LED_NVS_KEY, enabled ? 1 : 0);
    if (err == ESP_OK)
        err = nvs_commit(nvs);
    nvs_close(nvs);
    if (err != ESP_OK)
        return err;
    atomic_store(&s_enabled, enabled);
    if (s_task)
        xTaskNotifyGive(s_task);
    return ESP_OK;
}

void status_led_report_error(void)
{
    // Store whole seconds plus one (zero means no error since boot).
    atomic_store(&s_last_error_s, (unsigned)(esp_timer_get_time() / 1000000) + 1);
}

bool status_led_recent_error(void)
{
    unsigned last = atomic_load(&s_last_error_s);
    return last && (unsigned)(esp_timer_get_time() / 1000000) + 1 - last < 3;
}
