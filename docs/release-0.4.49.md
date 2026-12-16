# OnePrint 0.4.49 release notes

Published to `oneprint.cloud` on 2026-12-16.

## OTA

- Package:
  `1bc54f52fe2483905dece23c00ee7ab103eb934be28103019d01e932803ea2e1.espota`
  (2,254,668 bytes, signed ESPSIGN1 with the production OTA key).
- Version index: `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`
- Previous stable index (`0.4.48`) backed up on the server as
  `stable.json.bak-20261216-191827`.
- Local artifacts: `release-0.4.49/firmware/OnePrint-0.4.49-full.bin`,
  `firmware/OnePrint-0.4.49.app.bin`, `ota/OnePrint-0.4.49.espota`, and
  `SHA256SUMS.txt`.

| Artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| full image | 16,777,216 | `2775f7544acca50940c9cc4cfc516dcb40a08914708ff3aeaf72e1fffaa98fc9` |
| app image | 2,254,528 | `05658c999a07b553357584c8f5c3ebb9cbc187057fa6337e385dae1ef8d9a696` |
| OTA package | 2,254,668 | `1bc54f52fe2483905dece23c00ee7ab103eb934be28103019d01e932803ea2e1` |

## Changes

- **QPDL v3 family association.** 19 Samsung monochrome QPDL v3 models now select
  `samsung-ml191x-252x`; Xerox Phaser 3140 / 3155 use the new
  `xerox-phaser-3140` driver; Dell B1160 / B1163 / B1165 select
  `dell-b1163` (display name updated). See `docs/qpdl-v3-family.md`.
- **SPLC / SPL-C color devices.** The old `SPL` prefix rule no longer makes a
  color SPLC printer select the monochrome `generic-spl2` legacy driver. The
  observed HP Color Laser MFP 178 / 179 identity can now fall through to the
  existing IPP-over-USB path and `generic-ipp-pwg` (URF/PWG color) when its
  USB configuration exposes interface 7/1/4. See `docs/splc-color.md`.
- `CMakeLists.txt` `PROJECT_VER` bumped to `0.4.49`.

## Verification

- Host matcher selftest: `OK (0 failures)` with the local WinLibs GCC (no
  sanitizer runtime installed).
- QEMU boot smoke: `QEMU_SELFTEST ipp ready`.
- N16R8 firmware build: version `0.4.49`, app `0x2266c0` bytes, 46% slot free.
- OTA signed package verified locally (magic, image size, digest, version
  fields, P-256 signature) and published through the production publisher.
- Public HTTPS stable index returns `0.4.49`; the downloaded package matches
  its published size and SHA-256.

## Known limits

- The new model associations are matcher changes only. Physical printing,
  margins and 1200-dpi-only models have not been verified; the encoder still
  uses the ML-1915 geometry (600 dpi).
- The HP Color Laser MFP 178 / 179 path depends on an IPP-over-USB 7/1/4
  interface. No native SPLC color encoder was added; a printer without that
  interface remains unmatched.
- No device was flashed or rebooted as part of this publication, and no git tag
  was created.
