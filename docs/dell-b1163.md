# Dell B1163 / B1163w (SPL2 / QPDL v3) profile

## What this is

The Dell B1163 and B1163w are rebadged Samsung mono lasers of the
ML-2160 / SCX-3400 family. Their print language is SPL2, also called QPDL.
SpliX documents the same family (its ML-1915 PPD selects QPDL v3, compression
`0x11`, 128-line bands, 600 dpi), and the `samsung-ml1915` /
`samsung-ml191x-252x` profiles in this tree already implement that wire path.

`dell-b1163` (`components/printers/generic_spl2.c`) reuses exactly that path:

- identity `MFG:Dell; MDL:B1163`, 600 dpi, A4/Letter, monochrome, no scanner;
- the same QPDL v3 page header, PJL block and 128-row `0x11` bands as the
  Samsung profiles (no new encoder);
- selected by the IEEE 1284 model only. The Dell USB product id is **not**
  established, so no VID:PID rule is claimed; a B1163w reporting a different
  MDL (for example `B1163w`) needs the actual device string.

## Offline evidence (no printer present)

```
host/ml1915_qpdl_host out/b1163-a4.bin b1163
tools/ml1915_qpdl_verify.py        # inspect(..., model=True)
tools/test_dell_b1163.py           # 2 tests
```

- A4, two pages: 2,136 bytes, CRC32 `bd77fe6e`, SHA-256 prefix `935bb20f`.
  This is byte-identical to the Samsung ML-1915 A4 fixture by design: both
  profiles emit the same QPDL v3 stream.
- The independent parser decodes every band and confirms per page: version 3,
  1 plane, 600 dpi, 2 bands, exactly 44,800 black pixels, and the two
  expected rectangles `(88,141,408,281)` and `(888,141,1208,281)`.
- `host/bjl_host match 0 0 "MFG:Dell;MDL:B1163;"` returns `dell-b1163`, so
  the firmware selects the profile from the printer's IEEE 1284 ID.
- `bjl_host selftest` includes the new driver's identity checks and passes.

## What this does not prove

- No physical Dell B1163/B1163w has been attached. Whether the printer accepts
  this exact QPDL v3 dialect, the real paper geometry, the actual USB
  VID:PID and the B1163w model string are unverified.
- The QEMU bridge smoke test injects synthetic USB IDs for other profiles; no
  B1163 injection is wired in yet, so the QEMU stream check covers the shared
  encoder, not the Dell identity.
- Letter output uses the same code path but has not been pinned as a separate
  fixture here.

A physical test only needs the printer on the USB-A port; the firmware selects
`dell-b1163` from `MDL:B1163` with no settings change. If it prints garbage or
nothing, capture the printer's IEEE 1284 ID and compare the QPDL header against
the SpliX ML-2160/SCX-3400 reference before changing the encoder.
