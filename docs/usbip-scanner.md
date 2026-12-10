# USB/IP scanner passthrough (C) — design and test plan

Status: design for implementation. The 0.3.152 virtual USB device is printer-only;
Windows cannot see or use the physical scanner through USB/IP.

## Why it does not work today

- `proxy_config()` calls `usbip_config_printer_only()`: the configuration
  descriptor sent to Windows contains only the printer-class interface.
- The USB/IP import reports `visible.interfaces = 0`.
- `proxy_request()` routes **every** non-EP0 OUT URB to `proxy_write()` (local
  TCP 9100), every non-EP0 IN URB to the printer back-channel, and answers all
  non-printer EP0 requests with an empty success. A scanner control/bulk URB
  would therefore be printed or dropped, not sent to the scanner.

The local scanner API already exists in `src/usb_printer.h`:
`usb_scanner_present/active`, `usb_scanner_begin[_wait]`, `usb_scanner_write`,
`usb_scanner_read`, `usb_scanner_read_interrupt`, `usb_scanner_last_endpoint`,
`usb_scanner_is_brother`. The local web scan uses it through
`airprint_esp.c`'s `scan_config_t.io`.

## Interfaces and endpoints

| device | printer intf | printer OUT/IN | scanner intf | scanner OUT/IN/INT |
|---|---|---|---|---|
| Canon MG2500/MG2580S | 1 | 0x01 / 0x82 | 0 | 0x07 / 0x88 / 0x89 |
| Brother MFC-7470D | 0 | 0x01 / 0x82 | 1 | 0x04 / 0x85 / 0x86 |

The Brother's interface 2 (0x07/0x88/0x89) must stay hidden: the S3 HCD cannot
claim all three interfaces, and Windows must not enumerate a configuration whose
endpoints cannot exist. The local driver already claims printer + scanner 1.

## Virtual USB configuration

- Add `usbip_config_with_scanner(out, cap, cfg, len, printer_if, scanner_if)`:
  builder that keeps the printer interface and one scanner interface, adjusts
  `wTotalLength`, `bNumInterfaces`, and the interface numbers/bAssociations.
- The import's `visible.interfaces` becomes the exported count (2), and
  `usbip_device_t.interfaces` must match the config.
- Keep the printer-only builder for non-scanner builds and for a future
  configuration switch; the scanner export is opt-in by the presence of a
  supported scanner interface and `CONFIG`/runtime flag.

## Proxy URB routing

| request | today | new |
|---|---|---|
| EP0 standard GET_DESCRIPTOR / SET_CONFIGURATION | cached | cached (same) |
| EP0 printer class GET_DEVICE_ID / GET_PORT_STATUS | cached | cached (same) |
| EP0 scanner class/vendor (wIndex scanner) | empty success | forward via a new `usb_printer_control_raw()` |
| OUT on printer endpoint | local 9100 | local 9100 (same) |
| OUT on scanner endpoint | local 9100 (wrong) | `usb_scanner_write()` |
| IN on printer endpoint | printer back-channel | same |
| IN on scanner bulk endpoint | printer back-channel (wrong) | `usb_scanner_read()` |
| IN on scanner interrupt endpoint | printer back-channel | `usb_scanner_read_interrupt()` |
| UNLINK | generic success | cancel/scanner abort where applicable |

Endpoint classification uses the cached descriptors (`s_p.ep_out/ep_in`,
`s_p.scan_ep_out/ep_in/intr`), not the USB/IP endpoint number alone, because the
same endpoint addresses are reused between device families.

## Scanner ownership and arbitration

The scanner has exactly one owner per session. The simplest correct policy:

1. On USB/IP import with a scanner interface exported, the proxy calls
   `usb_scanner_begin_wait(stop, ctx)` **before** acknowledging the import.
   This takes the same `usb_job_gate` slot as a local print/scan job. If a local
   scan/print owns the device, the import waits up to the gate timeout and then
   reports busy; Windows sees a normal attach failure instead of a wedged
   scanner.
2. While the USB/IP session is imported, the local web/eSCL scan reports busy
   (`409`) because `usb_scanner_begin` cannot acquire. The local printer path
   is unaffected: the proxy prints through local 9100, which joins the same
   gate as a separate job.
3. On detach/UNLINK/session close, release the scanner claim and let the local
   scan service proceed.
4. A remote scan that reconnects after a USB reset must reacquire; a stale
   claim is cleared on `DEV_GONE`/import teardown.

Open question for implementation: whether `usb_scanner_begin` is sufficient to
hold the scanner while the printer still prints locally, or whether a dedicated
scanner-only claim is needed. Test both; do not hold the printer claim for a
long-lived scanner idle if it would block local printing.

## Windows side

- The virtual device keeps the physical VID/PID and device descriptor, so the
  vendor scanner driver can bind: Canon MG2500 series scanner driver
  (CanoScan/IJ Scan Utility or WIA) or Brother MFC-7470D scanner driver.
- The Windows driver must be installed; the USB/IP UDE device must be attached
  and enumerated as the same model. A driver that keys off the USB serial
  string may refuse because the proxy clears string indices; test and, if
  needed, keep the physical strings or supply cached ones.
- Acceptance app: the vendor scanner utility, Windows Fax and Scan/WIA, or
  NAPS2 in WIA mode. The web/eSCL path remains the fallback.

## Test matrix (harness)

- Host `usbip_session_host`: fake USB controller + fake scanner; assert the
  exported config, EP0 vendor forwarding, OUT/IN/interrupt routing, UNLINK,
  gate busy and release, printer path unchanged.
- Host `scan_host`/`fake_scanner`: scanner protocol still works locally after a
  remote session ends.
- QEMU: emulated scanner + USB/IP import; the config and a scanner control
  round-trip; local scan after detach.
- Static/preflight: the new buffers must stay in the existing DMA/stack
  budgets; add asserts for any new transfer sizes.
- Hardware: Canon MG2580S and Brother MFC-7470D, Windows vendor driver, one
  flatbed scan through USB/IP, then a local web scan after detach, then the
  printer test page.

## Phases

1. Config export + host descriptor test.
2. Raw scanner control/endpoint API + proxy routing + host session tests.
3. Ownership/gate + local-scan regression.
4. Windows driver + Canon hardware; then Brother.
5. Preflight/QEMU evidence, WORKTREE, tag `v0.3.152-usbip` (or the version
   after the scanner change).

No phase is "done" without the preflight and the exact hardware path.
