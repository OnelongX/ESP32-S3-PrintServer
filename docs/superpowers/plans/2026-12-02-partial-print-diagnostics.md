# Partial-print Diagnostics Implementation Plan

> For agentic workers: implement inline with a failing host integration test before production changes.

**Goal:** Leave enough read-only evidence in `/api/state` to isolate the next interrupted image job.

**Architecture:** Per-job counters and a bounded failure-stage string live in the existing AirPrint job ring. HTTP input, raster callbacks, driver finalization, and the final result each populate only their respective counters. Avoid persistent image data or changes to the raster stream.

**Tech Stack:** ESP-IDF/portable C, Python 3 host test, Docker `node:24-bookworm` (GCC/make), PlatformIO.

## Global Constraints
- Do not flash, OTA, reboot, or send physical print jobs.
- Do not read `.env` or `src/local_config.h`.
- Preserve preexisting source changes; this directory is not a Git repository.

### Task 1: Reproduce and diagnose truncated transport on host
- [x] Add `tools/test_print_diagnostics.py` that starts the host server, posts a valid URF job, a truncated URF job and an injected backend write failure, and asserts the truncated input exposes a read failure, incomplete lines, unread body bytes and output bytes; the backend failure reports a write error; the valid job completes.
- [x] Run the new test against the baseline host server; verify it fails because diagnostic fields are absent.
- [x] Add job-local counters/stage at the HTTP input, raster callbacks, and printer driver finalization boundaries in `components/airprint/airprint.c`; expose bounded numeric diagnostics in recent-job JSON and log one concise summary on aborted jobs.
- [x] Rebuild and rerun the test; check success and no regression of complete jobs.

### Task 2: Build verification and handoff
- [x] Run host tests in Docker if feasible, and PlatformIO firmware compilation for both environments.
- [x] Record exact outcomes and any missing tool limitations; do not claim the physical symptom is fixed before one authorized print test.

## Verification notes

The host regression and ESP32-S3/QEMU builds passed in the original non-Git workspace. The user approved flashing the diagnostic build and reported the original image printed completely. Full QEMU runtime self-test was not run.
