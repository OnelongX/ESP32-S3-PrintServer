# HP LaserJet Pro MFP M125/M126: offline printing candidate

## What the customer evidence establishes

The USB identity `03f0:222a` enumerates and claims interface 1 (bulk OUT `0x01`,
IN `0x81`). OnePrint reports `generic-pclm`; the Android print service reports a
failure. The screenshot's `.jpg` file name does not identify the actual IPP
`document-format`, USB completion or printer acceptance. The retail screenshot
suggests M126a, but the PID is a family identity, not an exact model number.

## Reference and implementation

- HP HPLIP 3.22.10 `data/models/models.dat`: `03f0:222a` is shared by M125a,
  M125r, M125s, M125nr, M125nw, M125rnw, M126a and M126nw. The M126a entry is
  `family-class=PCLM-MONO`, `tech-class=Hbpl1`, and `fw-download=False`.
- `ppd/hpcups/hp-laserjet_pro_mfp_m126a.ppd`: mono, 600 dpi for all print modes,
  A4/Letter imageable bounds. In `prnt/hpcups`, `Hbpl1_Wrapper.cpp`, `Hbpl1.h`
  and `genPCLm.cpp` show the wire layout: PDF/PCLm header without a PJL prefix,
  PCLmS ticket per page, page dictionary before the image strips, grayscale RLE
  and 64-row body strips, catalog/page tree and xref at the end. An upstream
  M125r comparison is reported by the `hp-m125-macos-driver` project's
  `docs/TEST_REPORT.md`; it is not a local capture or M126 hardware evidence.
- `hp-laserjet-m125-m126` selects the independent streaming encoder for the
  shared VID/PID with consistent identity, or known family model and explicit
  HP manufacturer when no USB identity is available. Conflicting manufacturer,
  model or advertised language will not force this profile. Generic PCLm is
  unchanged for other devices. RAW 9100 still passes the bytes from the client;
  it neither changes Windows driver selection nor turns PDF/JPEG into PCLmS.
- This implementation does not copy HP code, distribute drivers or depend on
  HPLIP at runtime. It supports A4/Letter, single-sided, monochrome at 600 dpi.
  The encoder bounds growth to one compressed strip and a capped job index;
  dense photo data may take much longer than text. The candidate is not claimed
  byte-identical to `hpcups` (RLE packet choices, ticket metadata and PDF comments
  differ). No physical USB transactions have been tested.
- The same HPLIP model entry has `scan-src=1`, `scan-type=5` (SOAPHT per
  `io/hpmud/hpmud.h`). HP's `scan/sane/soapht.c` loads a scan plugin for that
  route; the OnePrint PIXMA/Brother handlers cannot be used in its place. This
  candidate does not offer a scanner or publish eSCL for this device.

## Tests

1. `host/bjl_host selftest`, including VID/PID/IEEE 1284 negatives, 300 dpi
   rejection, USB sink error propagation and subsequent test-page success.
2. `bjl_host hp126-sample a4 hp126-a4.prn` and
   `bjl_host hp126-sample letter hp126-letter.prn`. Run
   `python tools/hp126_pclms_verify.py a4 hp126-a4.prn` (analogous for Letter).
   The independent reader verifies PDF offsets/lengths, tickets, image order,
   margins, tail padding and exact decoded pixels. In the native UBSan run,
   A4 has two distinct pages (`1162087` bytes, CRC `3111adbe`); Letter has one
   RGB-to-gray page with literal-heavy bands (`1236972`, CRC `bdabd5c6`).
3. Build ESP32-S3 QEMU with `-DCOMPONENTS=src -DPRINTSERVER_QEMU_SELFTEST=ON
   -DPRINTSERVER_QEMU_HP126=ON` and defaults `sdkconfig.defaults;sdkconfig.defaults.qemu`.
   Run `python tools/qemu_bridge_smoke.py PATH_TO_QEMU --build build-qemu-hp126
   --hp126 --hp126-fixture hp126-a4.prn`. Both the web USB queue (PWG Raster)
   and IPP port 631 (URF) complete two pages with the same output size and CRC
   as the native reference. 300 dpi is rejected without writing printer bytes;
   direct `image/jpeg` over IPP is not supported. RAW 9100 preserves size/CRC.
4. Generic Canon QEMU RAW/IPP/scan and the then-current G3810 scan-only regression
   passed. For subsequent G3810 IVEC printing see `canon-g3810-offline-print.md`. Web unit tests
   pass 28/28 with zero Svelte diagnostics. Full shell suite on this Windows
   host stops at missing GNU `make`.

The N16R8 production-target app builds with version `0.3.39-hp126-test`. No
customer deployment, OTA, reboot or print/scan was performed. Next acceptance:
with customer permission, upgrade only the pilot device connected to the HP,
print the OnePrint test page, then print the same non-private image from the
workbench and Android. If Android fails, record IPP `document-format`, job
result and bytes out without collecting any image or document contents.
