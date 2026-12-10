# Status LED design

## Hardware

The HW678 / ESP32-S3-N16R8 boards used here have four visible LEDs (PWR, TX,
RX and the WS2812):

| LED | Connection | Software control |
|---|---|---|
| PWR | power rail (board-specific) | none; always on while powered |
| TX / RX | USB-UART bridge (two separate LEDs) | none for status; they mirror UART traffic |
| WS2812 | GPIO48 | full RGB, brightness-capped by `CONFIG_STATUS_LED_BRIGHTNESS` |

Only the WS2812 is an independent status output. PWR and TX/RX cannot be
repurposed without board modification. For independent NET/USB/work lights,
add two external LEDs on free GPIOs if they are available on the header (for
example GPIO21 and GPIO47); do not cut the UART LEDs.

## Encoding

Network state is the base colour. Active work replaces the base. While idle,
a white USB heartbeat is overlaid:

| Layer | State | Pattern |
|---|---|---|
| Network | saved Wi-Fi exists, association in progress | blue blink, 600 ms half-period |
| Network | setup AP | blue solid |
| Network | Wi-Fi offline (unconfigured/no link) | red slow blink, 800 ms |
| Network | local services online, cloud unknown | amber very slow blink, 1500 ms |
| Network | local services online, cloud confirmed unreachable | amber slow blink, 800 ms |
| Network | Wi-Fi and cloud online (or cloud disabled) | green solid |
| Work | printing | green blink, 250 ms |
| Work | scanning | cyan blink, 250 ms |
| Work | bare OTA armed | purple slow blink, 600 ms |
| Work | OTA writing/validating | purple fast blink, 100 ms |
| Work | recent failure | red fast blink, 100 ms |
| Identify | IPP Identify-Printer, idle only | three white pulses in a 900 ms window |
| USB | local printer attached | 80 ms white pulse every 2 s |
| USB | USB/IP client attached | two 80 ms white pulses every 3 s |

Priority:

```text
updating > scanning > printing > error > setup > OTA armed
         > Wi-Fi starting/offline/local/online base
         > Identify (idle only) > USB heartbeat
```

The USB heartbeat is only overlaid in the idle network states. It is suppressed
during setup, OTA, printing/scanning/error so the active-work colour is
unambiguous. Identify is only accepted while idle; a request during work is
discarded rather than replayed.

## Examples

- Wi-Fi + cloud online, local printer connected, idle:
  green solid with a white pulse every 2 s.
- Wi-Fi online, cloud unreachable, no printer:
  amber slow blink, no white pulse.
- Printing:
  green fast blink, no white heartbeat.
- Scanning:
  cyan fast blink.
- USB/IP attached while idle:
  network base plus a double white pulse every 3 s.

## Implementation

- `src/led_state.h`: base network/work state, priority, and the pure
  `led_output_at()` composer for blink, heartbeat and Identify timing.
- `src/status_led.c`: RMT WS2812 driver and a 20 ms task that only calls the
  composer; no policy timing lives here.
- `src/main.c`: samples Wi-Fi configured/connected, services, cloud, printer
  presence, USB/IP attachment, print/scan/OTA/error state every 100 ms.
- `host/status_led_host.c`: policy, colour, heartbeat boundary, Identify pulse
  count and work-priority assertions.

`cloud_online()` and `cloud_enabled()` are read-only getters over the cloud
task's atomic state. If cloud support is disabled, the network base is green;
amber means cloud is enabled but not confirmed/reachable.

## Notes

- The WS2812 is one emitter: it can show only one colour at a time. Network,
  USB and work are time-multiplexed, not three simultaneous colours.
- Colour alone is not an accessible encoding; blink rate and the white pulse
  carry the state as well.
- The PWR and TX/RX LEDs remain hardware indicators and are not part of the
  firmware state machine.
