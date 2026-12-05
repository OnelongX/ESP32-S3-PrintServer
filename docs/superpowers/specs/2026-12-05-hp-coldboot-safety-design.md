# OnePrint HP cold-boot firmware safety design

Date: 2026-12-05
Baseline: main, 7d52a9d
Status: detailed specification explicitly confirmed by the user on 2026-12-05.

## Purpose and evidence

Make the existing standalone ESP32-S3 cold-boot firmware slot fail closed across model selection, storage and USB download. This is not a new raster encoder or physical printer acceptance. The reviewed HP archives are local research inputs, not trusted vendor distribution channels.

Confirmed defect: PrinterView uploads without a PID, target.ts defaults to zero, and both USB download checks treat stored PID zero as a wildcard. The existing CRC detects storage corruption, not model compatibility or authenticity.

The supplied 1018 and 1020 images contain matching model identities. The P1007-named image identifies P1005; the P1008-named image identifies P1006. Shared firmware is possible but unproven. Never establish compatibility from the filename alone.

## Alternatives and selected scope

1. Strict model binding plus reviewed-content pinning (selected): narrow initial coverage, deterministic rejection of altered or cross-model images.
2. Manual model selection plus superficial format checks: more flexible but cannot reliably reject a wrong image with a plausible header.
3. Bundle vendor images: rejected because provenance and redistribution permission are not established.

Initially admit only these exact locally reviewed payloads:

| Model | USB VID:PID | Bytes | SHA-256 |
| --- | --- | ---: | --- |
| HP LaserJet 1018 | 03f0:4117 | 129143 | 5aeaca1afb6c9e0baa8f20b70b8b5c49701b6b5a97f1014ad750227d71548cf6 |
| HP LaserJet 1020 | 03f0:2b17 | 126151 | c14fdf0af84d1df40545eef7c7d4e2e07dd58fe933e14cc7c29697209e87cd01 |

These hashes pin inspected artifacts; they are NOT vendor signatures or proof of authenticity/physical compatibility. Other firmware versions require explicit review and a policy update. No arbitrary force override. P1007/P1008 and other previously recognized cold-boot PIDs remain detectable as needing firmware but cannot automatically receive an unreviewed payload.

## Architecture

### Portable policy

Introduce a small platform-independent policy module under src, with model lookup, exact VID/PID matching, strict PID parsing, length/hash admission and human-readable rejection reasons. Cryptographic digest computation uses the platform SHA-256 implementation behind an adapter; host tests use synthetic fixtures and do not contain vendor payloads. Test policy decisions with exact approved digest constants plus wrong-length, wrong-model and modified-digest cases; separately test production digest computation against public standard vectors.

New uploads require exactly one nonempty PID parameter, decoded once, containing exactly four hexadecimal digits for an admitted model. Reject zero, overflow, trailing junk, duplicate parameters, malformed escaping and truncation. Name is display metadata only and cannot select a model. Preserve existing authorization requirements.

### Upload and storage

Keep /api/printer-fw and the 64-byte PFW1 header, existing prn_fw partition, internal OTA identity and NVS unchanged. The API no longer accepts wildcard uploads.

Stage the entire bounded HTTP payload in temporary memory, preferring PSRAM, and compute/check its length and SHA-256 before any flash erase. The existing partition limit remains the absolute upper bound; reviewed model lengths permit earlier rejection. If allocation, body reading, timeout, parsing or content validation fails, leave the previous slot unchanged and never start a USB download.

After admission, erase/write the single slot with the header committed last. Recheck stored payload before allowing USB use. This is NOT a dual-slot transaction: an interruption or flash failure during an admitted replacement can lose the prior image. In that case leave the header invalid and report failure. Do not change the partition layout or claim power-loss preservation.

### Stored records and status

Separate stored-record integrity from permission to download. An old CRC-valid wildcard record is retained and displayed as blocked, not erased or silently rebound. Explicit old records are eligible only if their VID/PID, length and full payload digest satisfy current policy.

Retain existing status fields for compatibility and add explicit eligibility/blocked-reason information, plus model choices sufficient for the UI. A partition being present means only storage support, not support for a connected printer. Do not expose secrets or label CRC as authenticity verification.

### USB lifecycle and mutual exclusion

Remove all PID-zero matching. Automatic scheduling and the worker both require exact VID/PID and current payload admission. Serialize flash modification and USB firmware reads so POST/DELETE cannot race a pending worker; ownership must be acquired before checking the slot and retained through the operation. Preserve ordinary print/scan/OTA busy checks.

Track attachment generation across disconnect. After USB job acquisition, recheck the current attachment and identity before sending the first byte; abort on a changed/disconnected device, including replacement with the same VID/PID. Mark upload completion only for the attachment that actually received the data. Release resources and ownership on every failure path. This cannot prove real-device protocol behavior and does not replace physical validation.

### Web interface

Require explicit selection of 1018 or 1020 before choosing/uploading a file. The TypeScript helper requires a PID argument and also rejects invalid targets at runtime. Show the selected target and the stored binding, blocked legacy state and readable server rejection reasons. Remove generic claims that any sihp file will work. Warn that only reviewed image versions are accepted, P1007/P1008 are pending verification, and one slot stores one model image at a time.

Do not advertise firmware storage as a guarantee of end-to-end printing. No changes to raster encoders or emitted print bytes.

## PPD and binary handling

The 806 PPDs are offline reference data, not 806 added working printers. No runtime CUPS/hpcups dependency, no PPD import into production model matching in this scope, and no 6000-printer claim. Keep archive contents, firmware payloads and extracted PPDs out of tracked source, web assets and OTA packages. Only inspected metadata, lengths and digest constants may be tracked.

## Verification contract

1. Demonstrate red regression tests for missing/wildcard PID and unsafe binding before changing production behavior.
2. Portable/native tests: strict parsing, model/digest/length policy, legacy records, unchanged-slot rejection, flash failure/header-last behavior, lock contention, disconnect/reconnect, post-acquisition identity checks and all cleanup paths. Use bounded synthetic firmware and controlled platform stubs where needed, not vendor binaries.
3. Web tests: request includes selected PID; omitted/invalid PID cannot fetch; explicit target selection; blocked legacy status and server errors are visible. Run TypeScript/Svelte checks and production asset build.
4. Run tools/run_tests.sh with GUTENPRINT=1 AIRPRINT=1 WEB=1 when available, firmware builds/symbol checks and tools/qemu_selftest.sh for firmware changes. Record actual results, including preexisting failures and infrastructure limitations; do not convert an exit code alone into universal acceptance.
5. No device connection, flashing/OTA, reboot, real print or scan under this request. No commit or push without a later explicit request.

## Acceptance and exclusions

Accepted code must have no wildcard firmware path; reject unreviewed/cross-model images before erase; keep legacy data visibly blocked; prevent overlap between firmware-slot writes and USB reads; and require explicit target selection in the UI. Host fixtures establish software regression behavior only. Vendor provenance, P1007/P1008 shared-image compatibility, physical HP acceptance and broader printer support remain open.
