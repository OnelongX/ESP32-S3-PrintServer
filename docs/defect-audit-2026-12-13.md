# Defect audit 2026-12-13 (BUG-01 .. BUG-06)

Scope: the external six-item audit against `oneprint-main-integration` at
`2dd1c32` (0.4.43). Each item was checked in the code before any change; the
verdicts below quote the current implementation, not the audit's description.

## Status table

| Item | Audit claim | Current code | Verdict |
| --- | --- | --- | --- |
| BUG-01 | canned bulk IN freed while in flight on hot-plug / Smart Install reset (UAF) | `in_inflight` atomic, `in_submit()` re-submit guard, `abort_endpoint()`, bounded reaping loops, but `release_device()` freed `s_p.in` without checking the flag and there was no unified teardown state | **partly real** — hardened here |
| BUG-02 | 8 MB PSRAM whole-page precompression pool overflows; no page/job end on abort | `canon_capt.c` has no `heap_caps_malloc`/`MALLOC_CAP_SPIRAM`/pool at all: it streams Hi-SCoA (`hs_push_bits`), honours `CAPT_FL_BUFFERFULL`, and always sends `page_end` + `CAPT_JOB_END` (0xE0A9) from the finalizer | **premise absent** |
| BUG-03 | interface 0 hard-coded, hub/composite enumeration leaks DMA | `find_printer_interface()` walks the config descriptor by class/subclass/protocol and ranks via `proto_rank()`; scanner interface matched separately; OUT DMA is `4096 x 2` static with a compile-time 24 KB budget assert | **premise absent** |
| BUG-04 | cold-boot firmware re-flashed with no idempotence; loose ZJS/XQX fallback | `printer_fw_needs_upload()` parses `FWVER:` out of the IEEE-1284 ID and skips the upload when the value is non-empty; `printer_fw_coldboot_model()` is a PID allowlist; driver matching uses comma-token equality (`cmd_has_token`), no `strstr` anywhere | **premise absent** |
| BUG-05 | transcode blocks lwIP, no back pressure, clients contend for USB | the raster line buffer already prefers `AP_MALLOC_FAST` (internal) and only falls back to PSRAM; USB access is serialised by `usb_job_gate` (three waiters, 90 s) — but the transcode is not pinned to Core 1 | **partly real** — see follow-up |
| BUG-06 | W5500 SPI competes with USB HCD | this build has no W5500 or SPI Ethernet driver; the only Ethernet config is `CONFIG_ETH_USE_OPENETH` for the QEMU self test | **premise absent** |

## Change made (BUG-01)

`src/usb_printer.c`:

- new `closing` flag on the printer context;
- `in_submit()` refuses to submit while `closing`;
- `in_cb()` returns early while `closing`, so it cannot re-submit a transfer
  the teardown is about to free;
- `release_device()` sets `closing`, aborts a pending bulk IN when the device is
  still present, waits up to 100 ms for `in_inflight` to drop, and — if it does
  not — logs `bulk IN still in flight at release; device kept` and returns
  without freeing anything or closing the device. Freeing a transfer the HCD may
  still complete is a use-after-free; a quarantined device is the safer failure;
- `open_device()` clears `closing` and `in_stopped` for the new attachment.

No `usb_host_endpoint_abort`, no dynamic DMA allocation in a data path, no
per-pixel PSRAM work.

## Follow-up (BUG-05), not applied

Pinning the raster transcode to Core 1 and replacing Floyd-Steinberg with a
Bayer table would change the emitted bytes, so it needs the Gutenprint reference
CRCs and the QEMU print comparison before it can land. Measured print time is
dominated by USB full-speed bandwidth (12 Mbit/s) rather than the encoder, so
the expected gain is small unless a page is CPU-bound; measure first.

## Change made (BUG-05, first half)

`components/airprint/airprint.c` (`listen_thread`, inside `#ifdef ESP_PLATFORM`):
connection threads now set `pcfg.pin_to_core = 1`. A job's raster decode,
dithering, protocol encoding and USB writes therefore no longer share a core
with the Wi-Fi/lwIP tasks (core 0). Output bytes are unchanged; the encoder is
untouched.

The second half of BUG-05 (ordered dithering instead of Floyd-Steinberg, with
integer colour conversion) needs no change: it is already the implementation.

- `bjl_dither_line()` (`components/canon_bjl/canon_bjl.c:165`) is a Bayer 8x8
  ordered dither (`BAYER8[y & 7][k] * 4 + 2`) with an integer threshold table, a
  word-wise "no ink in these eight pixels" fast path and a bit-packed output
  byte, i.e. the exact shape the audit asks for, not error diffusion;
- RGB -> CMY/K runs through 256-entry LUTs built once per job
  (`bjl_render.c:75-79`); the only float in the render path is that init, not
  per pixel. The per-pixel loop uses the LUT and the ordered dither.

## Host test note

`host/usb_share_host` cannot serve as regression evidence on this checkout and
it has nothing to do with the changes above:

- it does not compile with a current GCC: `implicit declaration of function
  'usb_printer_connected'`. Under `ONEPRINT_USB_SHARE_TEST` the file includes
  the test HAL instead of `usb_printer.h`, so the prototype is missing, and
  `-Werror=implicit-function-declaration` (GCC 14 and later) turns it into an
  error. The same failure reproduces in a detached worktree of `2dd1c32`, before
  any change of this audit;
- with that prototype and a matching stub added by hand (test-only, reverted
  here), the test builds but fails its own assertion
  `s_p.dev && !s_share_owned && !s_jobs.owned && gate_returns == 1 && !s_p.generation`.
  The identical assertion fails in the `2dd1c32` worktree, so the test was
  already stale.

Verification used here is therefore the firmware build (`build-n16r8.ps1`,
exit 0 after each change); the host targets that do build are unaffected because
neither changed file is part of their translation units (`airprint.c`'s change is
inside `#ifdef ESP_PLATFORM`, `usb_printer.c` is firmware plus the stale test).
## Host test repaired

`host/usb_share_host` failed for two independent reasons, both fixed:

- it could not compile with GCC 14 or later: under `ONEPRINT_USB_SHARE_TEST`
  `usb_printer.c` includes the test HAL instead of `usb_printer.h`, so
  `usb_printer_connected()` had no prototype (implicit declaration is now an
  error) and its production body is outside the compiled region. The test now
  declares the prototype before including the file and supplies the same body;
- its expectations predated the 2 s restore grace in `share_poll()` (waiting for
  the USB/IP session to free its DMA). Each scenario that asserts the restored
  state now polls once, advances the simulated clock past the grace, then polls
  again. No assertion was weakened.

Result: `usb_share_host` builds and prints
`USB local sharing: FIFO handoff, delayed DMA, timeout recovery, failed release,
re-enumeration, detach and cancellation passed (fake USB)`.

Note: this test exercises the FIFO/handoff state machine with a stub
`release_device()`; the BUG-01 teardown waits live in the non-test region, so the
firmware build remains the verification for them. The test's
`usb_host_interface_release` stub still asserts `!s_p.in_inflight`, which is the
invariant the BUG-01 change enforces.## Hardware verification checklist

1. Print one page over IPP with the printer attached and confirm no
   `bulk IN still in flight` warning appears in the log.
2. Hot-unplug the printer during an idle period and during a print job: the
   device must disappear without a panic, and re-plugging must enumerate again
   (`new USB device at address N`).
3. Trigger a printer power-cycle (Smart Install re-enumeration): the same two
   checks, plus one successful print afterwards.
4. Scan once (Canon/Brother) to confirm the shared client still reaps scan
   transfers and the next print is unaffected.
