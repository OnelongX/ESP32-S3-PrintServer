# Brother brlaser model coverage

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
- Ghostscript `devices/gdevhl7x.c` and `contrib/gdevhl12.c`: separate older
  Brother protocols. `gdevhl7x` uses `@PJL ENTER LANGUAGE = HBP` and `@L/@G`
  commands for HL-720/730; `gdevhl12` covers HL-1030/1040/1050/1070/1240/1250/
  1270-class devices with standard PCL plus the special 1200x600 mode 1027.
  These are not brlaser models and are not part of this pass.
- Gutenprint's Brother listings use PCL/PostScript profiles (for example
  HL-1250 is assigned a LaserJet 4/PCL profile); no separate HBP encoder was
  found there.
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

## Verification

- `host/bjl_host selftest`: `OK (0 failures)`.
- All 101 Owl-Maintain model identities were matched through the host matcher
  (dedicated profiles for the four exceptions, `brother-brlaser` for the rest).
- `host/brother_host` plus `tools/check_brother_print.py`: the new
  `brlaser-300`, `brlaser-600` and `brlaser-dense` fixtures match the
  Owl-Maintain/brlaser reference hashes and decode row for row.
- Firmware build and QEMU boot smoke are recorded in the session report.
