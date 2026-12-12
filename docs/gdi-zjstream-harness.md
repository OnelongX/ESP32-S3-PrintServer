# HP GDI / ZjStream review harness

`tools/gdi_zjstream_harness.py` checks the raw ZjStream path used by the HP
LaserJet 1018/1020 GDI driver. It validates the PJL/ZjStream framing and page
metadata, and optionally decodes every JBIG page with `jbgtopbm` to compare the
bitmap with another capture.

It does not need a C compiler, QEMU, a printer, or a Windows driver.

## Validate a capture

```sh
python tools/gdi_zjstream_harness.py capture.prn
```

Checks:

- a PJL `@PJL JOB` prefix before `JZJZ`, and `@PJL EOJ` after `END_DOC`;
- big-endian `JZJZ` framing and valid record lengths;
- one `START_PAGE` / JBIG / `END` sequence per page;
- 600 dpi, 1-plane, `VIDEO_BPP=1`;
- A4 (`DMPAPER=9`, video 4961×7016) or Letter (`DMPAPER=1`, 5100×6600);
- `raster_x` either the native width or the 128-pixel-aligned width;
- BIH width/height matching the page, stripe 128, planes 1;
- known JBIG options `0x48` (OnePrint) or `0x5c` (foo2zjs reference);
- at least one non-empty BID record.

## Compare with a GDI reference

```sh
python tools/gdi_zjstream_harness.py one-a4.prn \
    --reference foo-a4.prn \
    --jbgtopbm build/hp1020-audit/jbgtopbm.exe
```

The reference is normally a foo2zjs/Windows-GDI ZjStream capture. With
`--jbgtopbm` both captures are decoded independently and every page is compared
bit-for-bit. Known metadata differences (`raster_x` padding, JBIG options,
PJL prefix length) are accepted because the decoded page must be identical.

Without `--jbgtopbm`, only metadata is compared.

## Offline tests

```sh
cd tools
python -m unittest -v test_gdi_zjstream_harness
```

They build a synthetic ZjStream capture and cover A4/Letter validation, wrong
DPI/paper rejection, unknown JBIG options, PBM parsing, and metadata-only
comparison. They do not need `jbgtopbm`.

## Current evidence

The reviewed fixtures in `build/hp1020-audit/` (ignored build output) give:

```text
one-a4.prn       A4,     2 pages, raster 4992x7016, options 0x48
foo-a4.prn       A4,     2 pages, raster 4961x7016, options 0x5c
decoded compare  pixel differences 0

one-letter.prn   Letter, 2 pages, raster 5120x6600, options 0x48
foo-letter.prn   Letter, 2 pages, raster 5100x6600, options 0x5c
decoded compare  pixel differences 0

qemu-hp1020.prn             2 pages, A4, options 0x48
qemu-1020-foo2zjs.prn       2 pages, A4, options 0x5c
decoded compare             pixel differences 0
```

The earlier QEMU log also reports:

```text
PASS HP 1020 image/urf: two 600 dpi pages, 974 bytes ZjStream
PASS HP 1020 image/pwg-raster: two 600 dpi pages, 974 bytes ZjStream
PASS HP 1020 page 1/2: independent JBIG decode, zero differences
PASS HP 1020 truncated URF: job aborted, read-error
PASS HP 1020 RAW 9100: byte count and CRC unchanged
```

The prebuilt host checks in `build/hp1020-audit/` add:

```text
fw-host-hp1020.exe   printer firmware: 1680 checks, 0 failures
bjl-host-hp1020.exe  selftest: OK (0 failures)
bjl-host-hp1020.exe  match 03f0 4117 "HP LaserJet 1018" -> hp-zjstream
bjl-host-hp1020.exe  match 03f0 2b17 "HP LaserJet 1020" -> hp-zjstream
raw9100.exe          RAW 9100 session: 7 cases passed
```

## What this does and does not prove

Proven by simulation:

- the `hp-zjstream` encoder produces structurally valid ZjStream;
- its decoded A4/Letter pages match a foo2zjs GDI reference bit-for-bit;
- RAW 9100 forwards bytes unchanged in the QEMU fixture.

Not proven:

- acceptance by a physical HP 1020/1018 engine (no HP attached);
- physical cold-boot `.dl` delivery (the partition and file are ready, but the
  HP printer has not been connected);
- Windows GDI driver behavior on a particular Windows version;
- every optional ZjStream/JBIG feature, colour, duplex or non-600-dpi mode.

The ZjStream differences (`raster_x` 4992 vs 4961, options `0x48` vs `0x5c`,
prefix 115 vs 268 bytes) are accepted by the independent `jbgtopbm` decoder in
these fixtures, but a physical printer acceptance is still required.

- ECONOMODE must be 0 when the capture carries ZJI_ECONOMODE; the Pro family (P1102/M1132) omits that record, and absent means the printer default (off).
