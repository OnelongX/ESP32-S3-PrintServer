# OnePrint 0.4.53 release notes

Published to `oneprint.cloud` on 2026-12-17.

## OTA

- Package: `b0905f0cfbdbdfbc61dbf633c7920863dfe7797a0cb01c4a58cfbaca49a4d19f.espota`
  (2,272,764 bytes, signed ESPSIGN1 with the production OTA key).
- Version index: `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`
- Previous stable (`0.4.50`) backed up on the server as
  `stable.json.bak-20261217-011410`.
- Version `0.4.53` was used because `0.4.51`/`0.4.52` candidate artifacts
  already existed; this makes the ordering unambiguous.
- Local artifacts: `release-0.4.53/firmware/OnePrint-0.4.53-full.bin`,
  `firmware/OnePrint-0.4.53.app.bin`, `ota/OnePrint-0.4.53.espota`, and
  `SHA256SUMS.txt`.

| Artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| full image | 16,777,216 | `a1a09457e6b57a74d9afab208ecfbcebf03a9bcb03dcccef78c578e7b5ed3351` |
| app image | 2,272,624 | `bfb67544bdb00e97d8019361894c10d3ded427204f161496994ccc2eade7266a` |
| OTA package | 2,272,764 | `b0905f0cfbdbdfbc61dbf633c7920863dfe7797a0cb01c4a58cfbaca49a4d19f` |

## Changes

- **Brother brlaser model table.** Added the 101-model
  Owl-Maintain/brlaser table, including `PJL,XL2HB` and PJL-only models, and
  the full-header multi-edit HBP profile. Fuji Xerox DocuPrint P265 dw and
  Lenovo LJ2650DN re-badges are included.
- **Older Brother PCL fallbacks.** Added Gutenprint-derived PCL2, PCL3 and
  PCL6-class fallbacks for older mono Brother models.
- **Brother HL-720/730.** Added the experimental `brother-hl7x0` driver for
  the Ghostscript gdevhl7x HBP/GDI protocol.
- **Gutenprint 5.3.6 additions.** Added HL-5340D and the five color PCL laser
  models HL-2400CeN, HL-2600CN, HL-3400CN, HL-3450CN and HL-4040CN through
  the new `generic-pcl-color` RGB color-laser driver.
- **PackBits buffer fix.** Enlarged the PCL5e, legacy PCL and color row
  compression buffers after the color tests exposed a worst-case expansion
  beyond the previous fixed bound.

## Verification

- `host/bjl_host selftest`: `OK (0 failures)`.
- Gutenprint 5.3.6 Brother list: 48/48 entries match; Owl-Maintain brlaser
  table: 101/101 match. `host/brother_host` reference fixtures remain intact.
- Synthetic HL7x0 300/600 dpi streams decode to the expected rows; the color
  600 dpi test stream decoded to all 3508 non-blank rows matching the expected
  RGB raster.
- N16R8 build: app version `0.4.53`, image 2,272,624 bytes, 46% app slot free.
- QEMU boot smoke: `QEMU_SELFTEST ipp ready`.
- OTA package signature and digest verified locally. The production publisher
  accepted the package; the public HTTPS stable index reports `0.4.53`, and a
  fresh download matches the published size and SHA-256.

## Known limits

- The new Brother model associations and legacy PCL/HL7x0/color profiles have
  synthetic and reference-stream coverage but no per-model physical printing
  acceptance. HL-1250 1200x600 mode 1027 is still not implemented.
- No device was flashed, rebooted or pushed to. No git tag was created and the
  git branch was not pushed to the remote.
