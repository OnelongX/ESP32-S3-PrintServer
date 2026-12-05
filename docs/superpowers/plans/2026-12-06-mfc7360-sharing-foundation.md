# MFC-7360 sharing foundation implementation plan

> For agentic workers: execute inline with superpowers:executing-plans and test-driven-development. Steps track this host-only stage; they do not authorize integration or hardware use.

**Goal:** Build and exercise a conservative protocol observer and USB sharing arbiter for MFC-7360 (`04f9:024d`), with the persistent mount independent of the print job grant.

**Architecture:** A bounded, incremental HBP parser reports the first complete framed job. A single-task arbiter tracks a bounded FIFO, independent mount and job identity, and an outstanding transfer across cancellation or detach. Callers must supply verified safety evidence before release. A fake transport drives the same interfaces asynchronously without any real printer or USB/IP socket.

**Constraints:** No runtime startup, firmware configuration, network handling, model expansion or device changes. No full-job spooling and no elapsed-idle handoff. No real captures, flash, OTA, reboot, print, scan or deployment. Actual Windows driver behavior is a later gate, not inferred from reference fixtures.

## A1 — protocol observer

- [x] Add `host/mfc7360_shared_host.c` parser cases: split at each byte of a multi-page job, literal EOJ/UEL in band bytes, adjacent jobs, malformed/oversize length and truncated footer. Also read the PRN outputs of `host/brother_host`; use the existing decoder to verify the generated encoder output independently.
- [x] Run the focused test using direct strict C compilation in the isolated Linux tree, with an intentionally inert parser for the initial RED. The first well-formed job must fail to end.
- [x] Implement `src/mfc7360_boundary.{h,c}`. `mfc7360_boundary_feed(state, bytes, len, &consumed)` stops at the first matching EOJ plus final UEL and line ending; on unknown input rejects and latches until explicit reinitialization. Parse only the recognized PJL/PCL setup and use length fields to skip binary bands. The consumed count is a prefix length, not delivery evidence.
- [x] Run normal and `-DNDEBUG` `-Werror` ASan/UBSan builds against reference-shaped synthetic input and all three real encoder fixtures.

## A2 — arbiter and fake USB

- [x] Extend the C harness with fake completion steps. Assert remote import stays present across local/remote/local printing, remote IN cannot read a local response, cross-source cancel cannot act, draining waits for callback, and stale callbacks/tickets cannot reach a replacement device. Exercise busy, cancellation, scan, maintenance, expiry and rejection paths.
- [x] Compile the test first with an inert arbiter and observe an admission assertion fail.
- [x] Implement `src/mfc7360_share.{h,c}`. Typed jobs and unique tickets gate operations; generation and transfer IDs gate callbacks. For tracked remote OUT, inspect the prefix before dispatch and advance only on exact successful completion, with a single in-flight transfer. `finish` requires validated protocol/reply isolation evidence; unknown input/outcome or dirty cancellation quarantines instead of timing out to idle. No mount disconnect occurs as a normal scheduler action.
- [x] Run strict focused sanitizer builds, then wire the host target into `host/Makefile`, `tools/run_tests.sh` and the executable ignore list. Run the host regression and record exactly what passed in `docs/mfc7360-sharing-foundation.md`. Inspect the file list for any runtime-wiring edits; if none, QEMU firmware behavior is unchanged and this stage does not require a new image.

## After this stage

Do not wire the arbiter into the ESP32 production path until real model/driver evidence establishes remote print job framing, endpoint IN ownership, status polling, resets, cancellation and USB/IP client timing. The model's explicit safe-release signal is not an implementation of that evidence. The final feature requires physical USB/IP mount retained across mobile and PC print sequences.
