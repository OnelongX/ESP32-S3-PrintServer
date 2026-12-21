# PrintBridge HP LaserJet 1020-family coverage cross-check

Reference reviewed 2026-12-21:
<https://github.com/DWCD-Bingo/ESP32-PrintBridge> (`main` at `10a9cc7`),
particularly `compatibility/printers.json`, `main/drivers/registry.h` and
`main/drivers/known.h`.

No PrintBridge source was copied. Its current project-owned code is under
PolyForm Noncommercial 1.0.0, and its HP1020 encoder files are derived from
GPL-2.0-or-later material; OnePrint is MIT. Only the model list, USB
identities and firmware-requirement split were used as a behavioural
cross-check.

## Models covered by OnePrint

| Model | USB VID:PID | OnePrint driver | Startup file | PrintBridge evidence |
| --- | --- | --- | --- | --- |
| HP LaserJet 1020 Plus | `03f0:2b17` | `hp-zjstream` | required; 126,151-byte pinned profile | baseline-tested in 2.1; newer retest pending |
| HP LaserJet 1020 | `03f0:2b17` | `hp-zjstream` | required; 126,151-byte pinned profile | shares the 1020 path; independent device test pending |
| HP LaserJet 1018 | `03f0:4117` | `hp-zjstream` | required; 129,143-byte pinned profile | experimental; device test pending |
| HP LaserJet 1022 | `03f0:2c17` | `hp-zjstream` | none | experimental; device test pending |
| HP LaserJet 1022n | `03f0:2d17` | `hp-zjstream` | none | experimental; device test pending |
| HP LaserJet 1022nw | `03f0:3017` | `hp-zjstream` | none | experimental; device test pending |

OnePrint identifies all six models by VID:PID without needing an IEEE-1284
model string. The 1022n/1022nw PID fallbacks and the corresponding host
regression cases were the only missing mappings found in this cross-check.
The 1018 and 1020 startup-file profiles are already present in
`src/printer_fw_policy.c`; no 1022-family profile is needed because those
models do not require the runtime startup file.

This confirms driver/identity coverage, not new physical print acceptance.
PrintBridge's own newer compatibility record still marks all but its old
1020 Plus baseline as awaiting device retest; OnePrint has not obtained new
physical evidence for the 1018/1022 family in this change.

## Strict "adapted and tested" scope

Only **HP LaserJet 1020 Plus** (`03f0:2b17`) has `baseline-tested` evidence
in PrintBridge's `compatibility/printers.json` (web, macOS, iOS and Android
on its 2.1 baseline). The other five rows are `needs-device-test` and are
therefore reference material, not migrated validation claims.

That tested model already uses OnePrint's existing `hp-zjstream` path and
the existing 126,151-byte HP1020 startup-firmware profile, so no new driver
implementation is required for the migration. The explicit host identity
case now includes the real `HP LaserJet 1020 Plus` model string.
