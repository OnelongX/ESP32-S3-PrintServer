// Portable policy for the one RGB status LED. Network state is the base
// colour; USB presence is a white heartbeat overlaid by status_led.c; active
// work (print/scan/OTA/error) temporarily replaces both.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LED_OFF, LED_CONNECTING, LED_SETUP, LED_OFFLINE, LED_CLOUD_UNKNOWN,
    LED_LOCAL, LED_READY, LED_PRINTING, LED_SCANNING, LED_OTA_ARMED,
    LED_UPDATING, LED_ERROR,
} led_state_t;

typedef struct {
    bool updating, armed, scanning, printing, error, setup;
    bool starting;            // saved Wi-Fi exists, association is in progress
    bool wifi, online, cloud; // link, local services healthy, cloud reachable
    bool cloud_unknown;       // cloud enabled, but no result yet
} led_inputs_t;

static inline led_state_t led_state_choose(led_inputs_t in)
{
    if (in.updating) return LED_UPDATING;
    if (in.scanning) return LED_SCANNING;
    if (in.printing) return LED_PRINTING;
    if (in.error) return LED_ERROR;
    if (in.setup) return LED_SETUP;
    // OTA armed is a local safety state; do not hide it behind cloud/Wi-Fi.
    if (in.armed) return LED_OTA_ARMED;
    if (in.starting) return LED_CONNECTING;
    if (!in.wifi) return LED_OFFLINE;
    if (!in.online) return LED_CONNECTING;
    if (!in.cloud) return in.cloud_unknown ? LED_CLOUD_UNKNOWN : LED_LOCAL;
    return LED_READY;
}

typedef enum {
    STATUS_USB_NONE,
    STATUS_USB_LOCAL,  // printer on the board's USB host port
    STATUS_USB_REMOTE, // USB/IP client has the device attached
} status_usb_t;

typedef struct {
    uint8_t r, g, b;
    uint16_t half_period_ms; // 0 = solid
} led_pattern_t;

static inline led_pattern_t led_pattern(led_state_t state)
{
    switch (state) {
    case LED_CONNECTING: return (led_pattern_t){  0,   0, 255, 600};
    case LED_SETUP:      return (led_pattern_t){  0,   0, 255,   0};
    case LED_OFFLINE:    return (led_pattern_t){255,   0,   0, 800};
    case LED_CLOUD_UNKNOWN: return (led_pattern_t){255, 150, 0, 1500};
    case LED_LOCAL:      return (led_pattern_t){255, 150,   0, 800};
    case LED_READY:      return (led_pattern_t){  0, 255,   0,   0};
    case LED_PRINTING:   return (led_pattern_t){  0, 255,   0, 250};
    case LED_SCANNING:   return (led_pattern_t){  0, 255, 255, 250};
    case LED_OTA_ARMED:  return (led_pattern_t){200,   0, 255, 600};
    case LED_UPDATING:   return (led_pattern_t){200,   0, 255, 100};
    case LED_ERROR:      return (led_pattern_t){255,   0,   0, 100};
    default:             return (led_pattern_t){  0,   0,   0,   0};
    }
}

// Portable animation composer. status_led.c only drives RMT; the timing and
// overlay policy stays testable on the host.
typedef struct {
    bool on;
    uint8_t r, g, b;
} led_output_t;

#define USB_LOCAL_PULSE_MS 80
#define USB_LOCAL_PERIOD_MS 2000
#define USB_REMOTE_PERIOD_MS 3000

static inline bool led_state_idle(led_state_t st)
{
    return st == LED_READY || st == LED_LOCAL || st == LED_CONNECTING || st == LED_OFFLINE;
}

static inline led_output_t led_output_at(led_state_t st, status_usb_t usb,
                                         uint64_t now_ms, uint64_t identify_start,
                                         uint64_t identify_until)
{
    led_pattern_t pat = led_pattern(st);
    led_output_t out = {
        .on = !pat.half_period_ms || ((now_ms / pat.half_period_ms) & 1u) == 0,
        .r = pat.r, .g = pat.g, .b = pat.b,
    };
    if (!led_state_idle(st)) return out;
    if (identify_until && now_ms < identify_until && now_ms >= identify_start) {
        uint64_t elapsed = now_ms - identify_start;
        out.on = ((elapsed / 150) & 1u) == 0; // exactly three white pulses in 900 ms
        out.r = out.g = out.b = 255;
        return out;
    }
    if (usb == STATUS_USB_NONE) return out;
    uint32_t period = usb == STATUS_USB_REMOTE ? USB_REMOTE_PERIOD_MS : USB_LOCAL_PERIOD_MS;
    uint32_t phase = (uint32_t)(now_ms % period);
    bool pulse = usb == STATUS_USB_REMOTE
        ? (phase < USB_LOCAL_PULSE_MS ||
           (phase >= 2 * USB_LOCAL_PULSE_MS && phase < 3 * USB_LOCAL_PULSE_MS))
        : phase < USB_LOCAL_PULSE_MS;
    if (pulse) {
        out.on = true;
        out.r = out.g = out.b = 255;
    }
    return out;
}
