// Portable policy: one RGB LED, with the most important state first.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LED_OFF, LED_CONNECTING, LED_SETUP, LED_WAITING, LED_READY,
    LED_PRINTING, LED_SCANNING, LED_OTA_ARMED, LED_UPDATING, LED_ERROR,
    LED_IDENTIFY,
} led_state_t;

typedef struct {
    bool resetting, updating, armed, scanning, printing, error, setup, online, printer;
} led_inputs_t;

static inline led_state_t led_state_choose(led_inputs_t in)
{
    if (in.resetting) return LED_IDENTIFY;
    if (in.updating) return LED_UPDATING;
    if (in.scanning) return LED_SCANNING;
    if (in.printing) return LED_PRINTING;
    if (in.error) return LED_ERROR;
    if (in.setup) return LED_SETUP;
    if (!in.online) return LED_CONNECTING;
    if (in.armed) return LED_OTA_ARMED;
    return in.printer ? LED_READY : LED_WAITING;
}

typedef struct {
    uint8_t r, g, b;
    uint16_t half_period_ms; // 0 = solid
} led_pattern_t;

static inline led_pattern_t led_pattern(led_state_t state)
{
    switch (state) {
    case LED_CONNECTING: return (led_pattern_t){  0,   0, 255, 600};
    case LED_SETUP:      return (led_pattern_t){  0,   0, 255,   0};
    case LED_WAITING:    return (led_pattern_t){255, 180,   0,   0};
    case LED_READY:      return (led_pattern_t){  0, 255,   0,   0};
    case LED_PRINTING:   return (led_pattern_t){  0, 255,   0, 250};
    case LED_SCANNING:   return (led_pattern_t){  0, 255, 255, 250};
    case LED_OTA_ARMED:  return (led_pattern_t){200,   0, 255, 600};
    case LED_UPDATING:   return (led_pattern_t){200,   0, 255, 100};
    case LED_ERROR:      return (led_pattern_t){255,   0,   0, 100};
    case LED_IDENTIFY:   return (led_pattern_t){255, 255, 255, 150};
    default:             return (led_pattern_t){  0,   0,   0,   0};
    }
}
