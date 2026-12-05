# HP cold-boot safety implementation plan

> **For agentic workers:** Execute inline with superpowers:executing-plans. No delegation, commits, device operations or pushes.

**Goal:** Enforce the approved model-bound, reviewed-payload-only firmware workflow.
**Architecture:** Portable policy plus ESP-IDF hashing/staging/storage adapter; one operation owner protects flash/USB; attachment generation invalidates stale work. Web requires a target and displays blocked records.
**Tech Stack:** C11, ESP-IDF mbedTLS/PSRAM, native sanitizer harness, TypeScript/Svelte and Node tests.

## Global constraints

Follow docs/superpowers/specs/2026-12-05-hp-coldboot-safety-design.md (user confirmed). Preserve PFW1 layout, partition/NVS/OTA identity and print encoders. Never read actual .env or src/local_config.h. Only metadata/digests, no vendor payloads in Git. Work on fix/hp-coldboot-safety in the existing checkout.

## Task 1: Regression baseline and portable policy
- [x] Add web tests calling uploadPrinterFw with undefined/zero/wrong targets; assert rejection and zero fetch calls; valid 4117/2b17 must be included in URL.
- [x] Run `npm.cmd --prefix web test` and retain expected failures before fixing behavior.
- [x] Add native harness/platform stubs compiling real store logic with synthetic configuration, not local secrets. Exercise POST without PID, wildcard legacy download and malformed PID. Run against old behavior and observe assertion failures.
- [x] Add src/printer_fw_policy.h/.c: strict query decoder/parser, two immutable profiles, exact VID/PID/length/digest admission. Native tests check duplicate/malformed/truncated PID, model and digest mismatch.

## Task 2: Store and USB adapter
- [x] In src/printer_fw_store.c, stage payload before erasing; hash with mbedTLS SHA256; use PSRAM-preferred allocation and fail closed. Write header last, invalidate after flash errors.
- [x] Replace independent flash/USB atomic ownership with one operation enum. Keep status last-upload locking and add attachment generation. Acquire owner before validation; recheck generation and USB identity after raw begin and before writes/completion.
- [x] Separate CRC integrity from model/content eligibility. Return eligible/blocked_reason/model in status. Retain old CRC-valid wildcard records visibly blocked.
- [x] Register policy in src/CMakeLists.txt; wire native targets to host/Makefile and tools/run_tests.sh.
- [x] Native regression checks: rejected uploads preserve bytes/erase count; valid synthetic admission follows hash adapter contract; failures clean owner; header last; spawn failure; reconnect same/different PID and overlap callbacks cannot send wrong firmware. Test digest adapter with standard vectors.

## Task 3: Web and documentation
- [x] Make uploadPrinterFw(file: File, pid: number) runtime-reject unsupported/absent targets before fetch; include explicit PID.
- [x] Add target select to PrinterView.svelte, disable upload until selection, show binding and blocked reason, warn about hash-pinned versions/single slot/P1007-P1008 pending.
- [x] Add rendered workbench cases and server-error visibility. Run Node tests, Svelte check, production build and mobile/desktop mocked workbench.
- [x] Document safe upload/migration limitations and the reviewed hashes without copying binary data.

## Task 4: Verification and review
- [x] Run focused native ASAN/UBSAN and NDEBUG variants; review production diff for lock/generation/error-path bugs.
- [x] Run full native script with GUTENPRINT=1 AIRPRINT=1 WEB=1 in existing Linux diagnostic container, recording preexisting integration failures separately.
- [x] Build fresh isolated S3/QEMU sources without secrets, validate symbols, run QEMU self test when infrastructure permits. Do not claim emulator or hardware acceptance without evidence.
- [x] Run git diff --check and ensure tracked changes contain no archives/vendor blobs/config secrets. Report exact results and incomplete checks. Leave edits uncommitted.

## Execution status — 2026-12-05

All implementation/check-execution steps above have been performed. A checked verification step means it was run and its actual result recorded, **not** that the full suite passed. See `docs/hp-coldboot-validation.md`.

- [x] Focused HP normal/NDEBUG 576/0, genuine-file offline 624/0 and 623/0; web unit/check/build and mocked desktop/mobile pass.
- [x] Both isolated firmware builds and explicit symbol checks pass, with no actual configuration-secret reads.
- [x] Final full native integration was run: exit 1 at browser no-page-errors assertion; protocol/sanitizer/scanner diagnostics retained.
- [x] Fresh QEMU print/web/scan subset was run using an ignored Linux adapter: exit 1; not a full tools/qemu_selftest.sh pass and no emulator OTA/crash coverage.
- [ ] General native integration and QEMU acceptance: still open, not claimed.
- [ ] Physical HP acceptance and vendor-provenance verification: not performed or claimed.
- [x] No commit, push or hardware operations; branch preserved uncommitted.
