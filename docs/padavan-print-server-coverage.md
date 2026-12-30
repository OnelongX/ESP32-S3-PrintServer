# Padavan-Print-Server printer coverage cross-check

Reviewed local reference:
`C:\Users\GYKJ\Desktop\星闪\Padavan-Print-Server` at commit `b088439`
(overlay `overlay/trunk/user/printbridge/printers`).

## DeskJet 2700 / 2722 update for OnePrint 0.5.11

The project owner [confirmed hardware acceptance](physical-validation-status.md)
for the HP DeskJet 2722 on 2026-12-28. This applies only to the 2722.

The ESP32 firmware now uses the existing `hp-deskjet-2700` encoder with the
R6830 vendor USB layout and a separate flatbed eSCL transport. For the observed
`03f0:1853` layout, send IPP/PWG to `ff/cc/00`, read the IPP response there,
and scan on a distinct `ff/04/01` interface. The two jobs share the USB queue.
The ESP32 uses a 512 KiB reversible PSRAM spool and automatically spills larger
`Transfer-Encoding: chunked` print jobs to live USB streaming, instead of using
the router's temporary filesystem.

Run `tools/test_usb_selector.py`, `host/bjl_host selftest`, `host/hp_usb_ipp_host`
and `host/hp_usb_escl_host` to replay the descriptors, model matching, print
requests and scan responses. For future regression tests, check the actual device
ID and claimed pairs, then print an A4 colour page from AirPrint and the web
UI, inspect all four margins, scan a known target with WebScan enabled, cancel
a scan and print again. An IPP success response confirms job acceptance only.

## Original driver comparison

The Padavan tree is a port/overlay of the OnePrint driver code, not a
superset of it.

| Family | OnePrint main | Padavan overlay |
| --- | ---: | ---: |
| Canon driver entries | 29 | 27 |
| All driver entries | 64 | 49 |

- Canon PIXMA profiles are the same 23 regular profiles in both trees.
  OnePrint main additionally has `canon-g3010-ivec` and the experimental
  `canon-g1010`; Padavan has neither.
- The four Canon CAPT entries are the same family set in both trees.
- Therefore Padavan has **no additional Canon printer driver** to migrate.
- Padavan does have three drivers absent from main:
  - `hp-deskjet-2700` (implemented in `generic_ipp_pwg.c`)
  - `hp-laserjet-tank-260x` (implemented in `hp_pclms.c`)
  - `brother-dcp-l2548dw` (implemented in `generic_pclxl.c`)
- At the time of this comparison, all three lacked hardware acceptance.
  See the 2722 update above and the [current validation list](physical-validation-status.md).

Main has newer Canon CAPT diagnostics/timing changes and additional generic
and HP/Brother entries beyond Padavan. No Canon source code from Padavan
was migrated because it would be an older subset.
