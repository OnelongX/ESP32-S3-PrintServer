# OnePrint branding design

Approved scope: the user approved the unified outward-facing rename on 2026-12-05.

## Names
- Product/UI name: `OnePrint` (workbench, USB diagnostics, setup portal, OTA page and current README/banner).
- Fresh-build default discovery name: `OnePrint`.
- Fresh-build default hostname: `oneprint` (`oneprint.local`).
- Setup SSID: `OnePrint-Setup-XXXXXX`; retain the MAC suffix and password behavior.
- Future customer-facing artifacts: `OnePrint-esp32s3-n16r8-<version>-ota-unsigned.bin` and a matching manual-upgrade ZIP.

## Compatibility
Retain ESP-IDF project name `usb_host_probe`, hardware/QEMU image profile markers, OTA package magic and signing key/public key, HTTP/API/authentication identifiers, partition layout and NVS schema/keys. Do not rename the repository, change printer protocol bytes, or rewrite historical evidence/versions. Do not read local secrets. Saved/custom names and build-time `.env` overrides continue to win. No automatic migration of names: saved old names remain until the user edits them. Blank saved names use the new firmware defaults. Describe this in both current READMEs.

## Version / artifacts
Advance source version to `0.3.29-oneprint` (newer than the previous separately built `0.3.28-capt` test image). Preserve the earlier OTA files unchanged. If producing a new manual OTA package, use a clean source snapshot plus current tracked edits without local `.env` or generated local configuration. Do not create a new signing key or claim a signed release.

## Verification / non-goals
Test config generation in a temporary directory with synthetic custom names; check the SSID and stable internal identifiers. Extend mocked-browser desktop/mobile tests with branding and route-title assertions. Run web checks/build/tests, host suite with Gutenprint/AirPrint, and S3/QEMU builds plus the existing emulated print checks. Existing IPP/JPEG, geometry, sanitizer and emulated-memory failures remain limitations, not fixed by a rename. No actual board operation, commit, push or customer delivery is authorized by this rename.
