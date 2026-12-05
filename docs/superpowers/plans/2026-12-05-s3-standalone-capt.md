# Standalone S3 CAPT Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox syntax for tracking.

**Goal:** Establish bounded CAPT regression and allocation evidence, fix only demonstrated failures, and record honest compatibility evidence for the four existing profiles.

**Architecture:** Keep printer_driver_t and existing shared CAPT encoder/variant constants. Exercise public callbacks with a native scripted transport, not static production functions. The fixture is a behavioral regression test, NOT an independent protocol oracle.

**Tech Stack:** portable C, test-object compiler allocation redirection, ASAN/UBSAN, Python unittest/JSON, PlatformIO, existing Linux diagnostic container/QEMU adapter.

## Global Constraints

- Approved spec: ../specs/2026-12-05-s3-standalone-printer-design.md (user confirmed 2026-12-05).
- Current checkout/branch only; preserve existing edits. No automatic commit, push, real USB/serial operations, printing, scanning, flashing, OTA or reboot.
- No reading .env or src/local_config.h. Sync only explicitly named nonsecret files.
- Runtime standalone; retain four IDs, VID:PID mapping, 600 dpi monochrome, A4/Letter and valid output. No RAW bidirectional changes or length-format guesses.
- No full-page allocation; distinguish synthetic, matching, independent-reference, emulator and physical evidence.

### Task 1: CAPT public-callback regression harness

Files: create host/capt_host.c; modify host/Makefile.
Consumes printer_driver_find(id), printer_io_t and existing callbacks. Produces host/capt_host [baseline|regressions], exit nonzero on any assertion failure.

- [x] Add bounded packet accumulator (16384 bytes), reply (256), FNV-1a output digest and scripted ACK/status/job ID. Reject unread responses and unexpected commands in the fixture.
- [x] Drive four variants through A4/Letter, one/two pages and one-byte/six-byte/full reply fragments; compare command setup differences and deterministic output signatures captured BEFORE production edits.
- [x] Write short extended-status regression: after job/page begin, return only status0 for CHKXSTATUS; page_end and job_end must fail, without FIRE. Run against original source and save expected failure.
- [x] Fix only the demonstrated missing-field acceptance: status0 requires 2 bytes, CHKXSTATUS needs all consumed counters through offset 34+2. Preserve no-read dry runs. Re-run regression and unchanged healthy baseline.
- [x] Write invalid line-order/state regressions: failed page callback must not become successful padded output in job_end. Observe RED; latch page callback validation failures without changing successful cancel cleanup.

Target command:
```sh
make -C host -s capt_host
host/capt_host baseline
host/capt_host regressions
```

### Task 2: Fault and bounded-memory acceptance

Files: host/capt_host.c, tools/run_tests.sh.
Interfaces: same callbacks; compiler-redirection of malloc/calloc/free only in capt_alloc.o, linked into capt_host. Production allocation APIs remain unchanged.

- [x] Inject each of five allocations; assert NULL, zero output, zero live allocations. Measure A4/Letter successful peak/maximum block and allocation count, assert no allocations added while pages stream.
- [x] Test transport write failure at initialization, page setup, raster, end marker, FIRE and job end; read timeout/disconnect/wrong opcode/invalid length; sync failure. All must propagate failure and free memory, without successful completion after failure.
- [x] Exercise uninitialized/busy/buffer-full/no-paper and bounded terminal waits, RGB/white/grayscale, first/full/final partial bands, multi-packet noisy raster and capability rejection before output.
- [x] Integrate host/capt_host and evidence test in tools/run_tests.sh before launching the full suite; do not edit a running script.

### Task 3: Evidence ledger

Files: create docs/capt-evidence.json and tools/test_capt_evidence.py; modify docs/printer-compatibility.md and AGENTS.md.
Consumes existing driver IDs/identities and exact source SHA256; uses host/bjl_host match to verify identities. Produces four records with identity provenance, variant, conditions and separate validation dimensions.

- [x] Write schema/content tests first: four exact expected IDs, valid source SHA256, native match, encoder status, synthetic transport status, independent reference not established, emulator CAPT not tested, physical not tested. Run before ledger exists (RED).
- [x] Populate existing four primary VID:PID profiles, model names sourced only from local registry; missing IEEE1284/physical identity explicitly null. Do not infer physical compatibility from registry names.
- [x] Verify tests and document independent reference gap, resource numbers, unresolved dual binary/BCD framing ambiguity, RAW limitation and no hardware acceptance.

### Task 4: Verification and review

- [x] Sync exact changed files to esp32-print-diagnostic:/g1810-work; run GUTENPRINT=1 AIRPRINT=1 bash tools/run_tests.sh to a new log. Inspect actual counts/diagnostics, not just exit zero.
- [x] Run pio run -e esp32s3 -e qemu with output logs; check firmware/symbol outcomes.
- [x] Refresh test-only prebuilt flash from the new QEMU build and run existing isolated adapter. Record real job completion vs stale previous-job CRC; preserve failures and checks not reached.
- [x] Review only this scope's diff; update this checklist and compatibility notes with exact results. No commits. Do not call incomplete QEMU or hardware validation complete.

## Execution record

Implementation started after explicit user confirmation, 2026-12-05. Earlier catalog/Gutenprint/QEMU results remain historical, not acceptance of this scope.


### Final execution and review record (2026-12-05)

- Task 1 RED: 6 failures in 9 checks; GREEN: 9/9. The pre/post healthy baseline logs compare identically. Only the two demonstrated error-handling defects changed in production.
- Tasks 1/2 final fixture: 1400 checks, 0 failures with ASAN/UBSAN; five allocation failure points, all existing variants and both paper sizes. This is a synthetic public-callback regression, not an independent protocol oracle.
- Allocation injection deviation: GNU linker --wrap was initially used, then replaced after self-review because Apple ld does not support it. Only the test object compiles the production source with renamed allocation functions. Both versions passed 1400 checks; no macOS execution is claimed.
- Task 3: ledger tests first failed 5/5 without the ledger, then passed 5/5. Four local registry profiles only; no physical or independent-reference upgrade.
- Task 4: final full native command exited 0, log /tmp/capt-standalone/full-native-final.log. 28 Gutenprint comparisons match with documented blank padding. IPP 1.1 24/0, 2.0 25/0; Everywhere 25/1 (unsupported JPEG). URF/PWG still differ. Scanner cleanup: three affected sessions with 1+1+2 = 4 violations. UBSAN reports ipp.c:189:5 null argument in airprint.log and airprint-cancel.log. Full native sanitizer/protocol conformity is NOT established.
- Both firmware builds and symbol checks succeeded. Fresh isolated QEMU run exited 1; IPP 600 aborted, scan 300 OOM and scan cleanup violation remain failures. Detailed results are in docs/capt-validation.md.
- Self-review and source-hash correspondence completed; no independent agent review is claimed. Existing edits preserved. No commit, push or physical operation.

### Acceptance still open (not implementation checklist completion)

- [ ] General QEMU complete pass: current isolated adapter exits 1.
- [ ] Full native protocol/sanitizer conformity: known JPEG/URF-PWG/scanner diagnostics and ipp.c UBSAN warning remain.
- [ ] Independent CAPT reference and real-device acceptance for the four profiles.
- [ ] Approximately 6000 actually working standalone printer models.
