#include "led_state.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    assert(led_state_choose((led_inputs_t){0}) == LED_OFFLINE);
    assert(led_state_choose((led_inputs_t){.setup = true}) == LED_SETUP);
    assert(led_state_choose((led_inputs_t){.starting = true}) == LED_CONNECTING);
    assert(led_state_choose((led_inputs_t){.starting = true, .wifi = true,
                                           .online = false}) == LED_CONNECTING);
    assert(led_state_choose((led_inputs_t){.wifi = true}) == LED_CONNECTING);
    assert(led_state_choose((led_inputs_t){.wifi = true, .online = true}) == LED_LOCAL);
    assert(led_state_choose((led_inputs_t){.wifi = true, .online = true,
                                           .cloud_unknown = true}) == LED_CLOUD_UNKNOWN);
    assert(led_state_choose((led_inputs_t){.wifi = true, .online = true,
                                           .cloud = true}) == LED_READY);
    assert(led_state_choose((led_inputs_t){.wifi = true, .online = true,
                                           .cloud = true, .armed = true}) == LED_OTA_ARMED);
    assert(led_state_choose((led_inputs_t){.wifi = true, .online = true,
                                           .cloud = true, .armed = true}) == LED_OTA_ARMED);
    assert(led_state_choose((led_inputs_t){.armed = true}) == LED_OTA_ARMED);
    assert(led_state_choose((led_inputs_t){.error = true, .armed = true,
                                           .wifi = true, .online = true}) == LED_ERROR);
    assert(led_state_choose((led_inputs_t){.printing = true, .error = true,
                                           .armed = true}) == LED_PRINTING);
    assert(led_state_choose((led_inputs_t){.scanning = true, .printing = true}) == LED_SCANNING);
    assert(led_state_choose((led_inputs_t){.updating = true, .armed = true, .scanning = true,
                                           .printing = true, .error = true, .setup = true}) == LED_UPDATING);

    const led_pattern_t expected[] = {
        [LED_OFF] = {0, 0, 0, 0},
        [LED_CONNECTING] = {0, 0, 255, 600}, [LED_SETUP] = {0, 0, 255, 0},
        [LED_OFFLINE] = {255, 0, 0, 800},
        [LED_CLOUD_UNKNOWN] = {255, 150, 0, 1500},
        [LED_LOCAL] = {255, 150, 0, 800},
        [LED_READY] = {0, 255, 0, 0},
        [LED_PRINTING] = {0, 255, 0, 250}, [LED_SCANNING] = {0, 255, 255, 250},
        [LED_OTA_ARMED] = {200, 0, 255, 600}, [LED_UPDATING] = {200, 0, 255, 100},
        [LED_ERROR] = {255, 0, 0, 100},
    };
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        led_pattern_t a = led_pattern((led_state_t)i), b = expected[i];
        assert(a.r == b.r && a.g == b.g && a.b == b.b && a.half_period_ms == b.half_period_ms);
    }

    // USB heartbeat is a white overlay only while idle.
    led_output_t o = led_output_at(LED_READY, STATUS_USB_LOCAL, 0, 0, 0);
    assert(o.on && o.r == 255 && o.g == 255 && o.b == 255);
    o = led_output_at(LED_READY, STATUS_USB_LOCAL, 100, 0, 0);
    assert(o.on && o.r == 0 && o.g == 255 && o.b == 0);
    o = led_output_at(LED_READY, STATUS_USB_LOCAL, 2000, 0, 0);
    assert(o.on && o.r == 255 && o.g == 255 && o.b == 255);
    o = led_output_at(LED_LOCAL, STATUS_USB_LOCAL, 0, 0, 0);
    assert(o.on && o.r == 255 && o.g == 255 && o.b == 255);
    o = led_output_at(LED_LOCAL, STATUS_USB_LOCAL, 100, 0, 0);
    assert(o.on && o.r == 255 && o.g == 150 && o.b == 0);
    o = led_output_at(LED_CONNECTING, STATUS_USB_LOCAL, 0, 0, 0);
    assert(o.on && o.r == 255 && o.g == 255 && o.b == 255);
    o = led_output_at(LED_OFFLINE, STATUS_USB_LOCAL, 100, 0, 0);
    assert(o.on && o.r == 255 && o.g == 0 && o.b == 0);
    o = led_output_at(LED_SETUP, STATUS_USB_LOCAL, 0, 0, 0);
    assert(o.on && o.r == 0 && o.g == 0 && o.b == 255); // no heartbeat in setup
    o = led_output_at(LED_OTA_ARMED, STATUS_USB_LOCAL, 0, 0, 0);
    assert(o.on && o.r == 200 && o.g == 0 && o.b == 255); // no heartbeat in OTA
    o = led_output_at(LED_READY, STATUS_USB_REMOTE, 0, 0, 0);
    assert(o.on && o.r == 255 && o.g == 255 && o.b == 255);
    o = led_output_at(LED_READY, STATUS_USB_REMOTE, 160, 0, 0);
    assert(o.on && o.r == 255 && o.g == 255 && o.b == 255);
    o = led_output_at(LED_READY, STATUS_USB_REMOTE, 240, 0, 0);
    assert(o.on && o.r == 0 && o.g == 255 && o.b == 0); // base after second pulse
    o = led_output_at(LED_PRINTING, STATUS_USB_LOCAL, 0, 0, 0);
    assert(o.on && o.r == 0 && o.g == 255 && o.b == 0); // no heartbeat in work

    // Identify is three white pulses in a fixed 900 ms window.
    for (uint64_t t = 0; t < 900; t += 150) {
        o = led_output_at(LED_READY, STATUS_USB_NONE, t, 0, 900);
        if (t / 150 % 2 == 0)
            assert(o.on && o.r == 255 && o.g == 255 && o.b == 255);
        else
            assert(!o.on);
    }
    o = led_output_at(LED_READY, STATUS_USB_NONE, 900, 0, 900);
    assert(o.on && o.r == 0 && o.g == 255 && o.b == 0); // Identify expired
    o = led_output_at(LED_PRINTING, STATUS_USB_LOCAL, 0, 0, 900);
    assert(o.on && o.r == 0 && o.g == 255 && o.b == 0); // work beats Identify

    puts("PASS RGB LED network colours, work states, USB heartbeat, Identify and priority");
}
