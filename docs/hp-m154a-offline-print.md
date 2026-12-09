# HP Color LaserJet Pro M154a: offline validation

The customer photos show the M154a badge and a claimed USB printer with
`03f0:ae2a`, interface 0 (OUT `0x01`, IN `0x81`). The previous firmware selected
`generic-pclxl`, whose `color` capability is false. This is not a USB enumeration
failure. The scan-interface notice is expected for the print-only model.

## Evidence and policy

- HP M154a (T6B51A) specifications list PCL 6 and 600 dpi printing. HPLIP 3.22.10
  `data/models/models.dat`, entry `[hp_colorlaserjet_m153-m154]`, maps USB
  `03f0:ae2a` to the family, including M154a. Its `scan-type=0`; the supplied
  `prnt/ps/hp-color_laserjet_m153-m154-ps.ppd` also declares color and defaults
  to 600 dpi. The PPD is identity/capability evidence, not a PCL XL oracle.
- `hp-color-laserjet-m153-m154` reuses the streaming PCL XL RGB/gray encoder,
  with A4/Letter and 600 dpi. The shared PID alone does not identify a specific
  retail suffix. Exact known model names or the shared PID with no model are
  allowed with consistent HP identity. When present, an explicit CMD must
  include PCL XL/PCL 6 to take this profile. Unrelated models and printers
  that only advertise PCLmS still take their existing generic route.
- RAW 9100 remains byte passthrough. This change affects jobs rendered by
  OnePrint, not the Windows driver's selection or output.

## Reproduction

1. Build `host/bjl_host` per `host/Makefile`. Run `bjl_host selftest`, then
   `bjl_host hp154-testpage hp154.prn`. The synthetic A4/600 dpi color test page
   has CRC32 `cb0ba51a`.
2. Render locally with Artifex GhostPCL 10.06.0:
   `gpcl6win64 -dBATCH -dNOPAUSE -dSAFER -sDEVICE=ppmraw -r150 -sOutputFile=hp154-%d.ppm hp154.prn`.
   Windows' GUI-subsystem executable may need an explicit wait. The resulting
   P6 A4 page is 1240 ? 1753. The checked fixture has 2,096,830 white pixels,
   32,202 black pixels and 38,955 pixels with `abs(R-B) > 32`.
3. Build an isolated ESP32-S3 emulator image with `sdkconfig.defaults` and
   `sdkconfig.defaults.qemu`, `-DPRINTSERVER_QEMU_SELFTEST=ON` and
   `-DPRINTSERVER_QEMU_HP154=ON`. Run `python tools/qemu_bridge_smoke.py
   PATH_TO_QEMU --build build-qemu-hp154 --hp154`. The synthetic USB identity
   goes through the production matching function. USB diagnostics show the
   family profile; the web USB queue and dedicated IPP endpoint advertise
   color/600 dpi and each complete an RGB URF print. Both reject 300 dpi with
   no printer bytes.

GhostPCL proves a color PCL XL stream can render independently. QEMU does not
emulate USB OTG transactions or prove an HP engine accepts the job. Still
require the customer's physical M154a to print the same color page and an
actual web/AirPrint job before declaring hardware support. The `.151` Brother
bridge can test upgrading, but not M154a output. Do not publish to stable based
on this test alone.
