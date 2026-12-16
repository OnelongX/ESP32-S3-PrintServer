# SPL-C / SPLC color devices are not monochrome generic-spl2

2026-12-16. The cloud reported a new printer from the test bridge:

- device `op-137cdcfe3733c25ca8f7e781`, firmware `0.4.9`, first seen
  2026-12-16 18:39:51 CST
- `03f0:eb2a`, `MFG:HP`, `MDL:HP Color Laser MFP 178 179`,
  `CMD:SPLC,URF,FWV,PIC,RDS,AMPV,PWGRaster,EXT,JPEG`

The old `is_spl_tok()` used a `SPL` prefix test, so the `SPLC` token selected
`generic-spl2`. That encoder is monochrome QPDL v2; it is not the color
SPL-C protocol, and the device also advertises URF/PWG for IPP.

## Change

`is_spl_tok()` now accepts only the monochrome tokens `SPL`, `SPL2`, `SPL3`
and `QPDL`. `SPLC` / `SPL-C` no longer select `generic-spl2`. Such a device
therefore has no legacy driver match, and the existing path in
`src/usb_printer.c` can claim its IPP-over-USB (7/1/4) interface and use
`generic-ipp-pwg` (color URF/PWG). A device that also advertises PCL6 /
PostScript still uses the existing protocol-based fallback instead.

This is not a color SPLC encoder. If the printer does not expose an
IPP-over-USB 7/1/4 interface, it remains unmatched until a native SPL-C
profile is implemented and verified. The cloud report does not include the USB
configuration descriptor, so the 178/179 IPP-over-USB path still needs a
physical check.

## Verification

- Host matcher selftest includes the observed `03f0:eb2a` identity expecting
  no legacy match, a Samsung `SPLC` color case expecting no match, and a
  color+PCLXL case expecting `generic-pclxl`; existing monochrome `SPL` cases
  remain unchanged.
- Firmware and QEMU smoke build results are recorded in the session report.
- No device was flashed. Firmware `0.4.49` containing this correction was
  published to the stable channel on 2026-12-16; see
  [`release-0.4.49.md`](release-0.4.49.md).
