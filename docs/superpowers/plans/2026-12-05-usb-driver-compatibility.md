# USB Driver Compatibility Implementation Plan

> Execute inline in the existing checkout; preserve all previous uncommitted changes. Do not commit, push, flash, reboot, print or scan.

**Goal:** Improve evidence-based matching for existing encoders and make public compatibility data auditable offline.
**Architecture:** One portable matcher, one host CLI, one offline XML reporting tool. No database or new encoder is embedded in firmware.
**Tech Stack:** portable C, Python standard library, existing sanitizer host tests, PlatformIO and QEMU.

## Tasks
- [x] Add regression cases to host/bjl_host.c for IEEE1284 normalization, exact command aliases, lookalikes, truncation, foreign VID and preserved unsupported Epson/inkjet cases. Run native selftest and retain expected failures.
- [x] Update components/printers/printers.c: bounded field parsing; exact source-backed PS/PCL aliases; nonzero fixed-VID guard for model fallback. Run selftest green.
- [x] Add `bjl_host match <vid-hex> <pid-hex> <device-id> [usb-product]`, output driver id or `none`; bad arity or hex exits 2. Test CLI before implementation.
- [x] Add tools/audit_printer_catalog.py and tools/test_printer_catalog.py. Read local printer XML files and invoke the matcher without a shell. Deterministic JSON records include file SHA256, device-id, match, upstream recommendation; summary distinguishes matched/unmatched/missing identity/parse error. Parse and matcher errors produce a failing exit status, not a fake successful catalog.
- [x] Integrate audit tests into tools/run_tests.sh. Run against the 6023-record source snapshot and document findings/limitations in docs/printer-compatibility.md.
- [x] Run full native GUTENPRINT=1 AIRPRINT=1 suite, firmware builds and isolated QEMU print adapter. Review diff, preserve preexisting changes, and report exact verification boundaries.

## Executed results and open acceptance

All tasks above describe work executed, not a full acceptance pass. Final
reviewer regressions went red, then all 15 catalog tests and the native matcher
selftest went green. The 6,023-record audit is unchanged at 3,308 matches.
Full native script exit 0 includes known IPP Everywhere/image/jpeg and scanner
cleanup diagnostics. Both firmware environments and symbols check succeeded
(QEMU linker metadata generation needed an unchanged-source retry).

- [ ] Full QEMU acceptance: final adapter exited 1 on IPP 600 dpi emulated
  network memory exhaustion; later web/scan checks were not reached. Direct
  300/600 and IPP 300 CRCs match. See docs/printer-compatibility.md.
- [ ] Physical printer acceptance: not authorized; no flash/reboot/print/scan.
- [x] Deployment constraint confirmed on 2026-12-05: standalone S3, no runtime
  PC/NAS/cloud conversion. Development-time tools remain allowed.
- [x] User approved shared on-device encoders/model profiles with CAPT priority.
- [x] Written standalone scope review (user confirmed 2026-12-05):
  docs/superpowers/specs/2026-12-05-s3-standalone-printer-design.md.
  No external-host dependency or broad redesign has been implemented.

Previous unrelated edits remain intact. No commit or push was performed.
