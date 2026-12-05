# USB driver compatibility: first optimization pass

## User direction and implementation scope
The user requested optimization following the discussion of using USB identity plus public compatibility data to improve automatic matching, without treating a name database as an installed encoder. This pass is deliberately bounded to existing drivers. No hardware, OTA, reboot, printing or scanning is authorized. Existing experimental G1010 and IPP error changes remain intact and uncommitted.

## Options
1. Import thousands of USB/model names directly into automatic selection: rejected, identity does not establish encoder compatibility.
2. Add source-backed command aliases, normalize IEEE 1284 fields and validate manufacturer boundaries: selected; improves matching without adding encoders or changing raster output.
3. Port whole additional printer protocols: deferred until an exact target and independent protocol oracle are available.

## Design
- Keep exact VID:PID selection and existing profile priority unchanged.
- Normalize case and ASCII whitespace at IEEE 1284 key/value boundaries; never match a truncated value or a prefix of a field key.
- Add exact command spellings from OpenPrinting records for PostScript and PCL emulation. Do not infer a protocol from arbitrary substrings or from model popularity. Ambiguous truncated spellings such as `PostScript Le` stay unsupported.
- Model-only matches for a driver with a fixed USB VID must not override a different nonzero VID.
- Preserve the negative cases for PCL3GUI, XPS-only and ESCPL2-only Epson devices. Do not claim 04b8:003b is an identified model or a supported printer.
- Add a host-only driver matcher CLI plus an offline Foomatic audit tool. Its output says `matched` or `unmatched`, never physically supported; it does not generate firmware registrations or download code. Record XML parse failures and exact source hashes.

## Verification
TDD for whitespace/case/long fields, field-prefix and truncation rejection, exact protocol aliases and lookalikes, vendor mismatch, CLI validation and offline audit. Re-run native full print/IPP/Gutenprint tests, both firmware builds and the isolated QEMU adapter. Report existing QEMU low-memory failures separately; no physical acceptance is implied.

## Source snapshot investigated on 2026-12-05
OpenPrinting foomatic-db master archive: 6023 printer XML files, all parseable; archive SHA256 453bdfa47fcd638cbb11072d1397ccffb602efbd9531f34d2d8d28da5184ebd6.
The checked snapshot has no structured USB vendor/product-id entries in printer autodetection fields. Its value here is IEEE 1284 metadata, not a complete VID:PID map.
USB IDs master SHA256 c3d04520dbf4a2e02aa43753dff35d3acbe44900984dba2de9d7344d4fe281ee: vendor 04b8 is present; product 003b is absent under that vendor. Decode this source as a legacy byte-oriented name list, not unconditionally UTF-8.
