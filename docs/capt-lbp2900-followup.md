# Canon CAPT LBP2900 follow-up (0.4.55 candidate)

2026-12-18. The 0.4.54 cloud report for `op-dbf6…` matched the Canon LBP2900
as `canon-capt` (`04a9:2676`, `CMD:CAPT`) but ended with `print=aborted` and
`result=null`. Its diagnostic ring contained 32 repeated
`transfer a=0 b=4` events; status 4 is `USB_TRANSFER_STATUS_STALL`. The events
arrived about every two seconds, matching the optional Printer Class
`GET_PORT_STATUS` polling in `airprint_esp.c`, not the CAPT raster exchange.

The existing CAPT transport and driver were not changed in 0.4.54. This
follow-up starts with observability and safe control-path fixes; it does not
claim to have fixed the physical print failure.

## Changes

- `src/usb_printer.c`: optional class `GET_PORT_STATUS` and `SOFT_RESET`
  requests are marked unsupported after a failed control transfer
  (`ESP_FAIL`, e.g. STALL) and are not retried until a new attachment. The
  failure event now carries a static label identifying the request
  (`ctrl_port_status`, `ctrl_soft_reset`, `ctrl_device_id`,
  `ctrl_set_interface` or `ctrl_other`) and the request code in `a`.
  `port_status_valid` / USB/IP cached status is unchanged.
- `src/usb_diag.c`, `components/printers/capt_diag.h`,
  `components/printers/canon_capt.c`: CAPT failures now record the phase in
  the existing diagnostic `transfer` kind with static labels such as
  `capt_read`, `capt_timeout`, `capt_opcode`, `capt_len`, `capt_short`,
  `capt_wait_ready`, `capt_wait_buffer`, `capt_wait_received`,
  `capt_wait_out`, `capt_wait_complete`, `capt_no_paper` and `capt_jobid`.
  `a` is the CAPT opcode (or state value for wait events); `b` is the error
  or small detail. No server schema change is required; the labels fit the
  existing 47-byte label limit and use only static strings.
- `components/printers/canon_capt.c`: wait one second after `CAPT_IDENT`
  before the first status query, matching captdriver's LBP2900/LBP3000
  prologue (`sleep(1)` after IDENT). This wait is compiled in for ESP
  firmware (including QEMU); host fixtures deliberately leave it out to
  keep synthetic tests fast. Polling cadence (`poll_sleep`) and later
  pacing are unchanged because there is no physical trace proving them
  wrong.

## Verification

- Host CAPT regression: `host/capt_host` 1,945 checks, 0 failures (re-pinned after the reference v2/v3 port).
- Synthetic CAPT simulator tests: 2/2; output baselines re-pinned against the ported driver.
- `host/bjl_host selftest`: `OK (0 failures)`.
- N16R8 build and QEMU boot smoke were rerun after the changes (see
  `WORKTREE.md` for exact sizes and results).
- No sanitizer run (the local WinLibs toolchain lacks the runtime) and no
  physical LBP2900 print. The next cloud report should show which CAPT phase
  failed, if it fails again, instead of only `print=aborted`.
