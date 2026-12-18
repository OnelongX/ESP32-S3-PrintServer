# OnePrint 0.4.55 release notes

Published to `oneprint.cloud` on 2026-12-19.

## OTA

- Package: `09542242a3224cf87a1c46fe49fd0a37a6d6f997c557ff5241ad927839b91ef6.espota`
  (2,278,604 bytes, signed ESPSIGN1 with the production OTA key).
- Version index: `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`
- Previous stable (`0.4.54`) backed up on the server as
  `stable.json.bak-20261219-000615`.
- Local artifacts: `release-0.4.55/firmware/OnePrint-0.4.55-full.bin`,
  `firmware/OnePrint-0.4.55.app.bin`, `ota/OnePrint-0.4.55.espota`, and
  `SHA256SUMS.txt`.

| Artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| full image | 16,777,216 | `0aa0ef3fd9697e05875c44e68db9dcb4bbb71f74d1a5a051f8bc0e8ea93de876` |
| app image | 2,278,464 | `c1dde6699c990d56a49b90fd178c96667fd887368fee7ad1375f2ca0616b6118` |
| OTA package | 2,278,604 | `09542242a3224cf87a1c46fe49fd0a37a6d6f997c557ff5241ad927839b91ef6` |

## Changes

- **CAPT failure diagnostics.** The CAPT driver now records the failure
  phase as static labels in the existing USB diagnostic ring:
  `capt_send`, `capt_read`, `capt_timeout`, `capt_opcode`, `capt_len`,
  `capt_short`, `capt_jobid`, `capt_reject`, `capt_wait_ready`,
  `capt_wait_buffer`, `capt_wait_received`, `capt_wait_out`,
  `capt_wait_complete`, `capt_no_paper` and `capt_state`. `a` carries the
  CAPT opcode/state and `b` the error or small detail. The server report
  schema is unchanged.
- **Control-transfer STALL handling.** Optional `GET_PORT_STATUS` and
  `SOFT_RESET` control requests are marked unsupported after a failed
  control transfer (STALL) and are not retried until reattachment. This
  stops the previous 32 recurring `transfer a=0 b=4` events from flooding
  the diagnostic ring. Control failures now identify the request
  (`ctrl_port_status`, `ctrl_soft_reset`, etc.).
- **IDENT timing.** ESP firmware waits one second after `CAPT_IDENT` before
  the first status query, matching the captdriver LBP2900/LBP3000 prologue.
  Host fixtures keep the zero-delay timing.

## Verification

- `host/capt_host`: 1,940 checks / 0 failures.
- CAPT simulator tests: 2/2, byte baselines unchanged.
- `host/bjl_host selftest`: `OK (0 failures)`.
- N16R8 build: version `0.4.55`, app `0x22c440` bytes (2,278,464), 46% app
  slot free.
- QEMU boot smoke: `QEMU_SELFTEST ipp ready`.
- OTA signature and digest verified locally. The production publisher
  accepted the package; the public HTTPS stable index reports `0.4.55`, and
  a fresh public download matches the published size and SHA-256.

## Known limits

- No physical LBP2900 print acceptance yet; the first purpose of this build
  is to get phase-specific diagnostics from a real device. Further
  captdriver pacing changes remain unproven and were not made.
- No sanitizer runtime on the local WinLibs toolchain.
- No device was flashed or rebooted, no git tag was created, and the branch
  was not pushed.
