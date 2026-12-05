# HP online cold-boot firmware: validation record

Date: 2026-12-05 (Asia/Shanghai). Uncommitted candidate on `fix/hp-coldboot-safety`, baseline `7d52a9d`. This supplements, not replaces, [the earlier safety-only record](hp-coldboot-validation.md). Usage and the exact source table are in [the online guide](hp-online-firmware.md).

> Historical baseline: the sections below through the first source-fingerprint table record the pre-correction online candidate. The later **Manual-upload / USB-status review correction** section supersedes its focused counts, build identity and QEMU observations; earlier failures remain evidence, not current-image results.

## Verdict

The opt-in online adapter, cache orchestration and web controls pass focused software tests. **General integration is not accepted and physical validation has not been performed.** This is not a customer release, a new printer-support count, a CAPT fix or proof of vendor firmware provenance. No commit, push, real-board download, USB operation, serial access, flash, OTA, reboot, print or scan was performed.

## Scope, sources and isolation

Only HP1018 `03f0:4117` (129143 bytes) and HP1020 `03f0:2b17` (126151 bytes) use fixed files `sihp1018.dl` / `sihp1020.dl` in the user-provided `http://oleg.wl500g.info/hplj/` mirror. Bounded desktop retrieval on this date matched the preexisting SHA-256 pins:

- 1018: `5aeaca1afb6c9e0baa8f20b70b8b5c49701b6b5a97f1014ad750227d71548cf6`
- 1020: `c14fdf0af84d1df40545eef7c7d4e2e07dd58fe933e14cc7c29697209e87cd01`

This is third-party HTTP, not authenticated vendor delivery or an authorization guarantee. Consent defaults off. No arbitrary URL, redirect, silent hash update or controlled HTTPS service was introduced. P1007/P1008 remain blocked. Research payloads stay in ignored `build/hp-online-source-review/`; they are not source, web assets or OTA contents.

Actual `.env` and generated `src/local_config.h` were not read. The isolated `.pio/hp-coldboot-src` build uses synthetic `.env.example` defaults. Production sources and the exact seven generated web assets are compared byte-for-byte with that build tree. Linux tests use `esp32-print-diagnostic` without a workspace/device mount. No partition/PFW1-layout, existing NVS/auth identity, encoder or USB protocol change was made. New consent is isolated in NVS `printer_fw_auto`, u8 `enabled`.

HTTP uses ESP-IDF5.5 `esp_http_client`; the real adapter is compiled into deterministic HTTP/NVS host mocks. Local installed IDF headers specify `fetch_headers()` returns -1 on error, 0 for chunked/unknown length. All negative results are rejected. Five-second socket timeouts and the checked 45-second deadline do not form a hard realtime upper bound: checks and cancellation occur between blocking calls, which can delay enforcement.

## Red-to-green evidence

- Initial adapter RED was missing-source/API compilation failure, not a runtime assertion failure. Do not represent it as the latter.
- Response-header failure combined with a stale chunked flag: `hp-online-header-red.log`, 2660 checks / 2 failures before fixing the negative-result guard.
- Third successful download exhausting the scheduling budget and blocking delivery: `hp-online-third-attempt-red.log`, 1045 checks / 3 failures before resetting budget/delay after successful acquisition.
- Slow network/USB failures shortened the promised cooldown: `hp-online-cooldown-red.log`, 1231 checks / 4 failures. Cooldown now starts at failure completion and is applied only to the same attachment generation; an obsolete worker cannot delay a new attachment.
- Web API tests were added before the controls; mocked browser tests now actually check consent gating, enable, retry, 64000-byte progress, disable while busy, localized incomplete-download feedback and retained manual upload. An intermediate browser timeout was a wrong expected localized string in the test, not a production failure; corrected to the actual message before the final run.

All named logs are local ignored `build/` evidence, not published artifacts.

## Final focused native tests

Strict flags: `-O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined`; store adds `-Wno-deprecated-declarations -lcrypto`. Run both normal and `-DNDEBUG` builds. Final `build/hp-online-final-focused.log`:

| Executable / case | Normal | NDEBUG |
| --- | ---: | ---: |
| Real HTTP/NVS adapter | 2668 checks / 0 failures | 2668 / 0 |
| Real policy/store orchestration | 1231 / 0 | 1231 / 0 |
| Store plus genuine 1018 file offline | 1279 / 0 | 1279 / 0 |
| Store plus genuine 1020 file offline | 1278 / 0 | 1278 / 0 |

The genuine-file totals include the common store tests; do not add them as independent suites. These tests perform offline manual API write/readback, one-byte tamper rejection and preservation of the prior cache, not physical USB delivery. Synthetic store success cases explicitly replace the computed digest with the reviewed 1018 hash (`digest_mode=1`); they test orchestration, not firmware authenticity. The separate genuine-file cases use actual SHA-256 without substitution. Host critical sections/task scheduling are controlled stubs; deterministic interleavings are not arbitrary threaded-race or FreeRTOS proof.

Coverage includes both fixed sources, forged profile rejection, status/redirect/header errors, exact/short/oversize/chunked completeness, deadline/cancellation/client cleanup, NVS fail-closed/commit errors, default-off and persisted startup, offline matching cache, missing cache fetch followed by a separate USB worker, pre-erase digest/identity validation, generation invalidation, maintenance gates, task/memory/Flash failures, attempt limit/cooldown/manual retry, consent withdrawal during download/payload/header write, retained settings on failed save, busy overlap, strict empty-body controls, wrong-token 401 and non-POST 405.

## Web verification

- `npm test`: 27 passed, 0 failed (`hp-online-final-web-test.log`). Two malformed-JPEG fixture warnings remain in the test output; they are not a real printer result.
- `npm run check`: 0 errors, 0 warnings (`hp-online-final-web-check.log`).
- `npm run build`: success (`hp-online-final-web-build.log`).
- Actual mocked controls in mobile and desktop Chromium workbench: both pass (`hp-online-ui-controls-green.log`). These are browser viewport tests, not a phone or board test. They do not contact the external source.

Background GETs do not overlap and superseded responses are discarded; intervals stop on unmount. Manual upload remains available. Disabling online acquisition is allowed while a download owns the slot, but cancellation is cooperative. Validated cache remains usable offline even when acquisition is off.

## Firmware build and symbols

Both environments are built in the isolated synthetic tree using `pio run -d .pio/hp-coldboot-src -e esp32s3 -e qemu`; see `hp-online-firmware-build.log`.

| Environment | RAM bytes | App flash bytes | Symbol check |
| --- | ---: | ---: | --- |
| esp32s3 | 76052 | 2013635 | 7729 functions, OK |
| qemu | 55564 | 1441519 | 4833 functions, OK |

Final symbol evidence: `build/hp-online-symbols-final.log`. Ten selected production source files and exactly seven web/dist files match the isolated build tree; there are no extra isolated assets.

`tools/gen_symbols.py check` is run against both current ELF/bin pairs. These are software builds, not board execution. No customer OTA package is produced. Single-slot replacement can lose the old cache after a validated replacement begins erasing; header-last/readback is not a dual-slot power-loss transaction.

## General native integration — NOT ACCEPTED

The full command is `PATH=/tmp/oneprint-validation/bin:$PATH BROWSER_EXE=/usr/bin/chromium ASAN_OPTIONS=detect_leaks=1 GUTENPRINT=1 AIRPRINT=1 WEB=1 bash tools/run_tests.sh` in isolated `/tmp/hp-native`. The Linux copy of that script is CRLF-normalized only in the container. The existing fixture adapter supplies an uncompressed installed CUPS PDF and a synthetic missing JPEG; this is not identical to every system's CUPS fixture set. Native generated assets include two obsolete hashed bundles in addition to the current seven; firmware assets are exactly synchronized. Current index uses the current bundle.

Final complete rerun (`build/hp-online-native-integration-final.log`) exits **1**, again at the browser `no page errors` assertion. CAPT 1924/0, ledger 6/6, current store 1231/0 and current adapter 2668/0 pass; all 28 Gutenprint comparisons retain their documented blank padding. IPP1.1 24/0 and IPP2.0 25/0 pass; IPP Everywhere remains 25/1 for JPEG and URF/PWG outputs DIFFER. Final scanner sessions are 0/1/1 = two violations, with **3786 and 5544** unread reply bytes (not the earlier run's 7307). Both current airprint logs still report the `ipp.c:189:5` UBSAN null-argument issue; extracted evidence is `hp-online-native-final-ubsan.log`. Listed general browser workflows finish before the final no-errors assertion fails. Filtered stdout does not establish the exact console-error count or root cause. General-suite results are not sanitizer-clean or accepted.

The preceding online run (`hp-online-native-integration.log`) exited 1 at the general browser `no page errors` assertion after the listed print/scan/files/phone flows. It contained store 1202/0 and adapter 2264/0, predating the final added assertions; the final focused counts above supersede them. Its scanner sessions reported 0/1/1 = two protocol violations (3786 and 7307 reply bytes unread); repeated close-log lines are not additional sessions. Both airprint logs contain `components/airprint/ipp.c:189:5` UBSAN null-argument errors. IPP Everywhere 25/1 (JPEG), URF/PWG DIFFER and those issues are not waived by an overall shell exit status. No unrelated endpoint/encoder patches were made to hide the failures. Current filtered browser stdout is insufficient to assert a precise console-error count or root cause.

## QEMU regression — NOT ACCEPTED

QEMU has no physical USB OTG, printer-firmware slot endpoint or normal network supervisor startup in its alternate app; it cannot accept the online HP path. An isolated Linux-library adapter exercises the available print/web/scan subset, not OTA or crash tests. Fixed emulator ports are distinct from the host reference. Emulator merged images use verified current bootloader/partition/firmware files at offsets 0/0x8000/0x20000, not stale CMake `flash_args` referring to an old project binary.

The final incremental QEMU build links to the same emulator image as the observed run below: re-merging the current outputs and padding to 16MB produces a byte-identical image, SHA-256 `94ed8dd896a987e9ea789a4f2c967b663d513b021e1ec6583cb402d01187c70d`. The new HP store cooldown is not in the alternate app's exercised path. The observed failure below therefore still applies to the current emulator image; it does not test that worker. No duplicate emulator run or physical-HP success is claimed.

An earlier online run (`hp-online-qemu.log`, output `/tmp/tmp.4Kz0E6ptMN`) exited 1 at 600 dpi IPP. IPP1.1 24/0 and IPP2.0 25/0 passed, Everywhere 25/1 remained. IPP300 completed job13 with 623541 bytes and CRC `4e1055b4`, matching the host. Job14 began 600 dpi, then the emulator logged repeated Ethernet receive-buffer allocation failures; the client received zero response bytes. There was no completion marker for job14. The adapter's reported `4e1055b4` was the stale previous-job CRC, not a completed 600 dpi result. Later scan checks were not reached. Do not reuse prior safety-only OOM/scan-violation counts as this run's results. Logs: `hp-online-qemu-serial.log`, `hp-online-qemu-esp.log`.

## Review and remaining acceptance

Local diff/control-flow review only; no independent reviewer was used. Changed-path audit rejects actual config/key paths, vendor archives/payloads and generated binaries. `git diff --check` must be clean. Existing cold-boot safety changes are preserved in this working tree, not silently reset.

Open: general native/browser/UBSAN/protocol failures, QEMU low-memory/600dpi behavior, and separately authorized real S3 cold power-up, online acquisition, cache/offline reuse, consent cancellation, USB re-enumeration and complete physical print acceptance. Do not merge, distribute or claim support for additional printers from these mocks/builds alone.

## Source fingerprints (SHA-256)

| File | SHA-256 |
| --- | --- |
| `src/printer_fw_online.c` | `98d33b9e9eef22b20c7d92bf377a42ea8b58d0467d8491eee7d077ac856a79e7` |
| `src/printer_fw_online.h` | `70c713635ce5190fffee04e00bd0a184b3553d792cbb449f3b7fee29f5100b13` |
| `src/printer_fw_store.c` | `c1fcefbd170c8b11716a94b5c1a2c88040a8bd03b3551bcd0fddd42b2674e0ee` |
| `src/printer_fw_store.h` | `e9b2e4ced6257884000e25982937b852141aa6c91f1c35e3aac3bfc49a7b0aa4` |
| `src/printer_fw_policy.c` | `1eb9bcbf782210ab1c108ccf321b6c134068e350f4a0fce4794816b6dce5bfb6` |
| `src/printer_fw_policy.h` | `c799685e210e54d3bf3c431543a349deabefc00f8264446d018f3b43c4a726bb` |
| `src/main.c` | `e1695335ad8b56cc11ae601264382bfc79956479e4395443b43efb610a801592` |
| `src/CMakeLists.txt` | `9aa750754dafb9b513946d5287551e37351c911a3e843e5e5fcc0e8d5dad36d0` |
| `web/src/lib/target.ts` | `5c4975f1f72d15d01aeb9dec34b5be8f1b287925f39025ae6a0edf32cb285923` |
| `web/src/views/PrinterView.svelte` | `e205ff67c8d2d1711f67af12dcd07dcadfbb0ce8e5b12cd335b4435dbb7d78b3` |
| `host/printer_fw_online_host.c` | `d65e55ba9ee01105f23f957515b3e568f550180682a8a39af338ff6f2d0fae58` |
| `host/printer_fw_host.c` | `f7605e553c8a709cc86089be7a86a75e80feaca2f4f3dffc5cccbb700f55ad22` |
| `web/tests/workbench.mjs` | `ce4b34a9f655b5af6cc7a25e3910bd4d090aad2e9cd4ae48a67a35963952df8b` |


## Manual-upload / USB-status review correction (2026-12-05)

User approved fixing the three review findings. Both manual-path defects predated the new automatic downloader. No hardware operation, deployment, commit or push was performed. No payload, layout, USB protocol, encoder, settings identity or support-count change.

### Changes and regression evidence

1. Manual POST now claims the slot and takes USB then network maintenance gates before receiving/validating/committing. Partial acquisition rolls back only its own gate. All admitted error paths and success release both gates and the owner; asynchronous USB delivery starts only after release. A second busy-state check closes admission state changes. Tests probe competing gate acquisition during receive and payload write, pre-held/failed gates, length/allocation/read/hash/Flash/readback errors and gate-free USB job entry.
2. Receive deadline is checked after blocking reads, after hash finalization and immediately before commit. A last read completing the body after the deadline, or slow hash finalization, now returns HTTP 408 without erasing the previous cache. This is cooperative rejection after the call, not hard-realtime cancellation of a blocked socket. Once a validated Flash replacement begins it is not interrupted by the receive deadline; the single-slot power-loss caveat remains.
3. UI labels cache acquisition separately from USB delivery. `cached` means only “已缓存”. USB uploading, historical failure and historical completion are separate; completion explicitly does not establish printer acceptance or print success. A newly attached device reporting `usb_needs_fw=true` takes priority over an earlier success. No unqualified current-device success is inferred from `last_upload`, which survives detach.

Tracked backend tests against the old production source: **1700 checks / 24 failures** (`build/hp-manual-fix-red.log`). Web helper regression: 27 passed / 1 failed (missing implementation), plus an actual mocked Chromium timeout waiting for the missing completion text (`hp-manual-fix-web-red.log`, `hp-manual-fix-browser-red.log`). These are distinct RED cases, not a claim that a missing-helper assertion alone tests rendering.

Fresh strict `-Wall -Wextra -Werror`, ASAN/UBSAN normal **and NDEBUG** results (`build/hp-manual-fix-focused.log`):

| Case | Normal | NDEBUG |
| --- | ---: | ---: |
| Store/policy | 1554 checks / 0 failures | 1554 / 0 |
| Store plus genuine 1018 offline | 1606 / 0 | 1606 / 0 |
| Store plus genuine 1020 offline | 1605 / 0 | 1605 / 0 |
| Real HTTP/NVS adapter | 2668 / 0 | 2668 / 0 |

Genuine totals include common store checks; synthetic acceptance still explicitly substitutes a policy hash, while genuine-file runs use real SHA-256. No new firmware was fetched. Deterministic mock interleavings are not arbitrary threaded-race proof.

Web: **28 passed / 0 failed**, Svelte **0 errors / 0 warnings**, production build success, actual mocked mobile and desktop Chromium workbench success (`hp-manual-fix-web-green.log`, `hp-manual-fix-web-check.log`, `hp-manual-fix-web-build.log`, `hp-manual-fix-browser-green.log`). Browser assertions cover cached+USB-ok, reattachment needing firmware despite previous ok, USB uploading and USB failure, alongside the existing consent/manual-upload flow. Two existing malformed-JPEG fixture warnings remain in unit output.

### Current isolated firmware and QEMU

Synthetic-config isolated builds: S3 RAM **76052**, app flash **2013883**, **7732** symbol functions OK; QEMU RAM **55564**, app flash **1441695**, **4833** functions OK. Logs: `hp-manual-fix-firmware-build.log`, `hp-manual-fix-symbols.log`. Sixteen selected source/test files and exactly seven generated assets match the isolated tree byte-for-byte. Historical fingerprint JSON is retained separately; new record: `build/hp-manual-fix-fingerprints.json`.

The current image was merged offline using explicit bootloader/partition/application offsets 0/0x8000/0x20000, 16 MB DIO (no stale flash_args). **New QEMU run**, not the earlier stalled run: `build/hp-manual-fix-qemu.log`, retained container output `/tmp/tmp.3xRXcPamGF`, exits **1**. Direct 300/600 test pages match (`ff7b1f0b`, `b10887b8`); IPP 300 matches **623541 bytes**, CRC **4e1055b4**. IPP 600 job 14 has **0 output bytes**, CRC `00000000`, driver-error after 2048 received; the final `QEMU_JOB ... ok=1` is not accepted as successful printing. Web assets/ETag/redirect/live events and 150 dpi scan match. 300 dpi Letter scan is only **607 bytes** vs host **367685**, with out-of-memory after zero lines. Kept-scan rejection is clean, but cleanup has **one violation / 954 unread bytes**. IPP Everywhere remains 25/1 for JPEG. General QEMU is **not accepted**; this alternate app_main does not exercise USB OTG, the HP store endpoint or its supervisor. Emulator OTA/crash subset not run.

Current merged-image SHA-256: `79a371cb838e19923613f6ab51ce16bc6cd7b40492cf603a0fa8cc7d0482e261`.

### Correction source fingerprints (SHA-256)

| File | SHA-256 |
| --- | --- |
| `src/printer_fw_store.c` | `7ee5a668e1e6ea6cd47a05a0e98438ca71b44a545d233edadf1657d9cacaa52a` |
| `web/src/lib/target.ts` | `064b01356129f4eaaef7a0da8559ec7454223a47f9ccfa06e0085bcfbfc38b58` |
| `web/src/views/PrinterView.svelte` | `f05f3bf67094ce57d011dc3027da48c91fdd5524893f920111737a1d1a39c3c0` |
| `host/printer_fw_host.c` | `a422dd4d49c446f9c51344fa0d1618cab479a942032007e3a63d31d14517afde` |
| `web/tests/target.test.ts` | `c99dfd65e910a6f9ebc026115735426448181ace87b67fa4943f4af74711d0f6` |
| `web/tests/workbench.mjs` | `2677b0da3c139e21e0a5af4b54d1d601d7c612c9f018fe84bd66504e66141825` |
