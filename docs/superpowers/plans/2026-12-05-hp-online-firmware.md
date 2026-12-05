# HP online cold-boot firmware Implementation Plan

> **For agentic workers:** use superpowers:executing-plans inline. Do not delegate without user authorization.

**Goal:** opt-in automatic S3 download, validated cache and existing USB delivery for two reviewed HP models.
**Architecture:** fixed-source bounded HTTP/NVS adapter, store-owned scheduling/commit, authenticated UI controls. Existing policy hashes and PFW1 layout are unchanged.
**Tech Stack:** ESP-IDF5.5 C/FreeRTOS/NVS/esp_http_client; synthetic host adapters with OpenSSL/ASAN/UBSAN; Svelte5/TypeScript.

## Global Constraints
Use the approved design in ../specs/2026-12-05-hp-online-firmware-design.md. Never read actual .env/src/local_config.h. Preserve unrelated candidate changes. No hardware/commit/push. HTTP source is pinned by payload hash, not authenticated provenance. Only the new consent namespace is added.

### Task 1: Bounded online transport and consent persistence
Files: src/printer_fw_online.c/.h, host/printer_fw_online_host.c, host/printer_fw_online_platform.h.
Interface: `const char *printer_fw_source(uint16_t vid,uint16_t pid)`; `const char *printer_fw_download(const printer_fw_profile_t *, uint8_t *, bool (*progress)(size_t,size_t,void *), void *)`; `bool printer_fw_auto_load(void)`; `bool printer_fw_auto_save(bool)`.
- [x] Write host tests using real adapter code and deterministic HTTP/NVS stubs. Cover source allowlist, exact/short/long/chunked bodies, HTTP redirects/status errors, stalled deadline, callback cancel and cleanup, NVS default/load/commit failures.
- [x] Record initial missing-source/API compile RED accurately (not an assertion RED); subsequent header-error regression has two runtime RED failures, then strict GREEN.
- [x] Implement minimum bounded adapter. Run normal and NDEBUG ASAN/UBSAN GREEN.

### Task 2: Store integration and scheduling
Files: src/printer_fw_store.c/.h, src/main.c, host/printer_fw_host.c, host/printer_fw_test_platform.h, src/CMakeLists.txt, host/Makefile, tools/run_tests.sh, .gitignore.
Interface: `void printer_fw_start(void)` initializes consent/supervisor after wifi_start; `void printer_fw_poll(void)` performs one scheduler tick. Existing maybe_upload API remains the USB callback entry point.
- [x] Add RED tests for default-off, saved opt-in, offline/no attempt, matching cache/no fetch, correct-model download then separate USB worker, detached/mutated/download failure preserving old cache, no erase before digest, maintenance gate failure/release, 60s/three-attempt budget and explicit retry, disable cancellation, overlapping writes/status, persisted-consent failure.
- [x] Extract existing staged commit into shared validated helper without weakening manual-upload validation; implement scheduler/download task/API and progress status.
- [x] Run existing and new focused tests, genuine-file offline checks, normal/NDEBUG sanitizers. Wire production and general host build targets.

### Task 3: Web controls and regression
Files: web/src/lib/target.ts, web/src/views/PrinterView.svelte, web/tests/target.test.ts, web/tests/workbench.mjs.
- [x] Add RED tests for authenticated boolean-only consent API, retry, readable download errors; add mocked mobile/desktop user flows.
- [x] Implement opt-in notice/toggle/progress/retry, nonoverlapping refresh with unmount cleanup, retain manual selection/upload.
- [x] Run `npm test`, `npm run check`, `npm run build` and local Chrome workbench.

### Task 4: Integration verification and documentation
Files: docs/hp-online-firmware.md, docs/hp-coldboot-safety.md, README.md, AGENTS.md.
- [x] Isolated S3/QEMU builds using tracked/new sources and synthetic defaults; symbol checks.
- [x] Full native and available QEMU regression; record exact failures and limits separately from focused results.
- [x] Review diff, verify no secrets/vendor/generated binaries enter changed paths, document source fingerprints and no physical acceptance. Do not commit or release.

## Completion / acceptance note (2026-12-05)

Checked items mean implementation and verification were executed, not that general regressions or physical acceptance passed. Final focused results: adapter 2668/0 and store 1231/0, both normal/NDEBUG; genuine offline files 1279/0 and 1278/0. Added slow-failure cooldown RED (4 failures), then GREEN: cooldown starts after failure and does not affect a newer attachment. Web 27/0 and mocked mobile/desktop controls pass; both isolated builds and symbols pass. Final QEMU image is byte-identical to the observed failing run. General native/QEMU regressions remain unaccepted; exact results are in ../../hp-online-validation.md. Initial test RED was a missing implementation/API compilation failure, not a runtime assertion. Local review only, no independent reviewer, commit, push, customer release or hardware operations.

Final full native rerun used the final 1231/2668-check harnesses and exited 1 at browser no-page-errors. Scanner violations are two (3786/5544 unread bytes); the earlier run had 3786/7307 and must remain separate.
