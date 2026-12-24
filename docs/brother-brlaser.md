# Brother brlaser model coverage

> **Superseded 2026-12-25.** The driver ids and matching rules described in
> the 2026-12-17 pass below were replaced by the `rawtobr3` alignment; see
> [2026-12-25 rawtobr3 alignment](#2026-12-25-rawtobr3-alignment) at the end
> of this file. The Owl-Maintain model table in `brother_models.c` is kept as
> the last-resort fallback.

2026-12-17. The firmware already had the original brlaser HBP encoder in
`brother_7360.c`. This pass adds the full Owl-Maintain model table and the
multi-edit HBP encoder used by the maintained fork.

## Sources checked

- [`Owl-Maintain/brlaser` `brlaser.drv.in`](https://github.com/Owl-Maintain/brlaser/blob/edf2770c4573973d5b90ce57ec407e675348c196/brlaser.drv.in):
  101 real models (plus two test drivers). After removing the optional
  ` series` suffix and the test drivers, they are the table in
  `components/printers/brother_models.c`.
- [`pdewacht/brlaser`](https://github.com/pdewacht/brlaser): the older model
  list is a subset of the Owl-Maintain table after the same suffix
  normalization.
- Owl-Maintain `src/job.cc`, `src/line.cc` and `src/block.h`: full PJL page
  header, 128 zero bytes at job start, 64 lines per band, `ESC*b1030m`,
  block limit 16350 bytes, and the multi-edit HBP line encoder. The firmware's
  `hbp_encode()` matches the Owl-Maintain reference streams.
- Ghostscript [`devices/gdevhl7x.c`](https://github.com/ArtifexSoftware/ghostpdl/blob/62982e19b754eadd40ce7c7a0a03bfc8fdc67e6e/devices/gdevhl7x.c)
  and [`contrib/gdevhl12.c`](https://github.com/ArtifexSoftware/ghostpdl/blob/62982e19b754eadd40ce7c7a0a03bfc8fdc67e6e/contrib/gdevhl12.c):
  separate older
  Brother protocols. `gdevhl7x` uses `@PJL ENTER LANGUAGE = HBP` and `@L/@G`
  commands for HL-720/730; `gdevhl12` covers HL-1030/1240/1050/1070/1250/
  1270-class devices with standard PCL plus the special 1200x600 mode 1027.
  The standard-PCL gdevhl12 models are covered through the PCL legacy tables
  below (HL-1030 explicitly). HL-720/730 are covered by the new
  `brother-hl7x0` driver described below.
- Gutenprint's [`src/xml/printers.xml`](https://github.com/koenkooi/gutenprint/blob/5d59f49f36307d1cb0896c261ead96858fa7206a/src/xml/printers.xml)
  Brother listings use PCL profiles (for example HL-1250 is assigned a
  LaserJet 4/PCL class model); no separate HBP encoder was found there.
  The current Gutenprint 5.3.6 source (`src/xml/printers/pcl.xml`,
  Debian 2026-02-01 snapshot) adds the color-laser models and HL-5340D
  described below.
- The Brother official Linux driver is binary/proprietary LPR/CUPS material.
  It is useful as an external output oracle, not as importable source. No
  vendor binary is embedded here.

## What changed

- A new driver id **`brother-brlaser`** uses the full PJL header and the
  16350-byte multi-edit HBP encoder. It replaces the minimal-header generic
  path for models named in the Owl-Maintain table.
- Matching is by exact Brother MDL (case-insensitive, trailing ` series`
  ignored) and the Brother vendor id/MFG. The two re-badged models are also
  matched by `MFG:FX` (`DocuPrint P265 dw`) and `MFG:Lenovo` (`LJ2650DN`).
- Existing dedicated profiles keep precedence:
  - MFC-7360 / MFC-7360N → `brother-mfc7360`
  - MFC-7470D → `brother-mfc7470d` (BR-Script3)
  - MFC-7380 → `brother-mfc7380`
  - DCP-7080 → `brother-dcp7080`
  - all other table models, including `DCP-7080D`, → `brother-brlaser`
- Models that were previously unmatched or only had a standard fallback are
  now routed to brlaser. This includes the `PJL,XL2HB` models DCP-1510 /
  DCP-1600 / MFC-1810, the PJL-only HL-1430 series, and models advertising
  PCL/PCL-XL/PostScript.
- **`brother-hl7x0`** implements the `gdevhl7x` HL-720/730 HBP/GDI wire
  format: `@PJL ENTER LANGUAGE = HBP`, `@L` resolution, `@G` line blocks,
  the 1-byte `0xFF` blank-line form and `@F` page form feed, followed by
  `@N@N@N@N@X`. It accepts full-page raster and applies Ghostscript's
  horizontal offset before encoding. Both 300 and 600 dpi are offered.

## Deliberately not claimed

- Only A4 and Letter, simplex, monochrome, 300/600 dpi input (the wire stream
  is always 600 dpi). Duplex, source trays, media type, toner save/density,
  1200x600 mode, and the other paper sizes in the CUPS PPDs are not wired into
  the firmware driver.
- No scanner is advertised for the generic table models. Existing Brother
  scan profiles are unchanged.
- This is model matching plus stream compatibility. It does not prove paper
  output for each of the 101 models; individual printer firmware, memory and
  paper handling still need physical checks.
- The HL-720/730 driver uses Ghostscript's A4 margins for the single driver
  margin set; Letter margins are only approximated. Its HBP line encoding is
  the newer brlaser codec rather than gdevhl7x's older encoder; decoded rows
  match, but Ghostscript output was not byte-compared and no HL-720/730
  hardware was available.
- The color-laser path is RGB PCL color (Gutenprint model 50001/50002), not
  PCL-XL color; its palette initialization and RGB rows are based on
  Gutenprint's color-laser sequence. No color printer was available to test.

## Verification

- `host/bjl_host selftest`: `OK (0 failures)`.
- All 101 Owl-Maintain model identities were matched through the host matcher
  (the table's two dedicated-profile names MFC-7360N and DCP-7080 keep their
  existing profiles; the other 99 go to `brother-brlaser`).
- All 44 Brother entries in Gutenprint's `printers.xml` now match via
  `generic-pcl6` (23), `generic-pcl2` (8), `generic-pclxl` (6),
  `brother-brlaser` (5) or `generic-pcl3` (2); Ghostscript's extra HL-1030 is
  the ninth `generic-pcl2` model.
- `host/brother_host` plus `tools/check_brother_print.py`: the new
  `brlaser-300`, `brlaser-600` and `brlaser-dense` fixtures match the
  Owl-Maintain/brlaser reference hashes and decode row for row.
- The legacy PCL2/PCL3 test pages run at 300 dpi; PCL2 uses `ESC*b0M` and
  `ESC*rB`, PCL3 uses `ESC*b2M` and `ESC*rB`. The Gutenprint model-6 path,
  `generic-pcl6`, runs at both 300 and 600 dpi and uses `ESC*b2M` with
  `ESC*rC`. These are structure checks, not Gutenprint or physical-printer
  output comparisons.
- Firmware build and QEMU boot smoke are recorded in the session report.
- HL-720 and HL-730 match `brother-hl7x0`; the synthetic 300 and 600 dpi
  test pages were decoded from `@G` blocks back to pixels: all 3,508 / 7,016
  rows match the expected raster exactly (14 / 16 blocks at 300 / 600 dpi).
- Unique adapted Brother model names now total 143 (the 141 from the brlaser,
  Gutenprint and HL-1030 set plus HL-720 and HL-730).
- Gutenprint 5.3.6 `pcl.xml` has 48 Brother entries; all 48 match the current
  host matcher: `generic-pcl6` 22, `generic-pcl2` 8, `generic-pclxl` 7,
  `generic-pcl-color` 5, `brother-brlaser` 4, `generic-pcl3` 2. The new
  names relative to the earlier union are HL-5340D and five color models.
- Unique adapted Brother model names now total 149 (143 previous plus
  HL-5340D, HL-2400CeN, HL-2600CN, HL-3400CN, HL-3450CN and HL-4040CN).

## Gutenprint legacy PCL fallback

Gutenprint's `src/xml/printers.xml` marks 34 Brother laser entries with
`model="6"` (LaserJet 4/5/6-class PCL). For those entries, if the device's own
command-set match did not choose a more specific driver, the matcher now falls
back to **`generic-pcl6`**. This follows Gutenprint's monochrome model-6 path
more closely than the existing PCL5e HP-oriented driver: `ESC&a` cursor
positioning, TIFF/PackBits, blank-line removal, and `ESC*rC` raster end at
300 or 600 dpi. This adds older models such as HL-1440, HL-1450, HL-1470N,
HL-1650, HL-1670N, HL-1850, HL-1870N, HL-2460, HL-5050, HL-5070N, HL-7050 and
DCP-8045D. Models whose command set advertises PCL-XL, PostScript or HBP keep
that existing choice; models already in the brlaser table keep their
brlaser/brlaser-dedicated profile.

Gutenprint `model="2"` entries (DCP-1200, HL-1040, HL-1240, HL-4Ve, HL-630,
MFC-6550MC, MFC-9500, MFC-9600), Ghostscript's HL-1030 (same PCL path as
HL-1240 in `gdevhl12`), and `model="3"` entries (HL-10V, MFC-8300) use
older PCL capability classes. They fall back to new `generic-pcl2` and
`generic-pcl3` profiles: 300 dpi, `ESC*rB` raster end, PCL2 mode-0 rows with
no blank-line removal, or PCL3 TIFF/PackBits plus blank-line removal. These
are Gutenprint-derived profiles and still need physical output checks.

Ghostscript's HL-720/730 `gdevhl7x` models now use `brother-hl7x0`. Its
protocol is experimental and still needs physical printer testing.

## Gutenprint 5.3.6 additions

`HL-5340D` was added to the monochrome `generic-pcl6` fallback list (the
current Gutenprint class-62 path; a device advertising PCL-XL still keeps the
existing `generic-pclxl` choice).

Five color-laser models were added: HL-2400CeN, HL-2600CN, HL-3400CN,
HL-3450CN and HL-4040CN. They are matched by exact model before generic
command-set selection and use the new **`generic-pcl-color`** driver. It
follows Gutenprint's model-50001/50002 color-laser path: RGB rows (3 bytes per
pixel), the color-laser palette initialization sequence, `ESC&a` positioning,
TIFF/PackBits, blank-line removal and `ESC*rC` raster end at 300 or 600 dpi.
The synthetic 600 dpi test page was decoded row by row: all 3508 non-blank
rows matched the expected RGB raster.

The color test exposed a latent buffer-size issue in the packbits row
encoders: some literal/repeat mixes can exceed `row_bytes + row_bytes/128`.
The monochrome PCL5e, PCL2/PCL3 and color row buffers were enlarged to
`row_bytes * 4 / 3 + margin` (Gutenprint's color output also uses this path);
host fixtures remain byte-identical for the mono drivers.

## 2026-12-25 rawtobr3 alignment

Supersedes the driver ids and the matching rules described above.

- `components/printers/brother_7360.c` now implements the two page set-ups
  Brother's own Linux filter (`rawtobr3`) uses, selected by the model:
  `family_2010` (128 wake bytes, `@PJL SET PAPER`, 72 dots left, A4 4760x6815,
  Letter 4888x6400) and `family_2014` (no wake bytes, PCL page size
  `ESC&l4096a<26|2>a6d1E`, 96 dots left, A4 4776x6816, Letter 4912x6400).
- One shared job header for every profile; the old "minimal" generic header and
  the MFC-7360-only `@PJL SET DENSITY` / `DEVBIASADJUST` lines are gone.
- Rows use `put_edit` plus `encode_changes` (sparse multi-edit, reverted when
  the gain disappears); bands are 128 rows / 16350 bytes; the trailer is
  `UEL@PJL EOJ NAME="ESP32 Print Bridge"\nUEL` with no byte after the last UEL.
- Driver ids: `brother-dcp7080` and `brother-brlaser` are gone. The table is
  `brother-mfc7360`, `brother-hl2240`, `generic-brlaser` (2010) and
  `brother-mfc7380`, `brother-hbp2260` (2014). All five set
  `.duplex = DUPLEX_ROTATED`; `printer_driver_duplex()` claims two-sided only
  for a model whose number is followed by a `D`.
- Matching: `brother_model()` (prefix, trailing letters, optional ` series`),
  the `brother_y2014` / `brother_y2010` / `brother_hbp_only` tables, and
  strict PID gates for `04f9:0330` and `04f9:0045` shaped like the existing
  MFC-7380 gate. The 2014 set-up still requires the exact `HBP` token in
  `CMD`, as `brother-dcp7080` did; the 2010 and hbp-only tables keep the
  earlier "CMD must parse" rule. The 101-model `brother_models.c` table
  remains the last-resort fallback to `generic-brlaser`.
- Verification: `host/brother_host` checks all five drivers on both papers at
  300 and 600 dpi (exact head, band framing, every decoded row, exact
  trailer) plus matching, duplex and `ESC&l2S`;
  `tools/check_brother_print.py` re-decodes the ten fixtures independently.
  The old reference hashes were dropped: they were `7380-*` values copied to
  `7080-*` and `brlaser-*`, so they never were independent evidence.
- Not verified: no physical printer. A DCP-7080D whose `CMD` does not contain
  the `HBP` token still gets no driver.
