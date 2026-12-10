// On-board WS2812 status LED (GPIO48), always dimmed to
// CONFIG_STATUS_LED_BRIGHTNESS percent.
#pragma once

#include "esp_err.h"

#include "led_state.h"

esp_err_t status_led_init(void);
// Base colour: network + active work.
void status_led_set(led_state_t state);
// White heartbeat overlay: local printer or USB/IP attachment.
void status_led_set_usb(status_usb_t usb);
// Flashes white while idle (IPP Identify-Printer).
void status_led_identify(void);
// Recent local, RAW or OTA failure (visible once idle).
void status_led_report_error(void);
bool status_led_recent_error(void);
