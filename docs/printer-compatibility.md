# USB printer identity and public catalog audit

## Scope (2026-12-05)

This pass improves **automatic selection of existing encoders**, not hardware
support certification. No new protocol encoder or public model database is
embedded in the firmware. Public names, an upstream driver recommendation, and
a successful RAW9100 print from an app are not proof that this firmware can
encode a page for that printer.

The matcher still prioritizes exact USB VID:PID profiles. IEEE1284 keys are
matched exactly, case-insensitively, with whitespace trimmed at key/value
boundaries. Oversized fields are rejected rather than prefix-truncated. Canon
model-only profiles cannot override another manufacturer's nonzero VID.

Exact command aliases include `PostScript 3`, `Adobe PostScript 3`,
`Adobe Level 3 PostScript`, `PostScript Emulation`,
`PostScript Level 3 For Mac Emulation`, `PCL 5 Emulation`, and
`PCL 6 Emulation`. PostScript/PCL5 token matching now uses explicit spellings,
not arbitrary prefixes. The ambiguous `PostScript Le` string is not a
PostScript capability. Existing protocol priority is unchanged: e.g. PCLXL
before PostScript, and PostScript before PCL5.

## Sources and reproducibility

Public references:
- [OpenPrinting Foomatic database](https://github.com/OpenPrinting/foomatic-db)
- [USB IDs database](https://github.com/usbids/usbids)

Snapshot fetched on 2026-12-05 (the mutable `master` URL is **not** a pinned
revision; hashes identify the exact bytes investigated):

| Input | SHA256 |
| --- | --- |
| `https://codeload.github.com/OpenPrinting/foomatic-db/tar.gz/refs/heads/master` | `453bdfa47fcd638cbb11072d1397ccffb602efbd9531f34d2d8d28da5184ebd6` |
| `https://raw.githubusercontent.com/usbids/usbids/master/usb.ids` | `c3d04520dbf4a2e02aa43753dff35d3acbe44900984dba2de9d7344d4fe281ee` |

Only the 6,023 `db/source/printer/*.xml` files were extracted into a local
research directory; all parsed. The investigated autodetect blocks do not
provide a complete structured USB VID:PID table. USB IDs identifies vendors and
products, not their page-description languages. Its legacy text needed a
byte-preserving Latin-1 decode in this snapshot.

Examples behind the aliases: `Xerox-Phaser_4510B.xml`,
`Xerox-Phaser_8200B.xml`, `Kyocera-FS-1020D.xml`, `Lexmark-E120n.xml`,
`Lexmark-Optra_E321.xml`, and `Lexmark-E230.xml`.

Build/run from the repository root on a native host:

```sh
make -C host
host/bjl_host match 04a9 266a ''
host/bjl_host match 0 0 'MFG:Xerox;CMD:Adobe PostScript 3;'
python3 tools/test_printer_catalog.py
python3 tools/audit_printer_catalog.py /absolute/path/to/printer-xmls \
  --matcher /absolute/path/to/host/bjl_host > /tmp/printer-audit.json
```

`match` prints one driver ID or `none`; either outcome exits 0. Invalid hex or
arity exits 2. The audit is offline, uses no shell, and sends zero VID/PID to the
same portable matcher. USB autodetect identity takes priority over general
identity; fields are never combined across transports. An explicit IEEE1284
string wins over synthesized MFG/MDL/CMD fields. Top-level make/model and the
upstream recommended driver are **not** inputs to selection. Synthesized XML
fields cannot insert extra semicolon-delimited capability fields.

The deterministic JSON records include the source-relative filename, raw XML
SHA256, device ID, matched driver (or null), and upstream recommendation. XML,
identity and matcher failures are counted as errors, not unknown printers.
Exit status is 1 for record errors, 2 for invalid configuration, 0 otherwise.
The script validates matcher output shape; use the trusted, freshly built host
binary. It does not validate or install third-party drivers.

## Measured catalog result

Comparison used the matcher from `fa6730e` versus this working candidate, with
the **same** XML identity extraction and source snapshot:

| Category | Baseline | Candidate |
| --- | ---: | ---: |
| Total printer XML files | 6,023 | 6,023 |
| Matched an existing encoder | 3,296 | 3,308 |
| Identity present, no match | 1,093 | 1,081 |
| No usable autodetect identity | 1,634 | 1,634 |
| Record errors | 0 | 0 |

There are 12 newly matched records and 76 changed non-null selections, with no
matched-to-unmatched transitions in this snapshot. Most changed selections are
Xerox/Tektronix records advertising both `Adobe PostScript 3` and `PCL`: they
now follow the existing preference for PostScript over PCL5. Lexmark emulation
aliases select PCLXL/PCL5 rather than treating `PostScript Le` as proof of
PostScript. These are **matching statistics**, not a supported-printer count.
The audit has no real USB VID/PID inputs and cannot validate foreign-VID guards;
separate native regression tests cover those.

## Target: about 6,000 printers actually printing

The user's goal is actual printing compatibility, not a 6,000-entry name list.
This pass does **not** meet that goal. Even the 3,308 matches below have not
been physically certified; the 1,634 records without identity are not evidence
of either support or non-support.

The audited matches are concentrated in existing protocol families:

| Encoder | Matching records (not verified printers) |
| --- | ---: |
| generic-ps | 1,898 |
| generic-pclxl | 759 |
| epson-escpr | 464 |
| generic-pcl5e | 157 |
| hp-zjstream | 9 |
| generic-spl2 | 9 |
| generic-brlaser | 8 |
| hp-zjstream-pro | 4 |

**Deployment decision confirmed by the user on 2026-12-05: standalone
ESP32-S3.** Runtime conversion must not depend on a PC, NAS, Raspberry Pi or
cloud service. Development-time source research, catalog generation and host
regression tests are not runtime dependencies. The assisted-conversion option
is not selected. The shared-encoder/model-profile direction with CAPT priority
has also been approved; the written implementation scope was approved on 2026-12-05.
Neither decision authorizes hardware operations.

The proposed direction is shared on-device protocol encoders with compact,
evidence-backed model profiles and bounded line/strip processing. Model counts
must not substitute for encoder support. Driver availability, redistribution
constraints, USB handshakes, memory/flash budgets and per-model acceptance still
need review. No promise of 6,000 working models follows from the database.

Build a compatibility ledger that distinguishes identity evidence,
encoder/reference verification, simulator/transport tests and physical
acceptance. An app's successful RAW print establishes a working route for that
app's output, not S3-side encoding. The user approved the shared-encoder/model-profile
direction with CAPT priority on 2026-12-05. The written scope is in
`docs/superpowers/specs/2026-12-05-s3-standalone-printer-design.md` and was approved by the user on 2026-12-05 before implementation; no 6,000-model support claim follows.

## Unresolved devices and acceptance boundaries

- The screenshot appeared to show `04b8:003b`. That PID is absent under vendor
  `04b8` in the fetched USB IDs snapshot. This is not enough to identify a model
  or assign ESC/P-R. Unknown IDs still return no match. ESCPL2-only Epson,
  PCL3GUI/PCL3 inkjets, XPS-only inputs and SPL-C/SPLC color devices remain
  unmatched by these monochrome fallbacks; see
  [`splc-color.md`](splc-color.md) for the 2026-12-16 SPLC correction.
  A separate HP DeskJet 1110 PCL3GUI2 colour profile was added on 2026-12-17;
  it does not make generic PCL3GUI inkjets match those laser fallbacks. See
  [`hp-deskjet1110-pcl3gui2.md`](hp-deskjet1110-pcl3gui2.md).
- CAPT/LBP3000 already has a `04a9:266a` mapping. This pass does not repair its
  USB handshake or the OUT-only RAW9100 transport. Those remain a separate
  investigation; an app's successful encoded RAW job is not a firmware encoder
  validation.
- The prior experimental G1010/G1810 profile and IPP callback-error fix are
  preserved. See `canon-g1010-experimental.md`; G1000 oracle equivalence is not
  G1810 physical acceptance.
- No flash, reboot, real print or scan was performed for this pass.

## Verification of the reviewed candidate (2026-12-05)

- Test-first reviewer regressions reproduced two failures for the spaced
  `PostScript 3` alias and one uncaught `LookupError` for unknown XML encoding.
  After the minimal fixes, all **15 catalog/CLI tests** pass, including continued
  auditing and JSON/error status after a bad record. Native matcher selftest
  reports zero failures.
- `GUTENPRINT=1 AIRPRINT=1 bash tools/run_tests.sh` exited 0 on the reviewed
  source. Its 28 Gutenprint stream comparisons match except for the documented
  blank-line padding. IPP 1.1 reports 24/0 and IPP 2.0 reports 25/0; IPP
  Everywhere still reports 25/1 (the known unsupported image/jpeg requirement).
  URF/PWG generated inputs have known geometry differences. Scanner cancellation
  cleanup diagnostics still report two reply-bytes-unread violations; exit 0
  must not be described as universal protocol conformance.
- `esp32s3` and `qemu` firmware builds succeeded; symbol checks report 7,325
  and 4,832 functions respectively. The first combined build's QEMU linker
  metadata parse failed; retrying that environment without source changes
  succeeded. The transient cause was not established or patched.
- The final isolated QEMU adapter **exited 1**, not a full pass. Direct 300/600
  dpi CRCs match native (`ff7b1f0b` / `b10887b8`); IPP 300 dpi matches
  `4e1055b4`. IPP 600 dpi did not complete within the test, with repeated
  `no mem for receive buffer` in the emulated Ethernet driver. The adapter's
  displayed CRC for that case is the previous 300 dpi job, not a completed
  600 dpi stream. No terminal result for that 600 dpi job was established.
  Later web/scan checks were not reached in this final run. The failed adapter
  left QEMU running; that exact test process was stopped after log capture.
  QEMU has no emulated octal PSRAM; this neither establishes a new hardware
  regression nor makes the failure an acceptance pass.
- Re-auditing all 6,023 XMLs after the reviewer fixes produced a report identical
  to the pre-review candidate: 3,308 matched / 1,081 unmatched / 1,634 missing
  identity / 0 errors. This remains metadata-only evidence.
- No physical device operation, commit or push was performed. The 6,000-printer
  goal and physical compatibility acceptance remain open.

Research logs in the diagnostic container are under
`/tmp/printer-catalog-investigation/`: `review-red.log`, `review-green.log`,
`full-native-reviewed.log`, `candidate-reviewed-report.json`, and
`qemu-reviewed.log`. The final emulator output is preserved at
`/tmp/tmp.2k2R4NKkon`; earlier adapter results are not substituted for this run.


## Approved standalone CAPT implementation (2026-12-05)

The bounded first implementation is recorded in `capt-validation.md`; its four-profile
evidence ledger is `capt-evidence.json` (offline, not a firmware model database).
Two reproduced false-completion/error-latching defects are fixed; 1400 CAPT
assertions and 5 ledger tests pass, without changing known-good output signatures.
No profile/alias or hardware support count has been added. All four profiles still
lack independent CAPT reference, CAPT firmware-device-emulator and physical acceptance.

Both firmware builds pass. The newer isolated QEMU run exited 1: direct 300/600
and IPP 300 match; IPP 600 explicitly aborted with zero output, scan 300 failed
OOM and scan cleanup had one protocol violation. Web and scan 150 passed.
These are general PIXMA regressions, not CAPT acceptance; the earlier catalog-pass
and QEMU-timeout results above are historical. No hardware operation occurred.

Final CAPT-scope full native run (`/tmp/capt-standalone/full-native-final.log`)
exits 0 but is not a protocol/sanitizer clean pass: IPP Everywhere 25/1 (JPEG),
URF/PWG difference, scanner cleanup 4 violations across 3 sessions, and UBSAN
null-argument diagnostics at ipp.c:189:5 in airprint.log and airprint-cancel.log.
CAPT itself passes 1400 checks and the ledger passes 5 tests; 28 Gutenprint
comparisons retain documented blank padding. Do not substitute older counts
from the catalog review above for this final run.
