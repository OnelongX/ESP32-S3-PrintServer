# OnePrint Branding Implementation Plan

> **For agentic workers:** Use superpowers:executing-plans inline. No subagents requested. Steps use checkbox syntax for tracking.

**Goal:** Rename customer-visible branding to OnePrint without breaking stored settings or trusted OTA upgrades.

**Architecture:** Change existing UI text and committed defaults in place; leave transport, protocol output, persistence and OTA identity untouched. Use isolated source/configuration for firmware builds and customer artifacts.

**Tech Stack:** Python unittest, Svelte/TypeScript/Vite, Playwright, portable C tests, PlatformIO ESP-IDF and QEMU.

## Global Constraints
- `OnePrint`, `oneprint.local`, `OnePrint-Setup-XXXXXX` are the approved outward names.
- Preserve `.env` overrides and NVS names; do not read local secrets.
- Keep `usb_host_probe`, `ESPPRINT/N16R8/1`, `ESPPRINT/QEMU/1`, `Esp32PrintBridge.OTA.P256.v1`, public key, partition table, API and print-stream bytes unchanged.
- Version `0.3.29-oneprint`; do not overwrite the prior OTA package, sign with a replacement key, flash, commit or push.

### Task 1: Configuration / compatibility contract
Files: create `tools/test_branding.py`; modify `.env.example`, `src/wifi.c`, `CMakeLists.txt`, `tools/run_tests.sh`.
- [x] Write tests for OnePrint defaults, synthetic custom overrides, SSID MAC format/32-byte limit, and fixed project/profile/key/NVS identifiers.
- [x] Run `python tools/test_branding.py -v`; observe failures for old names.
- [x] Set `.env.example` to `PRINTER_NAME=OnePrint` and `HOSTNAME=oneprint`; set SSID literal to `OnePrint-Setup-%02X%02X%02X`; set project version to `0.3.29-oneprint`; add `python3 tools/test_branding.py` to host suite.

### Task 2: UI / current documentation
Files: `web/index.html`, `web/src/App.svelte`, `web/src/components/Sidebar.svelte`, `web/src/views/WorkbenchView.svelte`, `web/public/usb-diagnostics.html`, `src/wifi_portal.c`, `src/web_ota.c`, `web/tests/workbench.mjs`, `README.md`, `README.zh-CN.md`, `docs/banner.svg`.
- [x] Add browser assertions that titles end in OnePrint, sidebar/home branding is visible, navigation titles update, and USB diagnostics uses OnePrint on mobile/desktop. Observe old-build failure before implementation.
- [x] Replace only outward branding; retain generic Chinese descriptive/error text and internal job/protocol strings.
- [x] Update current setup/host examples and explain saved-name/build overrides. Retain build output names tied to internal project identity and all GitHub URLs/history.
- [x] Run `python tools/test_branding.py -v`, `npm run check`, `npm test`, `npm run build`, and mocked-browser workbench tests.

### Task 3: Integration / artifact validation
- [x] Copy only tracked sources + edits to an ignored isolated build directory; reuse public managed dependencies and generated web assets, not local secret config.
- [x] Run `GUTENPRINT=1 AIRPRINT=1 SKIP_FIRMWARE_BUILD=1 bash tools/run_tests.sh` in the diagnostic container.
- [x] Run PlatformIO `esp32s3` and `qemu` builds in the isolated source and verify symbol tables; run bounded existing QEMU print checks. Report failures honestly.
- [x] Generate a OnePrint-named manual OTA bin/ZIP, if builds succeed; validate ESP image checksum/hash/profile/version, ZIP contents and SHA256.
- [x] Review diffs for scope and secret/protocol/persistence changes; record results. Leave work uncommitted and do not operate a board.


## Execution / validation record — 2026-12-05

The approved branding changes are implemented, not committed. No board connection, serial operation, flash/OTA, reboot, physical print/scan, push or customer delivery was performed.

### Passing evidence
- TDD: branding tests failed on old outward names (8 tests, 9 failing assertions/subtests); original browser build failed the new home-title assertion. Current branding tests: 8/8.
- Web: `npm --prefix web run check` has 0 errors/warnings; unit tests 22/22; production build succeeds. Mocked-origin `web/tests/workbench.mjs` passes on both mobile and desktop, including titles, visible brand and diagnostics. No physical device is used.
- Full native `GUTENPRINT=1 AIRPRINT=1 SKIP_FIRMWARE_BUILD=1 bash tools/run_tests.sh` exits 0: CAPT 1924/0, evidence ledger 6/6, branding 8/8, catalog 15/15; 28 Gutenprint command comparisons retain the documented blank padding.
- Clean isolated PlatformIO `esp32s3` and `qemu` builds succeed. Symbols: S3 7325 functions and QEMU 4832 functions, both verified. Firmware source snapshot and current web assets were compared byte-for-byte before this results-only plan update.
- QEMU direct test-page CRCs independently compared to native: 300 dpi `ff7b1f0b`, 600 dpi `b10887b8`. IPP300 CRC matches `4e1055b4`.
- Manual OTA package `build/ota-0.3.29-oneprint/OnePrint-esp32s3-n16r8-0.3.29-oneprint-ota-manual.zip` generated. App-only bin is 1,924,128 bytes, SHA256 `2632d7dcceeba7da93db44aadc11efe3e712347b6856088f0f4baeb49225bd5f`. ESP checksum, built-in SHA256, S3/project/N16R8/version descriptor, partition size and exact ZIP allowlist verified; independent esptool image_info also validates checksum/hash. ZIP contains only bin, README, manifest and SHA256SUMS. Original signing CNG key is unavailable; no key/trust-anchor replacement and no .espota. Manifest explicitly records HEAD plus uncommitted source overlay and source snapshot SHA256.
- Previous 0.3.28-capt package is untouched; its bin SHA256 remains `8d1e95ac046a5ad91d87520dd15670290ce36cb8dbd8c05ad7fb138081bb58b4`.

### Incomplete / non-passing checks (not hidden)
- Native exit 0 is not a universal pass: IPP Everywhere 25/1 (unsupported JPEG), URF/PWG DIFFER, `ipp.c:189:5` UBSAN in airprint/airprint-cancel logs. This run has 3 scanner cleanup violations across 3 sessions (1 each); earlier runs recorded 4, so no exact-count parity or cleanup fix is claimed.
- Unmodified `WEB=1` runner initially stops because Linux CUPS ships a plain PDF instead of gzip and no color.jpg. A test-environment-only gunzip adapter passes through the plain PDF and supplies an explicitly synthetic gradient JPEG; Chromium's expected Chrome path is a symlink. Repository scripts/tests are not weakened. Adapted runner and direct full-output e2e both exit 1: all logged functional steps (printing, scanning, files, process, phone navigation) execute, but final `no page errors` assertion fails on 404 console errors. Separate host probes confirm `/update/status`, `/api/printer-fw` and `/api/settings/printer-queues` return 404; host backend was not modified in this branding task. Do not call complete host e2e a pass. Container screenshots also lack CJK system fonts; DOM assertions, not those glyphs, establish text correctness.
- Current prebuilt QEMU adapter exits 1. Output `/tmp/tmp.K0LWRWI4Un`: IPP600 times out with repeated OpenEth receive-buffer allocation failures. Its displayed CRC `4e1055b4` is the preceding 300 dpi job, NOT a completed 600 dpi result. Web/scan checks are not completed. Adapter excludes debug-server/OTA/core-dump tests requiring the other toolchain. Only the exact validation QEMU PID was stopped after exit; general QEMU remains unaccepted.
- This is a rename candidate, not new driver support, CAPT/G1810 physical acceptance or a customer-ready stable release.

### Scope / logs
- Printer encoder/protocol code, public key, partition table and settings persistence have no diff. Internal project/profile/key/API identifiers intentionally retain their old names; historical evidence and QEMU synthetic fixture are untouched. Saved/custom names continue to take priority.
- Ignored local logs: `build/oneprint-firmware-build.log`, `build/oneprint-native.log`, `build/oneprint-web-unit.log`, `build/oneprint-workbench.log`, `build/oneprint-qemu.log`, `build/oneprint-qemu-summary.txt`, `build/oneprint-web-e2e-full.log`, `build/oneprint-web-host-adapted.log`.
- Source snapshot used for both isolated builds: `build/oneprint-current-source.tar`; it contains selected tracked sources plus the new regression/spec/plan, no private .env or generated local_config.h. This execution record is a documentation-only update after that snapshot.

### Subsequent local commit authorization — 2026-12-05
- After the above implementation and validation report, the user explicitly requested a local Git commit. Earlier no-commit statements describe the original implementation scope, not this later authorization.
- Commit only the branding source, tests and documentation. No push, hardware operation or customer delivery is authorized. Existing ignored OTA artifacts keep their original dirty-snapshot provenance; do not relabel them as a clean-commit build.
