# HP DeskJet 1110 series PCL3GUI2 profile

2026-12-17. The cloud report for `op-ae649b…` showed firmware `0.4.48`
matching an HP DeskJet 1110 series with a driver id `hp-deskjet1110` that was
not present in this repository. The stable 0.4.53 build did not contain that
id, so moving the device to the official firmware would have lost the match.
This candidate adds the id and a native print-only profile.

## Identity

- Observed: `MFG:HP;MDL:DeskJet 1110 series;`
  `CMD:PCL3GUI,PJL,Automatic,DW-PCL,DESKJET,DYN;`, USB `03f0:df11`.
- References: HPLIP 3.26.4 `data/models/models.dat` entry
  `deskjet_1110_series`, `tech-class=PyramidRefresh15`, `usb-vid=3f0`,
  `usb-pid=df11`, and `ppd/classppd/hpcups/hp-PyramidRefresh15-Normal.ppd`.
- HPLIP lists six common names sharing this PID: DeskJet 1110, 1111, 1112 and
  DeskJet Ink Advantage 1110, 1115, 1118. The driver accepts those names, or
  the bare `03f0:df11` pair, with a `PCL3GUI` / `PCL3GUI2` command token.
  A conflicting model or command set is not overridden.

## Encoder

`components/printers/hp_deskjet1110.c` is a small C port of the relevant
HPLIP hpcups Pcl3Gui2 and Mode10 paths (HP's BSD-style hpcups licence; HPLIP
3.26.4 was used as the reference). It is independent code in the printer
driver ABI; no HPLIP runtime or binary is included.

- 600 dpi RGB, A4 and Letter, print-only.
- PCL3GUI2 page header with the 18-byte RGB CRD sequence from
  `PrinterCommands.h`, `Esc*r…S`, `Esc*r1A` and the `Esc*p0Y` origin.
- Mode 10 seed-row compression, one `Esc*b<n>W` raster command per printable
  source row. Zero-length commands are kept for rows identical to the seed.
- HWMargins from the generated PPD: 8.4 pt left/right/top and 41.04 pt bottom.
  At 600 dpi the source is cropped by 70 px left/top; printable width is
  4822 px (A4) or 4960 px (Letter), height 6602 px or 6188 px.
- The HPLIP ErnieFilter quality filter is deliberately not ported. Its
  four-row averaging/smoothing is not needed for protocol framing, but output
  texture can differ from HPLIP.
- Only Normal 600 dpi is offered; draft 300 dpi, photo 1200 dpi, borderless,
  duplex and other HPLIP media types are not implemented. Scanner is false.

## Verification

- `host/hp1110_host out.prn` renders the driver's 600 dpi test page through the
  same entry points as the firmware.
- `tools/test_hp_1110_1136.py` checks the PJL/UEL framing, PCL3GUI2 header,
  CRD resolution bytes, exactly 6602 `Esc*b<n>W` rows, non-empty Mode 10 data,
  page footer and end-of-job reset. It also checks the observed IEEE 1284
  identity selects `hp-deskjet1110`.
- A temporary oracle harness compiled HPLIP 3.26.4's original `Mode10.cpp`,
  `Compressor.cpp` and `Processor.cpp` with stub CUPS headers. On 18 rows
  (white, black, gradients, repeated seed rows, >255-pixel runs and random
  RGB) its compressed output matched this driver's Mode 10 rows byte-for-byte
  with zero mismatches. This validates the compressor port, not HPLIP's
  ErnieFilter or a physical printer.
- The structural check is not an independent Mode 10 decoder and not a
  physical print. The first real-device validation must confirm page
  orientation, margins, colours and normal/photo quality selection.
