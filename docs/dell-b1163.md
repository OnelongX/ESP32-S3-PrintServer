# Dell B1163 / B1163w (SPL2 / QPDL v3) profile

## What this is

The Dell B1163 and B1163w are rebadged Samsung mono lasers of the
ML-2160 / SCX-3400 family. Their print language is SPL2, also called QPDL.
SpliX documents the same family (its ML-1915 PPD selects QPDL v3, compression
`0x11`, 128-line bands, 600 dpi), and the `samsung-ml1915` /
`samsung-ml191x-252x` profiles in this tree already implement that wire path.

`dell-b1163` (`components/printers/generic_spl2.c`) reuses exactly that path:

- identity `MFG:Dell; MDL:B1163 Mono MFP; CMD:SPL,FWV,EXT` and USB `413c:523e`,\n  600 dpi, A4/Letter, monochrome, no scanner;
- the same QPDL v3 page header, PJL block and 128-row `0x11` bands as the
  Samsung profiles (no new encoder);
- selected by the IEEE 1284 model only. The Dell USB product id is **not**
  established, so no VID:PID rule is claimed; a B1163w reporting a different
  MDL (for example `B1163w`) needs the actual device string.

## Data-driven catalog entry

The firmware can pick a driver from a signed printer catalog instead of a
hardcoded identity. The entry for this printer is:

```
413c:523e:dell-b1163:Dell:B1163 Mono MFP:
```

`vid:pid:id:mfg:mdl:cmd`; the CMD field is empty on purpose. The catalog
matcher compares CMD as the **exact full string**, while the real B1163
reports `CMD:SPL,FWV,EXT`. Earlier cloud staging rows used the bare `SPL`,
which would never match this device. An empty CMD matches any and leaves the
VID:PID and model as the discriminators (`host/catalog_host.c` covers exactly
this case, next to the existing entries).

To publish it for every device: insert the row into the control database's
`catalog_rule` and re-sign the catalog with the issuer key
(`tools/sign_printer_catalog.py --entry '413c:523e:dell-b1163:Dell:B1163 Mono MFP:'`),
then let devices download the new catalog version. The local test covers the
matcher only; the signature and the cloud deployment stay with the issuer.
## Observed on a real device (cloud report, 2026-12-12)

The control server database holds one device that reported a B1163:

- device `op-024b9aba7ea21ad6656570b0`, firmware `0.4.9`, last seen
  2026-12-12 12:05 UTC;
- `printer`: `vid 0x413c`, `pid 0x523e`, `mfg "Dell"`,
  `mdl "B1163 Mono MFP"`, `cmd "SPL,FWV,EXT"`;
- `driver "dell-b1163"` and `print "completed"`, so the printer accepted the
  driver's output on that build. The cloud CUPS fallback was enabled but its
  candidate/job tables only list the Brother, so this was a local device print.

The identity above replaces the earlier guesses (`MDL:B1163`, no VID:PID).
## SpliX model-level reference (added after review)

The SpliX model table lists the B1163's engine explicitly:

- `ppd/samsung.drv.in` contains `ModelName "ML-2160"` with
  `1284DeviceID "MFG:Samsung;MDL:ML-2160 Series;CMD:SPL,FWV,PIC,BDN,EXT;"`,
  `PCFileName "ml2160.ppd"` and `Attribute QPDL PacketSize "512"`, and
  `ModelName "SCX-3400"` with `PCFileName "scx3400.ppd"`.
- Line 267 sits between the `// QPDL Version 3` marker (line 203) and the
  next version group, so the ML-2160 is an official **QPDL v3** profile.
- SpliX's Dell list itself only carries the 1100/1110 PPDs: the B1163 is not a
  Dell PPD name, it is the Samsung ML-2160/SCX-3400 engine rebadged.

This confirms the v3 choice for the B1163. The remaining divergence is the
page geometry: this tree reuses the ML-1915 wire geometry (`4959x7017` at
600 dpi, the ML-1915's quirk), while a standard A4 PPD is `4960x7016`. A real
B1163 may therefore print with a one-pixel edge difference, or reject the
page; that still needs the physical printer.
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

## Family extension (2026-12-16)

The same profile now also matches the B1160 / B1165 model prefixes and the
shared QPDL v3 Samsung and Xerox models. The driver display name is
`Dell B1160 / B1163 / B1165 (SPL, QPDL v3)`. Only the selection changed; the
QPDL v3 encoder output for the existing B1163 fixture is byte-identical.
Physical B1160/B1165 output and margins are still unverified. See
[`qpdl-v3-family.md`](qpdl-v3-family.md).
