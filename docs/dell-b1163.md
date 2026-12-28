# Dell B1163 / B1163w (SPL2 / QPDL v3) profile

## What this is

The Dell B1163 and B1163w are rebadged Samsung mono lasers of the
ML-2160 / SCX-3400 family. Their print language is SPL2, also called QPDL.
SpliX documents the same family (its ML-1915 PPD selects QPDL v3, compression
`0x11`, 128-line bands, 600 dpi), and the `samsung-ml1915` /
`samsung-ml191x-252x` profiles in this tree already implement that wire path.

The `dell-b1163` profile in `components/printers/generic_spl2.c` shares
the 0x11 compressor with Samsung. It has its own PJL, raster dimensions,
page header and blank-band policy. It advertises monochrome A4 and Letter
at 600 dpi with 4.23 mm margins. The observed B1163 USB ID is `413c:523e`.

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
- `driver "dell-b1163"` and `print "completed"`, which records completion at
  the bridge. This status alone cannot establish physical output. The cloud CUPS fallback was enabled but its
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

## B1163-dellPJL compatibility

A user reported that the 0.4.9 B1163-dellPJL factory build printed successfully
and the newer shared ML-1915 profile produced no paper from Android. The
reference below is specific to that factory image, SHA-256
`2514039e2f8b51a45e34550a131b0c43b449a32208ded10e31328a21fc91a73d`.
The following settings come from its Dell driver branch.

| Setting | A4 | Letter |
| --- | --- | --- |
| QPDL page size in 300 dpi units | 2480 × 3507 | 2550 × 3300 |
| Raster extent at 600 dpi | 4864 × 7014 | 5000 × 6600 |
| 128-line bands per full page | 55 | 52 |

The 357-byte PJL preamble uses CRLF and sets simplex printing. Byte 11 of
the 17-byte page header is zero. The encoder starts at the input origin,
clips to the raster extent and sends white bands too. Samsung and Xerox
retain their existing origin offsets and sparse bands.

## Offline checks

From the repository root run the following commands.

```sh
make -C host ml1915_qpdl_host bjl_host airprint_host
python3 tools/test_dell_b1163.py -v
```

The tests check USB and IEEE 1284 selection, compare the PJL digest with
the reference and decode the page and band headers, checksums and pixels.
The two-page fixture contains 44,800 black pixels per page. The rectangles
are (200,246,520,386) and (1000,246,1320,386). A loopback IPP test submits
the same two pages as grayscale PWG raster using chunked Print-Job and
RGB PWG raster using Create-Job / Send-Document. Both jobs must finish
and produce the expected Dell stream.

## Physical acceptance

Check that the bridge reports `dell-b1163`. Print one test page locally and
the same gallery image from Android. Check the margins and confirm both
physical output and completion in Android. If the job fails, compare its
IPP diagnostic result, bytes_out and write_failed with the local test.
No document contents are needed. The shared Dell profile also matches B1160
and B1165 aliases. Physical output on these models needs separate verification.
