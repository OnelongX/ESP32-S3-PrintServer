# QPDL v3 family association (Samsung / Xerox / Dell)

2026-12-16. The classic Samsung SPL QPDL v3 monochrome family shares one wire
path, so the firmware matcher now selects the existing QPDL v3 encoders for
the whole family instead of only `ML-191x` / `ML-252x`.

## Models

The list comes from the pinned SpliX model tables:
[`ppd/samsung.drv.in`](https://github.com/OpenPrinting/splix/blob/7a802180c7b50802aaa16bbd2b3e326237286730/ppd/samsung.drv.in)
("QPDL Version 3", monochrome v2 group) and
[`ppd/xerox.drv.in`](https://github.com/OpenPrinting/splix/blob/7a802180c7b50802aaa16bbd2b3e326237286730/ppd/xerox.drv.in).

- **Samsung (19):** ML-1660, ML-1910, ML-2525, ML-2525W, ML-2580, ML-2580N,
  ML-3050, ML-3051, ML-3051ND, ML-3310, ML-3310ND, SCX-3200, SCX-3400,
  SCX-4600, SCX-4623F, SCX-4623FW, SCX-5330N, SCX-5530FN, ML-2160.
  These use `samsung-ml191x-252x`. The existing `ML-191x` / `ML-252x` aliases
  and the exact `ML-1915` profile are unchanged.
- **Xerox (2):** Phaser 3140, Phaser 3155. These use the new
  `xerox-phaser-3140` driver, which shares the same QPDL v3 encoder and
  make-model display.
- **Dell (3):** B1160, B1163, B1165 (including B1160w / B1163w / B1165nfw
  model strings). These continue to use `dell-b1163`; its display name is now
  `Dell B1160 / B1163 / B1165 (SPL, QPDL v3)`.

## Matching rules

- The vendor must match the model: Samsung `04e8` / MFG Samsung, Xerox `0924` /
  MFG Xerox, Dell `413c` / MFG Dell. A same model name from another vendor does
  not select these drivers.
- Where a `CMD` field is present it must advertise SPL, SPL2, QPDL or GDI
  (Dell/Samsung) / SPL, QPDL or GDI (Xerox). A device that reports only PCL6 /
  PostScript keeps the protocol-based choice (for example `generic-pclxl` or
  `generic-ps`).
- Samsung and Xerox models are matched by IEEE-1284 `MDL` or the USB product
  string, case-insensitively and with a trailing ` Series` ignored.
- Dell matches the `B1160` / `B1163` / `B1165` family prefix because the
  observed B1163 MDL is `B1163 Mono MFP`. The already observed USB pair
  `413c:523e` still selects `dell-b1163` directly. Public device data also
  lists B1163w as `413c:523d` and B1165nfw as `413c:523c`; these are accepted
  when the model string is present, and are not used as PID-only guesses.
- The model-specific profiles are removed from the generic "match by
  usb_mdl" fallback, so an explicit conflicting protocol is not overridden by
  the model name.

## HP 1136-1139 / 1188 special-bandwidth profile (0.4.54 candidate)

The observed `03f0:079e` / `MDL:HP Laser MFP 1136-1139 1188` identity is in
SpliX's newer QPDL v3 `SpecialBandWidth` group (`hp.drv.in`, 12.5 pt
`HWMargins`, 1200 dpi, A4 band width 1216 bytes / Letter 1248 bytes). It is
not a 600 dpi ML-1915 lookalike: selecting `generic-spl2` was wrong.

`hp-laser-mfp-1136-1188` is a new profile in the same `generic_spl2.c`
encoder. It uses 1200 dpi, 128-row bands, the special-width table, 12.5 pt
left/top margins (byte-aligned left crop 216 px, top crop 209 px) and blank-band
skipping, with a 3509 px (A4) / 3300 px (Letter) page header at the QPDL
300-dpi grid. The matching rule requires the model name plus an SPL/QPDL
command token, or the bare 03f0:079e pair when no model/command is reported.
It also accepts `Laser MFP 1136-1139/1188`.

## Not included yet

This change deliberately does not cover the remaining models in the newer
SpliX special-margin group: Samsung ML-2165, M2020 Series, ML-1865W Series,
M2070 Series, M262x 282x Series, M267x 287x Series, M283x Series, the Xerox
Phaser 3020 / 3052 / 3260 / WorkCentre 3025 / 3215 / 3225 rebadges and the
other HP special-group names (Laser 10x, Laser MFP 13x, Laser 1003-1008,
LaserJet MFP M433/M436). SpliX gives those models different `HWMargins` and
band geometry, so reusing the ML-1915 or HP-1136 geometry for them needs its
own profile and physical check.

## Encoder and geometry

The classic Samsung / Xerox / Dell driver IDs reuse `components/printers/generic_spl2.c`:
QPDL v3 page header, 600 dpi, 128-row `0x11` bands, ML-1915 margins and
blank-band skipping. The HP 1136 profile uses the same encoder with the
special-width geometry above. The existing Dell B1163 and Samsung family
fixtures remain unchanged.

## Verification

- `host/bjl_host selftest`: `OK (0 failures)` with the local WinLibs GCC 16.2
  (sanitizer runtimes are not installed in that toolchain). The matcher cases
  cover the 19 Samsung names, both Xerox rebadges, the three Dell model
  prefixes, protocol-conflict cases and QPDL v2 negatives.
- `host/ml1915_qpdl_host` builds and its B1163/family fixture SHA-256 is
  `935bb20fd25040b83a9d38a59ea444dd5ff2e941bbc22c34ac861a6579ef39aa`,
  identical to the existing `host/out/b1163-a4.bin`.
- Physical printing, per-model margins and 1200-dpi-only models have not been
  verified. No device was flashed. Firmware `0.4.49` containing this association
  was published to the stable channel on 2026-12-16; see
  [`release-0.4.49.md`](release-0.4.49.md).
- `host/ml1915_qpdl_host out.bin hp1136` plus
  `tools/ml1915_qpdl_verify.py` now decodes two synthetic 1200 dpi pages:
  9728-pixel bands, two non-blank bands each and 44,800 black dots with the
  expected boxes. This is a synthetic encoder check, not physical acceptance;
  the candidate is 0.4.54 and has not been published at the time of writing.
