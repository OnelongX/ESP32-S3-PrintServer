# PrintBridge HP LaserJet 1020-family coverage cross-check

Reference reviewed 2026-12-21:
<https://github.com/DWCD-Bingo/ESP32-PrintBridge> (`main` at `10a9cc7`),
particularly `compatibility/printers.json`, `main/drivers/registry.h` and
`main/drivers/known.h`.

No PrintBridge source was copied. Its current project-owned code is under
PolyForm Noncommercial 1.0.0, and its HP1020 encoder files are derived from
GPL-2.0-or-later material; OnePrint is MIT. Only the model list, USB
identities, firmware-requirement split and the 300 dpi input/2x-expansion
behaviour were used as a cross-check; the implementation stays in
OnePrint's own clean-room encoder and framing code.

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
regression cases were added in this cross-check. The 1018 and 1020
startup-file profiles are already present in `src/printer_fw_policy.c`; no
1022-family profile is needed because those models do not require the
runtime startup file.

This confirms driver/identity coverage, not new physical print acceptance.
PrintBridge's own newer compatibility record still marks all but its old
1020 Plus baseline as awaiting device retest; OnePrint has not obtained new
physical evidence for the 1018/1022 family in this change.

## Strict "adapted and tested" scope

Only **HP LaserJet 1020 Plus** (`03f0:2b17`) has `baseline-tested` evidence
in PrintBridge's `compatibility/printers.json` (web, macOS, iOS and Android
on its 2.1 baseline). The other five rows are `needs-device-test` and are
therefore reference material, not migrated validation claims.

That tested model uses OnePrint's `hp-zjstream` path and the existing
126,151-byte HP1020 startup-firmware profile. Its macOS/iOS path in
PrintBridge accepts **300 dpi** URF/PWG input and expands it 2x to the
printer's native 600 dpi raster; OnePrint previously advertised only 600 dpi
and rejected 300 dpi. This missing input mode has now been implemented for
the classic HP1020-family driver:

- accept both 600 dpi and 300 dpi input (`RS600-300`);
- emit the same 600 dpi ZjStream page geometry for either input;
- for 300 dpi input, repeat each source pixel column and row twice before
  the existing Floyd-Steinberg dither/JBIG encoder;
- keep the 600 dpi path byte-identical (host fixture SHA-256
  `0bf76ef59650552ac5e2d08b72a2b3de470078f8de5d80441a5ce2ab1698a07d`).

Host tests cover the real `HP LaserJet 1020 Plus` model string, 600 dpi and
300 dpi test-page encoding, the 600x600 page header for both, and an
independent `jbgtopbm` decode of the 300 dpi-upscaled fixture (4992 x 7016,
877,981 black bits). This is software verification, not a new physical
printer test.
