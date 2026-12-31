// On-board WS2812 status LED (GPIO48), always dimmed to
// CONFIG_STATUS_LED_BRIGHTNESS percent.
#pragma once

#include "esp_err.h"

#include "led_state.h"

void status_led_load_preference(void);
esp_err_t status_led_init(void);
void status_led_set(led_state_t state);
bool status_led_enabled(void);
esp_err_t status_led_set_enabled(bool enabled);
// Re-enables LED output in RAM (no NVS write) for critical visual feedback
// such as factory-reset completion.
void status_led_force_on(void);
// Flashes white while idle (IPP Identify-Printer).
void status_led_identify(void);
// Recent local, RAW or OTA failure (visible once idle).
void status_led_report_error(void);
bool status_led_recent_error(void);
