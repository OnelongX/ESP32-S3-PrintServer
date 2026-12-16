# OnePrint 0.4.54 release notes

Published to `oneprint.cloud` on 2026-12-17.

## OTA

- Package: `f4e1bbcc62f8608a2f81d327702c190d26b1eb5b8cf77814d2979bb2e7017eb1.espota`
  (2,277,692 bytes, signed ESPSIGN1 with the production OTA key).
- Version index: `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`
- Previous stable (`0.4.53`) backed up on the server as
  `stable.json.bak-20261217-024242`.
- Local artifacts: `release-0.4.54/firmware/OnePrint-0.4.54-full.bin`,
  `firmware/OnePrint-0.4.54.app.bin`, `ota/OnePrint-0.4.54.espota`, and
  `SHA256SUMS.txt`.

| Artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| full image | 16,777,216 | `2166d3864582ed4a9c2fda940399779154c6578381f6d6dbeeb670aed5dee2c0` |
| app image | 2,277,552 | `daedc1bd15788f414c3e77842751eff131c6b187b0b434343234af1c7b96080a` |
| OTA package | 2,277,692 | `f4e1bbcc62f8608a2f81d327702c190d26b1eb5b8cf77814d2979bb2e7017eb1` |

## Changes

- **HP DeskJet 1110 series.** Added the missing `hp-deskjet1110` profile seen
  in the cloud log (`03f0:df11`, `DeskJet 1110 series`,
  `CMD:PCL3GUI,...`). It is a print-only 600 dpi RGB PCL3GUI2/Mode 10 encoder
  ported from HPLIP 3.26.4 `PyramidRefresh15`. It matches the six HPLIP
  DeskJet 1110-family names and requires a PCL3GUI/PCL3GUI2 command token.
  The HPLIP ErnieFilter quality filter is not ported; draft 300 dpi, photo
  1200 dpi, borderless and duplex are not offered. See
  `docs/hp-deskjet1110-pcl3gui2.md`.
- **HP Laser MFP 1136-1139 / 1188.** The observed `03f0:079e` identity now
  selects `hp-laser-mfp-1136-1188` instead of the wrong `generic-spl2`.
  This profile follows SpliX's newer special-bandwidth QPDL v3 group:
  1200 dpi, 12.5 pt `HWMargins`, A4 1216-byte / Letter 1248-byte bands,
  128-row bands and blank-band skipping.
- The unknown logged `8866:0100` was identified as the Jiabo GP-L80180I
  80 mm ESC/POS receipt printer; that pair was already bound to
  `thermal-escpos-80` in commit `2dd1c32` and was in 0.4.53. The older logs
  for LQ-630K, MFC-7380, HP 1020 and HP Color Laser MFP 178/179 predate
  fixes already included in 0.4.53 or remain hardware-path dependent.

## Verification

- `host/bjl_host selftest`: `OK (0 failures)`.
- New HP tests: 4/4; Dell B1163 QPDL regression: 3/3; web tests: 52/52.
- HP1136 synthetic fixture: 1200 dpi QPDL v3, 9728-pixel bands, two
  non-blank bands per page and 44,800 expected black dots.
- HP1110 test page: PCL3GUI2 framing and 6602 `Esc*b<n>W` rows. A temporary
  oracle compiled HPLIP 3.26.4's original `Mode10.cpp`, `Compressor.cpp` and
  `Processor.cpp`; 18 varied synthetic rgb rows matched our Mode 10 output
  byte-for-byte with zero mismatches.
- N16R8 build: app version `0.4.54`, image 2,277,752 bytes, 46% app slot free.
- QEMU boot smoke: `QEMU_SELFTEST ipp ready`.
- OTA signature and digest verified locally. The production publisher
  accepted the package; the public HTTPS stable index reports `0.4.54`, and a
  fresh download matches the published size and SHA-256.

## Known limits

- No physical printing acceptance for either new HP profile. The HP1110
  profile omits HPLIP's ErnieFilter and supports only Normal 600 dpi, A4 and
  Letter. The HP1136 profile is verified only by synthetic QPDL streams.
- The other SpliX special-bandwidth models and HP Color Laser MFP 178/179
  native color operation are not included; the latter still depends on its
  IPP-over-USB 7/1/4 path.
- No device was flashed or rebooted, no git tag was created, and the branch
  was not pushed.
