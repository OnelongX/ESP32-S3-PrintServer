# Canon G1010 / G1810 experimental print profile

## Status (2026-12-05)

`canon-g1010` is an **experimental** print-only candidate. It matches the
reported G1810 USB identity `04a9:183c`, or a Canon G1010/G1810 model name.
The advertised model includes `(experimental)`. Other G-series models are
not inferred from a `BJL` capability string. Existing default-driver ordering
and other Canon stream variants are preserved.

**No G1810 physical output has been verified with this profile.** It is based
on Gutenprint 5.3.5's G1000 plain-paper protocol, not an upstream G1010/G1810
driver. Canon's G1010 manual includes G1810; this proves the product family,
not G1000 protocol compatibility. Do not describe reference-stream tests as
G1810 hardware acceptance. This change was not flashed to a board.

## Diagnosis

Before this change, `04a9:183c` had no built-in driver match. The USB path
therefore allowed RAW forwarding but refused built-in raster conversion.
PrintHand printing through TCP 9100 is consistent with this: the phone app
can supply already encoded printer data. It does not prove that the ESP32
can convert browser/AirPrint raster for the same printer.

Simply aliasing this model to MG2500 is not the reference protocol:

| Plain-paper setup | Existing MG2400 variant | G1000 reference |
| --- | --- | --- |
| `ESC (t` payload | 42 bytes / 13 slots | 24 bytes / 7 slots |
| Ink declaration order | CMYK | KCMY |
| `ESC (L` raster order | CMYK | CMYK (unchanged) |
| `ESC (T` cartridge selection | Sent | Absent |

At 300 dpi all channels are 1-bit; at 600 dpi C/M use 2 bits (3 levels)
and Y/K use 1 bit. Ink-slot order is independent of raster-block order.
The decoder has separate regressions for both layouts. The tank profile
retains ordinary printer fault interpretation, but does not advertise MG
cartridge counters as measured tank levels. It advertises no scanner.

## Verification and remaining acceptance

- Native tests cover USB/model matching, foreign-VID and unrelated-model
  rejection, print-only capabilities, tank supplies, two-page initialization
  at both resolutions, unchanged default driver, and legacy stream CRCs.
- `GUTENPRINT=1 AIRPRINT=1 tools/run_tests.sh` covers the existing native and
  IPP paths plus 28 upstream stream comparisons, including G1000 300/600 dpi,
  Letter, and two-page cases. Comparison permits only known trailing blank
  raster padding; commands and nonblank raster must otherwise match.
- In the Linux CUPS fixture run, URF and PWG outputs are not byte-identical:
  their generated inputs already differ (4960x7015 vs 4961x7016 at 600 dpi).
  Both print jobs pass and decode as complete pages; this is not evidence
  that the two inputs contain identical raster pixels.
- Before calling the candidate supported, verify identity, install only with
  explicit authorization, then physically check full-page output, color and
  page boundaries at 300/600 dpi on a G1810. Capture only protocol metadata;
  do not retain the user's document or raw raster in diagnostic logs.

## Independent IPP failure-reporting fix

QEMU exposed an existing error-propagation bug: `raster_decode` can return a
positive callback stop code as well as a positive page count. An initialization
failure returned `3`, and IPP interpreted this as success even with zero pages
and zero output bytes. Page-begin/line/end failures had the same ambiguity when
driver cleanup succeeded.

The IPP pipeline now records callback errors and excludes them from successful
completion. Deterministic host regressions inject failure at all four stages;
the old initialization case reports `completed`, while the fixed cases report
`aborted` and a non-success IPP status. This does not fix the underlying reason
for an allocation failure and is not a claim about the user's physical fault.

The Windows-built firmware was run with Espressif QEMU 9.2.2 using an isolated
adapter of `tools/qemu_selftest.sh` (premerged image, IPP/web/scan/CRC checks;
OTA/crash-toolchain checks omitted). **This QEMU run is not fully passing**:
- Direct test-page CRCs match the native build at both 300/600 dpi.
- 300 dpi IPP output matches the native stream; web/live-state and 150 dpi
  streamed scan checks pass.
- The 600 dpi IPP case produces zero output with minimum heap around 1.1 KB;
  a subsequent 300 dpi scan explicitly reports out of memory. The final
  firmware correctly marks the zero-page print **aborted**, not completed.
- The scan cleanup also reports one emulator protocol violation. These memory
  and cleanup failures remain unresolved; no assertion is made that they are
  caused by this new profile or that they reproduce on N16R8 hardware.

A separate native IPP run selecting `canon-g1010` completes and decodes one
full A4 page at each of 300/600 dpi with the expected 24-byte ink header and
CMYK raster. This is host/mock coverage, not G1810 hardware acceptance.

## CAPT is a separate issue

LBP3000 already maps to `canon-capt-lbp3000` (`04a9:266a`). The built-in
CAPT backend uses bidirectional USB. The TCP 9100 session at the time of this
experiment forwarded socket data without relaying USB replies to the client.
See the [subsequent CAPT relay tests](lbp3000-offline-print.md). The cause of the
Windows CAPT unsupported-port message remains unconfirmed. G1810/PrintHand
success cannot validate LBP3000, and no LBP3000 hardware fix is claimed.

## Primary references

- Canon G1010 series manual (lists G1810):
  https://ij.manual.canon/ij/webmanual/Manual/All/G1010%20series/EN/CNT/Top.html
- Gutenprint 5.3.5 release source:
  https://downloads.sourceforge.net/project/gimp-print/gutenprint-5.3/5.3.5/gutenprint-5.3.5.tar.xz
- Source files: `src/main/canon-printers.h` (G1000 capabilities),
  `canon-modes.h`, `canon-inks.h` (`7_K2C3M3Y2`), and `print-canon.c`
  (`canon_init_setImage`). `tools/gutenprint_ref/build_ref.sh` selects
  `bjc-G1000-series` to generate an independent oracle.
