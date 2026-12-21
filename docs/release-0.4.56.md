# OnePrint 0.4.56 release notes

Published to `oneprint.cloud` on 2026-12-22.

## OTA

- Package: `11c107b8e578ec5cd2cc83d9680c9ad49751afdfbbb3a3f156b1b87dcc83a551.espota`
  (2,279,852 bytes, signed ESPSIGN1 with the production OTA key).
- Version index: `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`
- Previous stable (`0.4.55`) backed up on the server as
  `stable.json.bak-20261222-002847`.
- Local artifacts: `release-0.4.56/firmware/OnePrint-0.4.56-full.bin`,
  `firmware/OnePrint-0.4.56.app.bin`, `ota/OnePrint-0.4.56.espota`, and
  `SHA256SUMS.txt`.

| Artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| full image | 16,777,216 | `9c595442d3bf343e1c8364472a98adc3b8b921fc96859a3af1bc46f08a8f0f3a` |
| app image | 2,279,712 | `4ce2a1ccfa8fc991c25bdade05ae3cb16ee831d749aba5dc9cc4c5a0c4f8a12f` |
| OTA package | 2,279,852 | `11c107b8e578ec5cd2cc83d9680c9ad49751afdfbbb3a3f156b1b87dcc83a551` |

## Changes

- **HP LaserJet 1020-family 300 dpi input.** The classic `hp-zjstream`
  driver now advertises `{300, 600}` dpi in ascending order, keeping
  600 dpi as the IPP default and exposing URF `RS300-600`. A 300 dpi
  source is scaled to the full native 600 dpi row and each source row is
  repeated twice, then passed through the existing Floyd-Steinberg
  dither and JBIG encoder. This follows the input mode used by the
  PrintBridge HP1020 Plus reference without copying its code. The 600 dpi
  path remains byte-identical to the pre-change fixture.
- **HP LaserJet 1022n / 1022nw PID fallback.** `03f0:2d17` and
  `03f0:3017` now select `hp-zjstream` without requiring an IEEE-1284
  model string. They share the 1022 encoder and require no startup file.
- **Tests and documentation.** Added host identity cases for the six
  PrintBridge HP1020-family models, 300 dpi header/CRC/URF checks, a
  600 dpi CRC lock, and the
  `docs/printbridge-hp1020-family-coverage.md` cross-check.

## Verification

- `host/bjl_host selftest`: `OK (0 failures)`.
- 600 dpi native fixture unchanged:
  `0bf76ef59650552ac5e2d08b72a2b3de470078f8de5d80441a5ce2ab1698a07d`
  (CRC32 `0x130f172a`).
- 300 dpi upscaled fixture CRC32 `0x5401f27e`; a separate manual
  `jbgtopbm` decode produced 4992 x 7016 with 877,981 black pixels.
- Preflight subset (`-SkipTray -SkipSign -SkipWeb -SkipQemu`): static
  budgets, host USB/IP tests, normal build and USB/IP build passed
  (4 passed, 0 failed, 7 skipped).
- QEMU boot smoke: `QEMU_SELFTEST ipp ready`.
- OTA signature verification passed. The production publisher accepted
  the package; the public HTTPS stable index reports `0.4.56`, and a
  fresh public download matches the published size and SHA-256.

## Known limits

- No physical HP1020/1018/1022 printing or cold-boot firmware test was
  performed for this release.
- The preflight run skipped tray, web, host-full, OTA-sign and QEMU-full
  optional steps; the release OTA itself was signed and verified by the
  release script and public download check.
- No device was flashed or rebooted; no git tag was created and the branch
  was not pushed.
