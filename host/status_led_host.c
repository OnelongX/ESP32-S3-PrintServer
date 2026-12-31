#include "led_state.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    assert(led_state_choose((led_inputs_t){0}) == LED_CONNECTING);
    assert(led_state_choose((led_inputs_t){.setup = true, .online = true}) == LED_SETUP);
    assert(led_state_choose((led_inputs_t){.online = true}) == LED_WAITING);
    assert(led_state_choose((led_inputs_t){.online = true, .printer = true}) == LED_READY);
    assert(led_state_choose((led_inputs_t){.online = true, .armed = true}) == LED_OTA_ARMED);
    assert(led_state_choose((led_inputs_t){.error = true, .armed = true, .online = true}) == LED_ERROR);
    assert(led_state_choose((led_inputs_t){.printing = true, .error = true, .armed = true}) == LED_PRINTING);
    assert(led_state_choose((led_inputs_t){.scanning = true, .printing = true}) == LED_SCANNING);
    assert(led_state_choose((led_inputs_t){.updating = true, .armed = true, .scanning = true,
                                         .printing = true, .error = true, .setup = true}) == LED_UPDATING);
    assert(led_state_choose((led_inputs_t){.resetting = true, .updating = true, .error = true,
                                         .setup = true, .online = true}) == LED_IDENTIFY);
    assert(led_state_choose((led_inputs_t){.armed = true}) == LED_CONNECTING);

    const led_pattern_t expected[] = {
        [LED_OFF] = {0, 0, 0, 0},
        [LED_CONNECTING] = {0, 0, 255, 600}, [LED_SETUP] = {0, 0, 255, 0},
        [LED_WAITING] = {255, 180, 0, 0}, [LED_READY] = {0, 255, 0, 0},
        [LED_PRINTING] = {0, 255, 0, 250}, [LED_SCANNING] = {0, 255, 255, 250},
        [LED_OTA_ARMED] = {200, 0, 255, 600}, [LED_UPDATING] = {200, 0, 255, 100},
        [LED_ERROR] = {255, 0, 0, 100}, [LED_IDENTIFY] = {255, 255, 255, 150},
    };
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        led_pattern_t a = led_pattern((led_state_t)i), b = expected[i];
        assert(a.r == b.r && a.g == b.g && a.b == b.b && a.half_period_ms == b.half_period_ms);
    }
    puts("PASS RGB LED states, colors, blink timing, and priority");
}
