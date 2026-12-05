# HP / USB-IP integration validation — 2026-12-06

User requested a local merge of `fix/hp-coldboot-safety` (`2ded5b7`) into
`main` (`17322cc`). This is source integration, **not customer-release acceptance**.
Previously recorded general-native, QEMU and physical-acceptance gaps remain open.

## Integration decisions

- Retain main's USB print/scan FIFO gate, experimental USB/IP, and promotional site.
- Include HP policy, store and online acquisition sources and HTTP client dependency
  alongside USB/IP sources; retain both sets of native harness targets.
- Start the HP firmware supervisor only outside USB/IP mode so the local printer
  owner and USB/IP owner do not compete for the USB device.
- Retain the HP documentation, plus USB/IP exclusivity/default-off/TCP 3240 and
  main's queue behavior in both READMEs. Document actual version `0.3.31-queue`.
- The existing scanner browser assertions still expected the pre-queue disabled
  button and old warning. The first merged run timed out at that assertion. Update
  only those assertions to require enabled submission and the queued-scan hint;
  do not change production scanning behavior to satisfy an obsolete test.

## Fresh focused checks

- HP store/policy: **1554 checks / 0 failures**, normal and NDEBUG.
- Real HTTP adapter: **2668 / 0**, normal and NDEBUG.
  Both compiled with `-Wall -Wextra -Werror`, ASAN and UBSAN. Synthetic fixtures
  remain synthetic; genuine vendor payloads were not downloaded in this run.
- USB/IP wire and session harnesses pass (fake USB, not physical compatibility).
  Existing strict-aliasing warnings in the session build are not suppressed.
- CAPT evidence ledger **6/6** on Linux after building its matcher; the earlier
  Windows invocation lacked the native `bjl_host` executable.
- Branding **8/8**; web unit tests **29/29**; Svelte **0 errors / 0 warnings**;
  production web build succeeds (two existing malformed-JPEG fixture warnings).
- Mocked Chromium workbench: **mobile and desktop pass**, including HP controls
  and updated scan admission assertions. The whole origin is mocked, not a board.
- Synthetic-public-default isolated firmware builds succeed for S3 and QEMU.
  S3: RAM 77084 bytes, app flash 2027927 bytes; QEMU: RAM 55668, flash 1445047.
  Selected integration sources and all seven packed asset inputs match the tree.
- Additional synthetic `USBIP=1`, `MODE=normal` S3 configuration builds successfully:
  RAM 77084 bytes, app flash 2028011 bytes. This is compile coverage only.

## Complete native regression: NOT accepted

`GUTENPRINT=1 AIRPRINT=1 WEB=1 bash tools/run_tests.sh` exits **1** at the
headless-browser `no page errors` assertion. Before that failure: CAPT **1924/0**,
HP **1554/0**, adapter **2668/0**, both USB/IP harnesses pass, and all **28**
Gutenprint comparisons retain their recorded blank-padding differences.

Other diagnostics remain: IPP Everywhere **25 pass / 1 fail** (JPEG), URF/PWG
outputs DIFFER, and three scanner-cleanup violations across sessions (one plus
two violations; first unread counts 3786 and 7307). `ipp.c:189:5` UBSAN null
argument diagnostics occur in `airprint.log` and `airprint-cancel.log`.
This is neither a fully passing nor sanitizer-clean suite.

## Current-image QEMU subset: NOT accepted

Run the adapted print/web/scan subset using the freshly built image, explicit
bootloader/partition/application offsets 0/0x8000/0x20000, 16 MB DIO, and fresh
emulated flash (SHA-256 `2eac209a82e4eb2fe48d294e1b5e3012867b52140e8ef7f34e5ada19ad1d4aa7`). Output retained in container `/tmp/tmp.uAncbOYK34`; exits **1**.

- Direct 300/600 dpi CRCs match (`ff7b1f0b`, `b10887b8`); IPP 300 matches
  623541 bytes / `4e1055b4`.
- IPP 600 job 14 fails `driver-error`: 2040 received, zero output / `00000000`;
  the logged `ok=1` does not establish printing success.
- Web assets/ETag/redirect and live events pass. A4 150 dpi scan matches host.
- Letter 300 dpi scan fails OOM after zero lines: 607 bytes vs host 367685.
  Kept-scan rejection is clean; cleanup has one violation / 954 unread bytes.
- IPP Everywhere still 25/1. No emulator OTA/crash subset, physical USB/IP,
  vendor Windows-driver, printer-firmware acceptance or real print/scan checks.

Ignored local evidence: `.pio/merge-firmware-build.log`, `.pio/merge-native.log`,
`.pio/merge-qemu.log`, `.pio/merge-usbip-build.log`. No real configuration or secrets were read; no hardware,
serial, physical printing/scanning, flashing, OTA or reboot was performed.
No binaries or printer firmware payloads belong in the merge commit.
