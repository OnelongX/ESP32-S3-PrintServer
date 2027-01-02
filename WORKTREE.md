# USB/IP optimization worktree

## 0.5.30 LAN OTA and QR lookup on the MFC-7470D board (2027-01-02)

- Verified the normal package below and sent one authorized LAN POST via `tools/signed_ota.py`. HTTP 202, 0.5.28 ota_0 to 0.5.30 ota_1, valid and locked. Cloud reporting confirmed 0.5.30. USB printer connected, print and scan idle, USB/IP ready.
- Three LAN lookups including the settings token took 76, 98 and 121 ms. Each returned the same permanent revision 1 with 37 rows and no follow-up reads. These timings exclude browser rendering. No code rotation, print or scan was requested.

## OnePrint 0.5.30 stable release (2027-01-02)

- Deployed QR prefetch support to the private control service after backup and isolated tests. The service passed 98 checks with two optional fixture skips. Release API tests passed 18/18. The existing OTA policy and fixed codes were preserved.
- Published the normal ESP32-S3-N16R8 package `release-0.5.30/ota/OnePrint-0.5.30.espota`, 3,121,820 bytes, SHA-256 `f0962dd73de7a77fbec62ed594fff31dc4ea80c1789e43a5f700ea85c5578d38`. Verified the origin and public stable manifests, then downloaded the public package and checked the normal image, digest and P-256 signature with `tools/n16r8_harness.py`.
- `pwsh -NoProfile -File tools/preflight.ps1 -E2e` passed 17 groups including the new QR host test, both builds, browser tests and QEMU boot and MFC-7470D scenarios. The optional full host suite was skipped. Separately ran the site tools simulation with ONEPRINT_SITE_OTA pointing at the signed 0.5.30 release, including chip guard and download checks.
- No device upgrade was dispatched. On-board QR timing, rotation and reconnect are still pending.

## Home QR latency, local work based on 0.5.29 (2027-01-02)

- The existing board on 0.5.28 took 4.45 s and five status reads in one fixed-code lookup. Another read returned 503. No codes were rotated. Do not put QR payloads, matrix rows or tickets in diagnostics.
- Signed ESP32 polls advertise the cached revision only when remote printing has a local route. An upgraded service can return the matrix on the first idle response and after rotation, or confirm the revision to renew a 60 s RAM lease. The old on-demand API remains the fallback. LAN admin, CSRF and token checks still apply. Cloud permission and the current printer are checked again at claim time.
- The normal and USB/IP builds retain the development base version. Only temporary preflight packages were signed and verified. The public stable package has not changed. A release requires a new version and a matching private control service rollout.
- Ran `pwsh -NoProfile -File tools/preflight.ps1 -E2e` with 17 passes, no failures and the optional full host group skipped. Includes 54 web unit tests, QEMU boot and 7470D IPP, DPI and scan checks. The site signed fixture was not set. A separate Git Bash full run stopped at missing GNU make after 12 hardware harness tests.
- The native scan cache test passed with GCC -std=c11 -Wall -Wextra -Werror and was added to the portable suite after its run. A separate simulated LAN test covered pending/reopen, feedback coexistence, bad token, timeout, offline, disabled remote printing, USB/IP and USB swap. The private service ran 98 passing tests with two optional archived fixture skips.
- Edge mobile and desktop workbench tests exercised both an immediate matrix and deferred reads. In ten simulated hits with 68 ms and 46 ms request delays the canvas appeared in 141 to 233 ms with zero status reads. Physical latency, heap headroom, administrator rotation and reconnect on updated hardware remain unverified. No deployment or device upgrade.

## OnePrint 0.5.29 stable release (2027-01-02)

- Published the normal ESP32-S3-N16R8 OTA with the #7 and #8 changes below. The signed package is 3,119,484 bytes with SHA-256 `d4db83d8751f484f5ae8f16916426f9b8fc34763d5378762f3bcb04907f73982`. The origin and public stable manifests returned 0.5.29. The public download matched the package hash and passed P-256 verification.
- Preflight passed 15 checks with no failures. The optional full host and web E2E groups were skipped. The separate Edge workbench checks are recorded below. N16R8 image and package validation passed.
- Cloud diagnostics were deployed on the current production image. Management access checks returned 200 for the dashboard and 401 for unauthenticated device listing. The existing OTA policy was unchanged. No customer upgrade was initiated.
- Hardware acceptance remains open for iPhone AirPrint to L1110 and Windows RAW 9100 to P1108. The following sections record the earlier local tests.

## HP P1108 RAW 9100, feedback #8 (2027-01-02)

- Local 0.5.28-based build includes the L1110 change below. No OTA package, release, production changes or device access. IPP and web output were reported working. The four older UI messages do not establish a result code or a Windows handshake requirement.
- Limit the new bidirectional RAW path to 03f0:002a, USB printer protocol 2 with bulk IN, after FIFO acquisition. Exclude the USB/IP loopback proxy. Forward data unchanged, flush short bursts on TCP idle and relay only real USB replies, with bounded reads. No reply is valid. No USB control or vendor port monitor emulation. USB diagnostics now distinguish empty connections, USB byte counts and return-path errors.
- Passed raw9100_host with warnings as errors, including fragmented replies, silent printer, half-close, failure cases and CAPT. Temporary Winsock loopback harness used raw9100_session with simulated USB, 17-byte PJL query, binary response before FIN and 64 KiB exact payload. Portable tests passed (21 C + 12 Python), mobile and desktop workbench.mjs passed in Edge, normal build and qemu-smoke.ps1 -Rebuild -CheckWeb passed. QEMU verifies boot and web availability only. Full POSIX suite and real Windows/USB output pending.
- Acceptance requires the original Windows P1108 driver on RAW 9100, one test page and a second job. Check USB diagnostic mode, completed OUT byte count, reply and actual paper. Repeat IPP 631 to check handback. If no job arrives, capture only the event metadata and compare a print-to-file job via RAW before attributing failure to the USB protocol.

## EPSON L1110 Series, feedback #7 (2027-01-02)

- Local build based on 0.5.28, no signed OTA or deployment. The ESC/P-R switch in 0.5.21 and 0.5.28 lost the E to a hex escape. The old 0.5.28 image contained `1b 28 52 06 00 0e 53 43 50 52`. Both rebuilt images contain the correct `1b 28 52 06 00 00 45 53 43 50 52`. No driver selection or scaling change.
- Before the fix, the updated drivers_host failed five checks (URF, PWG and three A4 cases). After the fix, `pwsh tools/run-portable-host-tests.ps1` passed 21 C and 12 Python suites. The generic ESC/P-R round trip from net_printer_host also passed in isolation on Windows.
- Replayed the synthetic Epson ESC/P-R 1.8.10 L1110 A4 reference as 360 dpi URF and PWG through raster_decode and the driver. Both matched the mode switch through setn, all 1,402 emitted row positions and decoded RGB data, and endp through job exit. The reference input stays outside this repository.
- `pwsh tools/build-n16r8.ps1` and `pwsh tools/qemu-smoke.ps1 -Rebuild -CheckWeb` passed. QEMU covers boot, IPP readiness and web state only. Full POSIX/Gutenprint/AirPrint suite and physical iPhone to L1110 output still pending. Check the built-in test page and an iPhone A4 page with text and color blocks before marking verified.

## OnePrint 0.5.28 remote PDF on MFC-7470D (2027-01-02)

- A 0.5.27 signed cloud job started, then the ESP32-S3 rebooted before reporting a page. Reset 4 and the matching ELF dump showed a panic in FreeRTOS task selection. Stack exhaustion is the leading explanation. The 16 KiB internal cloud stack could not accommodate some FreeType frames alone. Both cloud and P2P paths now parse and render on a separate 64 KiB PSRAM stack. Keep signing and progress requests on the cloud worker.
- Ran `pwsh tools/preflight.ps1` twice. Each run passed 15 checks including normal and USB/IP signing with temporary packages, QEMU boot and the 7470D regression. Web E2E and full host tests were skipped. The final build passed 54 web tests. Flashed the normal image over COM6 with esptool. Final application size 3,118,256 bytes, SHA-256 `93f48ca851d768256b2e8264163dec9ba2bff701b0e043954de0715ebe714447`. Startup internal heap was 32,767 bytes free with a 19,456-byte largest block. No OTA release.
- Exercised QR retrieval and decoding, claim, upload and status using synthetic single-page JPEG-in-PDF documents through the public service. First build sent 94,120 bytes in 18.5 s and the operator confirmed text and grayscale. Final build sent 541,504 bytes in 30.3 s. Progress and receipt both reported 1/1 at 600 dpi. The renderer logged 51,236 bytes minimum stack headroom. No unexpected reboot on either test.
- The operator confirmed that the final page printed completely, including both top and bottom markers. The original document was not replayed. Phone WebRTC, multi-page documents and other printers remain outside this hardware check.

## OnePrint 0.5.24 lossless traffic reduction & WebRTC DataChannel P2P K2 package (2027-01-01)

- Built clean-room ESP32-S3 N16R8 normal (`3,112,096` B, `26%` free, app SHA-256 `d764cdeba6258c579f488642dbb145a4f3377cf9b042cd28926a46c12f34dff8`) and USB/IP (`3,112,096` B, `26%` free, app SHA-256 `ac8fa4202c34be476193c525afe067a19da13d78edeea4f63a7287a41be9cce6`) images in `espressif/idf:v6.1.1` (`.env.example` defaults only; no local secrets). Both passed `tools/n16r8_harness.py` and `test_n16r8_harness` (11/11 OK).
- Added 100% lossless traffic reduction + true browser-to-ESP32-S3 P2P:
  - Zero-malloc bounded raw-DEFLATE (`pdf_inflate_raw_bound`) + per-block SHA-256-authenticated `sha256-32k-z1` streaming on both `/api/v1/control/remote` and `/api/v1/control/cups` (`80%–97%` wire reduction, `v1` fallback preserved).
  - Direct native vector PDF delivery (`type = pdf|pdf-2s|pdf-2t`, `X-OnePrint-Remote-Pdf: native-v1`, `<= 2.5 MiB`) with pre-USB `pdf_open` validation and native 600/300 dpi `rp_render_pdf_doc()`.
  - Delta `poll` heartbeat (`X-OnePrint-Poll-Keep: v1`) stripping unchanged `diagnostics.events` & `probe` (~85% standby reduction).
  - Portable C WebRTC DataChannel responder (`src/webrtc_p2p.c/.h`, STUN/ICE + NAT hole-punching + DTLS 1.2 `0xC02B` EMS + SCTP + DCEP over PSA Crypto, zero `sdkconfig.defaults` change, PSRAM-only on-demand allocation, `X-OnePrint-Remote-P2P: webrtc-v1`) with 2.0s automatic cloud fallback.
- Verified: real Headless Google Chrome (`chrome.exe --headless=new`) `RTCPeerConnection` <-> `host/webrtc_p2p_host` transferred `1,572,864` bytes (1.5 MiB) in `354 ms` with exact SHA-256 match (`09bd3405...`); `oneprint-control` Docker unit suite `69/69` PASS; `tools/verify_ota.py` + `tools/n16r8_harness.py` PASS.
- Signed `OnePrint-0.5.24.espota` (`3,112,236` B, SHA-256 `000c563245cd683d32ebb5e777c7b3457e9f9afa59d1e570d2ca532e4915b5c4`) offline with `K2` (`ota_next_public_key.inc`); uploaded to `oneprint.cloud` while keeping `stable.json` on the `K1`-signed `0.5.21` bridge (`7e213c3a...`), and updated `ota_policy` (`esp32s3-n16r8 -> 0.5.24`).
- Pending / unverified: physical board flash, live WAN/NAT WebRTC P2P field test, paper output, and live hardware OTA reboot acceptance.

## OnePrint 0.5.23 remote-print v2 K2 package (2027-01-01)

- Built the clean-room ESP32-S3 N16R8 normal (`3,085,632` B, app SHA-256 `4b55a857cf538fd4b172f29f06a8fe0438cfa888c14220f920245b24da37f462`) and USB/IP (`3,085,632` B, `26%` free, app SHA-256 `4ee414a8d1da925140a53d856bbda3b1fd184d8a83fcac69aea1ef34a4d3bef6`) images in `espressif/idf:v6.1.1` (`.env.example` defaults only; no local secrets). Both passed `tools/n16r8_harness.py`.
- Added remote-print v2 upgrades: default `remote_enabled` on when `print_optin` is unset and cloud is enabled (preserving explicit off), signed cloud `rprint-mode <uuid> <on|off>` control (`X-OnePrint-Remote-Control: v1`), 32 KB `sha256-32k-v1` streaming CUPS up to `30 MiB` (`X-OnePrint-Remote-Cups: sha256-32k-v1`), Canon CAPT v2/v3 remote printing (`canon-capt`, `canon-capt-lbp3000`, `canon-capt-v3`, `canon-capt-lbp6000`), 50-page streaming raster ceiling (`urf-pwg-32k-v2`), hardware duplex advertisement (`DM1`/`DM3` + `pwg-2s`/`pwg-2t`/`color-2s`/`color-2t`), and live page progress + driver `note` failure reason reporting.
- Signed `OnePrint-0.5.23.espota` (`3,085,772` B, SHA-256 `ddbfe753c5dbfe51fcaffb8ee14f7819f11a900aaec82e4b14d9ae31e5fe14b2`) offline with `K2` (`ota_next_public_key.inc`); verified by `tools/verify_ota.py`. Uploaded to `oneprint.cloud` while keeping `stable.json` on the `K1`-signed `0.5.21` bridge (`7e213c3a...`), and updated cloud `ota_policy` (`esp32s3-n16r8 -> 0.5.23`).
- Verified: N16R8 static/negative harness 11/11 OK, C host `remote_print.h` assertions OK, web unit tests 53/53 + `svelte-check` 0 errors/warnings. Pending / unverified: physical board flash, paper output, and live hardware OTA reboot acceptance.

## OnePrint 0.5.22 forced-OTA K2 package (2027-01-01)

- Built the clean-room ESP32-S3 N16R8 normal (`3,084,176` B, app SHA-256 `4a249b5f4192d02e45d61802f8a6307f7594f482edc8c288bb65585afdcb335a`) and USB/IP (`3,084,176` B, app SHA-256 `85f5c645eace526afa3c56529afe2cd54ea0001d7ffa241fdd2059de9a0931fe`) images from `14ba8d0` + `PROJECT_VER "0.5.22"` in `espressif/idf:v6.1.1` (`.env.example` defaults only; no local secrets). Both passed `tools/n16r8_harness.py`.
- Signed `OnePrint-0.5.22.espota` (`3,084,316` B, SHA-256 `c00f090e61771f059955859e8d102f5c95e1fee812f5a573b8a73d2a425e5208`) offline with `K2` (`ota_next_public_key.inc`). Confirmed `K1` + `K2` embedded, `qemu_signing_key.inc` absent, and `tools/n16r8_harness.py --variant normal --package` PASS.
- Published `c00f090e...espota` to `oneprint.cloud` while keeping `stable.json` on the `K1`-signed `0.5.21` bridge (`7e213c3a...`) so `<= 0.5.19` local `/update` clients stay compatible; activated cloud `ota_policy` (`esp32s3-n16r8 -> 0.5.22`) with automatic two-hop `K1 (0.5.21) -> K2 (0.5.22)` bridging in `oneprint-control`.
- Pending / unverified: physical board flash, paper output, and live hardware OTA reboot acceptance.

## OnePrint 0.5.21 stable OTA (2027-01-01)

- Published the normal ESP32-S3 N16R8 image from b12c7bf with PROJECT_VER set to 0.5.21. The K1 signature supports older devices, including the original single-anchor 0.5.19. The payload embeds both production anchors and excludes the QEMU fixture.
- `release-0.5.21/ota/OnePrint-0.5.21.espota` is 3,084,556 bytes, SHA-256 `7e213c3aaa7defe5166afdbe0bd38221bc9f6167c57632f02b138b3ad1c053df`. The previous manifest and package were retained. Both stable endpoints returned 0.5.21 and the CDN download matched the signed file byte for byte.
- `pwsh tools/preflight.ps1` passed 15 checks, including both hardware profiles and QEMU boot and MFC-7470D simulations. Browser E2E and full POSIX host tests were skipped. `tools/ota-release.ps1`, `tools/n16r8_harness.py`, the 5b0cc0d single-anchor verifier and server checkOta all accepted this package.
- Updated the P1007 test case and ran `python tools/test_oneprint_adapter.py` (3 passed). Checked all eight HP model pins against both the compiled image and six distinct device firmware files. Server checkAdapter validated eight public and eight private manifests. Compiled and inspected the unsigned OPD1 v2 specification (3 drivers, 13 rules).
- No device dispatch or physical OTA, reboot, HP cold-start or paper acceptance tests.

## OnePrint 0.5.20 stable OTA (2027-01-01)

- Published the normal ESP32-S3 N16R8 build from 1e52464 with the local PROJECT_VER bump to 0.5.20. The original stable 0.5.19 artifact only trusts K1, so 0.5.20 is the K1-signed bridge for OPD1 and dual-anchor verification. Keep this bridge available for devices through 0.5.19 before adopting K2 signatures.
- `release-0.5.20/ota/OnePrint-0.5.20.espota` has 3,084,556 bytes, SHA-256 `78ebc97380522b187914ac656e050e2653123f5738195f672a68737e1324b4f2`. The 3,084,416-byte image includes K1 and K2 and excludes the QEMU fixture key.
- `pwsh tools/preflight.ps1` passed 15 checks with zero failures and two optional skips (browser E2E and full POSIX host tests). QEMU boot and MFC-7470D simulations passed. The missing ESP_ROM_ELF_DIR affected debugger setup. Both hardware builds completed.
- `tools/ota-release.ps1`, `tools/n16r8_harness.py --build build --variant normal --package` and the 5b0cc0d single-anchor verifier passed for the release artifact. Server-side checkOta confirmed key slot 1. Published via publish.js over SSH, retaining the previous manifest. Both public stable manifests returned 0.5.20 and the complete CDN download matched the signed package byte for byte.
- No device dispatch, physical OTA, reboot, or paper testing. The control service at eed7261 still treats 0.5.19 as K2-capable. See docs/ota-key-rotation.md.

## OnePrint 0.5.19 P0-P3 Cloud & HP Firmware Optimization (2027-01-01)

- Fixed 4 transcribed HP cold-start `.dl` SHA-256 pins (`1005`, `P1005/P1007`, `P1006/P1008`, `P1505`) across `src/printer_fw_policy.c`, `tools/oneprint_adapter.py`, `oneprint-api/{server.js,publish.js}`, and `oneprint-control/hp-targets.js` to match the real verified `.dl` binaries (`ab3c50a`, `366b120`).
- Signed and deployed all 16 renewed 1-year HP cold-start adapter manifests (`revision = 3`, 8 public + 8 private, valid until 2028-01-01) plus all 6 unique verified `.dl` binaries (including the 128,999-byte `9a6d03c8...dl` HP 1020 `FWVER:20080222` payload) and cut over `oneprint-api:20270101` (`https://api.oneprint.cloud/firmware/v1/9a6d03c8...dl` verified `200`, 128,999 B).
- Published `OPC1 v8` (51 entries, adding `04b8:0038 EPSON L300 Series -> epson-escp2`, `sha256: 56b1ca8d...`) and `OPD1 v2` (`docs/driver-packs/fleet-v2.json`, 3 drivers + 13 rules, `sha256: c48fef3e...`).
- Deployed `oneprint-cups:fallback-v2` (11,812 PPDs: `libc6:i386` + official Brother DCP-J100 / DCP-J105 / DCP-T300 `.deb` drivers + 55 Canon `cnijfilter2` PPDs + auto-resolution `< 4 MiB` fallback `BRResolution=PlainFast` / `Resolution=360dpi`) and `oneprint-control:fallback2-f22df99` (multi-stage `--target test` passed 83/83 tests in Docker; added Overview signed-manifest expiry alerts monitoring `/data/adapters` + `/hp/private-adapters`).
- Pre-seeded 3 live verified Cloud CUPS fallback rules: `04f9:02fc Brother DCP-J100` (`2.15 MiB`, `BRResolution=PlainFast`), `17ef:5629 Lenovo M7206` (`49 KiB`, `br7055.ppd`), and `04b8:002a EPSON L800` (`1.10 MiB`, `Resolution=360dpi`). Physical paper verification remains pending.

## OnePrint 0.5.19 OPD1, dual-anchor OTA & Cloud CUPS fallback (2027-01-01)

- Firmware `0.5.19` (`439ae55`): completed `OPD1` local parameterized driver & enhanced matching pack (`OPD_ENG_ZJSTREAM`, `OPD_ENG_PANTUM_PL`, `OPD_DRV_SCANNER`, `opd <uuid> clear`, `DriverPackCard.svelte`) and added dual-anchor ECDSA P-256 OTA verification (`K1` + exportable `K2` in `src/ota_next_public_key.inc`, `tools/sign_ota.py`, `tools/verify_ota.py`, `tools/test_ota_dual_anchor.py`). Verified via `pwsh tools/preflight.ps1 -SkipBuild -SkipSign -SkipQemu`: 9 passed, 0 failed (21 C + 12 Python + 53 Web tests); full ESP32-S3 N16R8 firmware build, QEMU run, and physical board flash/paper acceptance were not run on this machine.
- Signed cloud artifacts published to `oneprint.cloud` / `api.oneprint.cloud`:
  - `OPC1` catalog `v7` (50 entries, 1,640 bytes, SHA-256 `1d03abf2aac398b30f93fb50cec16429e5c225ef77067cfdb5275f911f240219`) — active on existing field devices without OTA.
  - `OPD1` fleet driver pack `v1` (3 drivers, 11 rules, 1,087 bytes, SHA-256 `b7aeac86adef21b798a729eb64595ef6912d5e8ce192e3f39b0b28e64a8a05be`) — active for `0.5.19+` devices.
- Backend `OnePrintServer` (`eed7261`) deployed live on `47.237.208.39`:
  - `oneprint-cups-worker` upgraded to `oneprint-cups:fallback-v1` (11,806 PPD entries indexed at build time including 55 Canon `cnijfilter2` IVEC PPDs; all 26 static `driver-reference.json` pins unchanged; isolated smoke tests passed for `canong4010.ppd`, `Epson-L805`, and `/dynamic`).
  - `oneprint-control` upgraded to `oneprint-control:fallback-eed7261` (dynamic `cups_fallback_rule` table, `/api/v1/control/admin/cups-ppds`, `/api/v1/control/admin/cups-fallback`, dual-anchor OTA `K1+K2` with `409 ota_bridge_required` for `<= 0.5.18`, and `OPD1` composer/clear UI; 64/64 local Node tests and 38/38 container tests passed).
- Pending / unverified: physical board flash/OTA bridge (`0.5.19.espota` signed with `K1` on the original Windows CNG host for `<= 0.5.18` fleet upgrade) and physical paper output for dynamic Cloud CUPS fallback rules.

## OnePrint 0.5.17 stable OTA (2026-12-30)

- Published the ESP32-S3 N16R8 normal image from 5a914a7 with the 0.5.17 version bump. HP DeskJet 1200 series and DeskJet Ink Advantage 1200 series select the PCL3GUI driver when the USB identity and command set match. The legacy DeskJet 1200C retains its PCL5 route.
- Signed package `release-0.5.17/ota/OnePrint-0.5.17.espota`, 3047708 bytes, SHA-256 `f1059c2af678bc1987365c74d539fdb2a203326bdcfff82ce2172b9f62e3a432`. Both public stable manifests and the downloaded package were verified.
- Preflight passed 14 checks with two optional skips (browser E2E and full POSIX host suite). `tools/test_hp_1110_1136.py` passed all seven tests. Simulated cloud dispatch used the signed package to exercise the 0.5.16 to 0.5.17 transition. DeskJet 1200 physical print output remains unverified.

## OnePrint 0.5.16 stable OTA (2026-12-30)

- Published the ESP32-S3 N16R8 normal image from cc8f6be with the 0.5.16 version bump. This is the first stable package to include the Android and HyperOS IPP changes in 74aef06.
- Signed package `release-0.5.16/ota/OnePrint-0.5.16.espota`, 3047660 bytes, SHA-256 `c9ce91e4e881d7123d11bc4a96accc7e3595df6ae34ba813df70791ae70c6e5a`. Both public stable manifests returned 0.5.16. Verified the downloaded package with `tools/n16r8_harness.py`.
- Preflight finished with 14 passes and two optional skips (browser E2E and full POSIX host suite). QEMU verified the IPP alias, PWG Raster format negotiation, multiple media collections, strict and relaxed job validation, and completion of an Android-style PWG job. Simulated cloud dispatch used the actual signed package to exercise the 0.5.15 to 0.5.16 transition. Physical phone printing and device upgrade remain unverified.


## OnePrint 0.5.15 stable OTA (2026-12-29)

- Published the normal ESP32-S3 N16R8 image from d532357 plus the local version bump and unfiltered inline PDF image fix. The decoder uses row-aligned sample lengths so embedded EI and trailing CR pixels survive. No board flash, forced cloud dispatch or Git tag.
- Signed package `release-0.5.15/ota/OnePrint-0.5.15.espota`, 3046812 bytes, SHA-256 `09c8cc8536506f174815deeda3244dea722e6ad1d9a28d0c1cfe76da0d5ab845`. Both public stable manifests returned 0.5.15. The downloaded package passed `tools/n16r8_harness.py --build build --variant normal --package` and matched the final normal image byte-for-byte.
- `pwsh tools/preflight.ps1` passed 14 gates, with optional browser E2E and full POSIX host suite skipped. Rebuilt normal firmware with `tools/build-n16r8.ps1` after the PDF fix and verified its final hash at signing. QEMU covered boot, LED, resolution persistence, 7470D landscape IPP, state and scanning. Web unit tests passed 52/52.
- Native checks passed for 109 drivers, PDF filters (445 checks), HP USB IPP, RAW 9100/CAPT, 7470D output, scanner, buffers, logging and catalog. Simulated cloud dispatch used the real package with a disposable device. QEMU tested signed upgrades using emulated firmware. Early-reboot rollback first reached the valid old slot on serial but HTTP timed out. Two reruns passed, first with a 10 s wait and then with immediate polling.
- Physical upgrade, paper output, large colour jobs and scan acceptance still require a board and printer.

## COM7 acceptance after updating to ab1fee6

- Built OnePrint 0.5.12 with the local build fixes and PDF inline-image fix, after regenerating the PlatformIO configs. Normal image SHA-256 `f3f7f10c21e1aea5f002f211082f3bbcb61e21c1d1ad04efe929eff4f76f5640`. Backed up and verified the previous application, then wrote only the active app at 0x20000. Flash verification passed and the board rejoined its existing Wi-Fi. No signed package.
- HP DeskJet 2700 series was detected and idle. The workbench harness passed twice at 42–43 s and 64 s uptime. All six JS/CSS downloads matched the local build, with JS taking 95–184 ms. State and SSE checks passed. Cloud reported online, registration approved and remote printing enabled. Actual paper output, scanning and a remote print job remain unverified.
- Fresh QEMU startup, print self-test and HTTP state checks passed. The earlier full QEMU bridge run reproduced incomplete 300 dpi scan bodies on both the new and prior images. N16R8, USB/IP, JBIG1 and PDF tests passed. The full Linux host run stopped at 19 printer_fw_online failures, identical on unchanged ab1fee6. Windows preflight reported 6 passes, 4 failures and 4 skips with GCC and standalone IDF unavailable.

## COM7 workbench memory fix (local 0.5.12)

- Reflashed the same normal PlatformIO application (SHA-256 `da78afb309c850900d13e23727a732feaf59fa429775d5e8af8c0837c61939ea`) on COM7 at 0x20000 after adding the harness. Flash verification passed, OTA slot 0 was valid and Wi-Fi settings persisted. HP DeskJet 2700 series was idle. Both boot-log and workbench checks passed at 23 s and 63–64 s uptime (six script downloads in 69–105 ms, internal minimum 6,059 bytes). Cloud remained unreachable. No print or scan. Windows preflight 6 passed, 4 failed (GCC and standalone IDF unavailable), 4 skipped (web e2e, full host, signing, QEMU). Separate Docker N16R8 10/10, USB/IP and Windows QEMU boot/web smoke passed. COM11 untouched.
- Added a read-only `tools/hardware_smoke.py --workbench` check and loopback cases in the existing N16R8 suite. With HP DeskJet 2700 series attached, the final run passed three concurrent JS/CSS loads with SSE open. The 112,288-byte script took 106/157/94 ms. Internal free memory was 27,423 bytes after each round, with a 14,336-byte largest block and a 2,567-byte minimum since boot. No new flash, reboot, scan or print for this check. See [workbench checks](docs/harness-coverage.md#工作台加载与内存回归).
- Reproduced HTTP 200 followed by a stalled 112,288-byte script, then timeouts on state and events. The cached PlatformIO config used internal TLS allocations. Rebuilding from the old defaults alone still reproduced the failure and internal memory fell to 275 bytes.
- Enabled PSRAM-first Wi-Fi/lwIP allocations. This was the only effective config difference from the preceding hardware build. The N16R8 harness and hardware compile guard now reject stale network allocation settings. Back up and regenerate stale sdkconfig files before rebuilding. The QEMU-only main stack is 8 KiB for the synchronous test print.
- Verified the active application at 0x20000 after writing, with NVS preserved. HP DeskJet 2700 series was connected. Five sequential and three concurrent page loads passed, including asset comparisons with web/dist, state and SSE. The browser showed the printer ready and scanner detected. Minimum internal memory reached 2,567 bytes during concurrency. The cloud status still reported unreachable. No physical printing or scanning.
- QEMU 300/600 dpi CRCs ff7b1f0b/b10887b8 and web smoke passed. Windows preflight reported 6 passes, 4 failures and 4 skips (local GCC and standalone IDF unavailable). Docker passed all eight N16R8 tests, USB/IP tests and AirPrint self-test. Full host run stopped at the same 18 printer_fw_host failures as baseline. No OTA package or public release was produced.

## Dell B1163 compatibility test build (0.5.12, based on a9d56e0)

### Subsequent local COM7 verification

- User authorized a configuration-preserving update. Used the local normal PlatformIO build of the Dell PJL change with stock PDF settings, not the Redmi trial. Verified the board layout, OTA selection, image integrity and reference preamble. Wrote only the active app at 0x20000 and verified the flash hash. No OTA package.
- 0.5.12 booted and rejoined Wi-Fi. GET / returned 200 and /api/state reported the attached HP DeskJet 2700 printer and scanner idle. No paper or scan test. Dell hardware and Android acceptance remain pending.
- Windows preflight reported 6 passes, 4 failures and 4 skips. Local GCC and the standalone IDF environment were unavailable. The separate Linux host and QEMU results below still apply.

### Factory image and offline testing

- Restored the B1163-dellPJL preamble, origin, page geometry and complete band sequence in the shared Dell profile. See [Dell checks](docs/dell-b1163.md).
- Linux GCC with ASan/UBSan in a local Node 24 container, `python3 tools/test_dell_b1163.py -v` passed 5 tests including grayscale and RGB IPP/PWG loopback. PDF and octet-stream loopback, print diagnostics and async PDF tests passed. Samsung, generic SPL2 and HP 1136 baseline fixtures match byte for byte. Xerox matches Samsung.
- `GUTENPRINT=1 AIRPRINT=1 bash tools/run_tests.sh` stopped at printer_fw_host, 18 failures in 2,387 checks. Rebuilt the same target from unmodified a9d56e0 and reproduced the same 18 failures. Later suite stages remain unchecked.
- PlatformIO esp32s3 and qemu built successfully (QEMU retried separately with -j 4). Windows qemu-smoke.ps1 -SkipBuild -CheckWeb on the staged QEMU binaries reached IPP ready and passed the web check. Host and QEMU 300/600 dpi self-test CRCs matched. Full qemu_selftest.sh was not run.
- Clean default-config ESP32-S3 factory test image, 16 MiB at address 0, SHA-256 `edff43b8918571362512cf6ed635ed75c7454df4d7d0871488c27e9c5dec7c95`. Partition table and 357 PJL bytes match the supplied 0.4.9 image. No signed OTA, release, device flash or physical Android/Dell acceptance.

Isolated worktree for the USB/IP printer work, created 2026-12-10 because two
sessions were building/flashing the same checkout and board.

- Worktree: `C:\Users\GYKJ\Desktop\esp32\oneprint-usbip-opt`
- Branch: `usbip-opt`
- Base: `8aa6586` (main)
- Commits:
  - `60b3c9f` snapshot of the shared working tree at 2026-12-10 12:35
  - `3d20990` PJL EOJ job boundary + device lock
  - `72b5f20` worktree / verification notes
  - `4341d6b` expose the printer-class interface when it is not interface 0
  - `1296eba` local ESPSIGN1 verifier + 0.3.116 OTA test
  - `674b42b` host proxy regression (Canon interface 1, 1284 prefix, 261 KB OUT)
  - `e28cf56` docs: host proxy regression
  - `065c802` canonical 0.3.130 package; Canon acceptance deferred
  - `12dcc0f` string 0 descriptor; any-endpoint UNLINK and ACL revoke tests
  - `1d99799` proxy IMPORT handshake test (no claim, gate returned)
  - `7d4968c` multi-page PJL EOJ and proxy_write backpressure simulations
  - `5f144da` PS %%EOF, warning-free host build, OTA release wrapper
  - `0d663eb` build: one-shot `-Version` override
  - `5530a2c` PS %%EOF gated on %!PS; Windows host test runner; docs 0.3.132
  - `dbd85d4` installer `-Clean -WhatIf`; control/status/abort host tests
  - `e47ed9e` cached local port status; 0.3.133
  - `bac287f` reverse bulk IN; 0.3.134
  - `12b1f59` Windows GUI EXE (later merged into the tray; GUI removed)
  - `74e3b2a` OnePrint tray client (auto-attach/queue/reconnect)
  - `f8b5d5b` single OnePrint tray app (GUI merged/removed)
- Canon package: `OnePrint-0.3.143-usbip.espota` in the main worktree
  (signed and locally verified); Canon acceptance pending.
- Patches:
  - `usbip-all.patch`: delta from the shared snapshot `60b3c9f`; it applies to
    the **dirty** main worktree (the baseline USB/IP changes are uncommitted
    there), not to a clean `main`.
  - `usbip-main.patch`: self-contained from `8aa6586`; verified in a clean
    worktree (`git apply --check` + apply + both host tests passed).
- Merge branch: `merge/usbip` at `28b81a0` (parent `8aa6586`; 19 files, the
  same tree as `usbip-main.patch`).

## Merged to main (2026-12-10)

- `main` fast-forwarded to `28b81a0` (`merge/usbip`), then `262c328`
  (job-gate/printer-fw dependencies + 0.3.135) and `62981d7` (USB/9100
  coexistence, ACL LAN, loopback; 0.3.143).
- Verified on main: both host tests pass, firmware `0.3.135-usbip` builds,
  signed `OnePrint-0.3.135-usbip.espota`, tray builds and `--selftest`/
  `--clean-whatif` pass.
- Parallel work is preserved on `wip/parallel-session` (`796bd47`); main does
  not include its extra cloud/CUPS changes.
- `_deploy-*` and `windows/dist/` remain untracked. Brother acceptance passed
  on 0.3.152; Canon and tray auto-attach still pending.

## Brother acceptance (2026-12-10)

- 0.3.143 `ota_0 valid`; Brother MFC-7470D connected/idle, scanner true; ACL
  enabled with 192.168.3.125 print+scan.
- `usbip attach` OK; USBPRINT `USBPRINT\BROTHERMFC-7470D\...USB002`;
  `USBIP Fixed`/`USBIP Diag` queues on USB002; Windows test page printed.
- Serial: `proxy OUT ep=1 len=261273 ok=1`, `proxy OUT ep=1 len=45 ok=1`;
  direct local 9100 raw test printed (`raw9100: job sent to USB`).
- Fixes found during acceptance (all committed on main `62981d7`):
  - USB/IP mode skipped `usb_printer_start`/`raw9100_start`; the proxy needs
    both (0.3.138).
  - USB/IP requires an enabled ACL with print+scan; LAN ACL writes are now
    allowed with Host/CSRF (0.3.142), rule 192.168.3.125.
  - Local 9100 ACL blocked the loopback proxy; loopback is exempt (0.3.143).
- Canon MG2580S pending (user will swap the USB cable); then tag
  `v0.3.152-usbip` (0.3.135 failed acceptance). No tag yet.

## 0.3.152 phone/web/USB/IP acceptance (2026-12-10)

- 0.3.152-harness `ota_0 valid`; Brother MFC-7470D connected/idle; boot heap
  `internal free 74251, largest 32768, min 42208, psram 900172`.
- `usbip attach` OK; while attached, `/scan/stream.jpg` returned 280,371 bytes
  with JPEG SOI/EOI (`scan: streamed scan`).
- `/events` SSE HTTP 200 `text/event-stream`; web scan OK; **Android print OK**;
  **iPhone AirPrint OK** (user-confirmed 2026-12-10).
- Resource fixes: USB OUT DMA `2 x 16 KB -> 2 x 4 KB`; `SPIRAM_MALLOC_ALWAYSINTERNAL=2048`;
  HTTP connection pthread stacks in PSRAM (`esp_pthread_set_cfg` in the airprint
  listen thread); scan worker 20 KB; events hub 12 KB; JPEG strip buffers PSRAM.
- Harness: `tools/preflight.ps1` (main `859cb74`) checks the embedded budgets,
  host USB/IP tests, normal + USB/IP builds, tray, OTA sign/verify, and QEMU
  when available. Static `_Static_assert` guards are in the sources.
- Residual risk: the first boot after flashing 0.3.152 produced one core
  dump/reboot (~4 s); the second boot was stable. Keep it under review.
- Canon MG2580S still pending; tag not created. Proposed tag
  `v0.3.152-usbip` (not `v0.3.135-usbip`; 0.3.135 failed).

## What changed

1. **PJL/PS end-of-job detection** (`src/usbip_wire.c/.h`):
   `usbip_eoj_feed()` streaming detector for `@PJL EOJ` (case-insensitive) and
   PostScript `%%EOF` (case-sensitive), split-chunk safe. `%%EOF` is honored
   only after a `%!PS` magic so a PCL/binary chance match cannot close a job.
   Host tests cover a false `@PJL JOB`, cross-chunk match, lowercase, reset, a
   multi-page stream with form feeds, a `%%EOF`-looking binary stream and the
   PS trailer with/without the magic.
2. **Job close** (`src/usbip_server.c`): the proxy closes the local 9100 job
   250 ms after the last byte once either marker was seen, with a 5 s idle
   fallback for streams without a marker (raw PCL). The old behavior was a blind
   1.5 s idle close, which could split a slow multi-page job and always held
   the local job for 1.5 s.
3. **Printer interface selection** (`src/usbip_wire.c/.h`,
   `src/usbip_server.c`): `usbip_config_printer_only()` takes the actual
   printer-class interface (preferring protocol 2), copies its endpoints and
   renumbers it to interface 0 with `bNumInterfaces=1`. The proxy previously
   copied interface 0 unconditionally, so a Canon whose scanner is interface 0
   would not expose a USBPRINT interface. Host tests cover a Canon-like
   interface 1 layout, a Brother-like interface 0 layout, a missing interface
   and a short output buffer.
4. **Device lock** (`tools/device-lock.ps1`): cross-worktree lock at
   `<Desktop>\esp32\.device-lock`; `run` holds the lock while a command runs and
   refuses when another esptool/serial/COM6 process is active.
5. **Host proxy regression** (`host/usbip_session_host.c`,
   `host/usbip_test_hal.h`): the session test compiles again and its `main` now
   exercises the proxy path with a Canon interface-1 config, USBPRINT's 4-byte
   GET_DEVICE_ID probe and one 261 KB bulk OUT URB. The old export-design
   assertions were removed because the proxy no longer claims or hands off the
   device.
6. **String 0 and proxy edge tests** (`src/usbip_server.c`,
   `host/usbip_session_host.c`, `host/usbip_wire_host.c`): GET_DESCRIPTOR string
   0 returns the en-US LANGID table (4 bytes); the host proxy test also covers
   an UNLINK for a non-zero endpoint, a revoked ACL peer failing the next OUT
   before data, the IMPORT handshake (8+312 reply, busid, no physical claim,
   gate returns FREE after cancellation), a multi-page PJL stream (three
   form-feed pages + one EOJ, fed in odd chunks), and `proxy_write` backpressure
   (a full buffer never reports success; the 30 s budget or cancellation bounds
   the wait).
7. **PS EOF and clean host build**: `usbip_eoj_feed` also detects PostScript
   `%%EOF`; the proxy logs `PS EOF` vs `PJL EOJ`. The host session test now
   builds with zero warnings; the production export helpers that proxy mode
   does not exercise are suppressed per target in `host/Makefile`.
8. **OTA release wrapper** (`tools/ota-release.ps1`): signs, runs the local
   verifier and only uploads with `-Upload`; `sign_ota.ps1` self-checks the
   76-byte `ESPSIGN1` header before writing the package.
9. Version in this worktree: `0.3.143-usbip` on `main` (local USB/9100
   coexistence, ACL LAN, loopback exemption, cached status/reverse IN; the
   focused patch excludes `CMakeLists.txt`, so bump the version when applying
   it to main).
10. **Build version override** (`tools/build-n16r8.ps1 -Version`): rewrites
    `PROJECT_VER` for one build and restores the exact `CMakeLists.txt` bytes
    (including the UTF-8 BOM) in `finally`, avoiding manual version edits
    across sessions. Verified with `0.3.132-versiontest`; CMake returned to its
    committed value and the final 0.3.132 bin/package match.
11. **Windows host test runner** (`tools/run-usbip-tests.ps1`): builds and runs
    both USB/IP host tests with gcc, no hardware; it produced the final
    warning-free 0.3.132 host check.
12. **Installer clean + control coverage**: `install-oneprint-usbip.ps1 -Clean
    [-WhatIf]` lists/removes queues named `USBIP *` on USBPRINT ports (dry-run
    listed `USBIP Diag`/`USBIP Fixed`); the host test adds
    SET_CONFIGURATION/SOFT_RESET/GET_PORT_STATUS and an aborted OUT returning
    EIO without streaming the tail.
13. **Cached port status** (`src/usb_printer.c/.h`, `src/usbip_server.c`): the
    local driver stores the last successful GET_PORT_STATUS; the proxy serves
    that byte for the virtual printer (default `0x18`), avoiding a competing
    control transfer on the physical device. Host test covers the default and a
    cached `0x20` (paper-empty) byte.
14. **Reverse bulk IN** (`src/usb_printer.c/.h`, `src/usbip_server.c`): the
    local driver copies completed printer-class reverse data into a bounded
    4 KB ring; the virtual bulk IN returns up to the client's buffer (an empty
    queue returns 0) and the local driver still gets its own copy. Host test
    covers two bytes and the empty reply. Needs real vendor-driver validation.
15. **OnePrint (single tray app)** (`windows/OnePrintTray.cs`,
    `windows/build-tray.ps1`): the only Windows app. On start it attaches and
    sets up the queue; tray status, 10 s reconnect, detach + pause, test page,
    clean preview/clean, settings (IP/autostart), log window and elevated
    restart. The former separate GUI panel was merged into this menu and
    removed. Headless modes: `--no-attach`, `--selftest`, `--status`,
    `--clean-whatif`. Built with csc; selftest, clean-whatif and no-attach
    smoke tests passed. Still uses usbip-win2.

## Verified on hardware

- Flashed app-only to `ota_0` under the device lock; `/update/status`:
  `0.3.115-usbip-if`, `ota_0`, `valid`.
- Brother MFC-7470D (printer interface 0) regression after the interface
  change: Windows test page to `USBIP Diag` (USB002), serial log:
  ```
  proxy connected to local 9100
  proxy OUT ep=1 len=261437 ok=1
  proxy OUT ep=1 len=45 ok=1
  proxy job end: PJL EOJ
  raw9100: job sent to USB
  ```
  `proxyBytes=261482`, `proxyUrbs=2`, session stayed attached.
- Local 9100/631/80 and the scanner came back after detach; USB/IP re-enabled
  and left ready without a client.
- Canon real-hardware acceptance is still pending: the host test proves the
  descriptor rewrite, but a Canon printer swap is needed to see usbprint bind
  interface 1 on real hardware.
- Signed OTA chain: `0.3.113` (`ota_0`) → `0.3.116-ota-test`, HTTP 202,
  confirmed `ota_1 valid`. The earlier 0.3.110 403 was a version race: the
  parallel session flashed 0.3.112 while the 0.3.110 package was uploading, so
  the target was no longer newer. The 0.3.116 package's header, image digest,
  version field and P-256 signature were verified locally before upload.
- Host tests: `tools/run-usbip-tests.ps1` builds and runs
  `host/usbip_session_host` (proxy: Canon interface 1, GET_DEVICE_ID prefix,
  string 0, control/cached status, reverse IN, any-endpoint UNLINK, ACL
  revoke, abort EIO, IMPORT, backpressure, 261 KB OUT) and
  `host/usbip_wire_host` (multi-page PJL EOJ, PS `%!PS` gate) with gcc, zero
  warnings; the session test replaces the stale export-design `main`. This
  round was simulated only: no flash, OTA or board access.

## Signed OTA verification

- `tools/verify_ota.py <package.espota> <ota_public_key.inc>` (IDF Python with
  `cryptography`) checks magic, stated image size, image SHA-256, the header/
  image version fields and the P-256 signature. ESPSIGN1 stores the raw r||s
  signature; the tool converts it to DER for `cryptography`.
- `tools/sign_ota.ps1` writes the `ESPSIGN1` package and self-checks the
  76-byte header; `tools/signed_ota.py` uploads once and waits for the health
  confirmation.
- `tools/ota-release.ps1 -Image ... -Out ... [-Python ...] [-Upload]` signs,
  runs the local verifier and only then optionally uploads; the default is
  sign+verify only.
- Local verify then device accept is the reliable two-step check; a device-only
  403 can also mean the device is no longer on a lower version.

## Canon MG2580S (pending)

- Brother acceptance passed on 0.3.152; the USB cable is currently on the
  Brother. Swap it to the Canon MG2580S, power on, then attach/test on 0.3.152.
- Expected: `/api/state` shows `Canon MG2500 series` connected and scanner
  true; Windows creates the Canon USBPRINT node and queue; the test page
  prints; Android/iPhone and the web scan work. The interface-1 selection is
  host-tested and included in 0.3.152.

## Remaining (hardware/Windows only)

These cannot be fixed by a pure host simulation, so they were left unchanged:
- Canon MG2580S real-hardware acceptance: pending (Brother + Android + iPhone
  passed on 0.3.152).
- Reverse bulk IN and cached `GET_PORT_STATUS` are implemented/host-tested;
  the Brother test page printed, but reverse status behavior with Canon is
  still to check.
- `s_gate = EXPORTED` proxy semantics: it serializes one USB/IP client; a
  change needs real attach/list/local-job testing, not just host simulation.
- Installer PnP-node cleanup: `-Clean` removes `USBIP *` queues (the `-WhatIf`
  dry run was tested), but removing stale USBPRINT PnP nodes needs admin/device
  and is not implemented.
- Device ownership/version discipline: process, not firmware. The parallel
  session flashed 0.3.105/0.3.123 over the 0.3.130 build during acceptance.

## Merge to main

`usbip-main.patch` is self-contained from `8aa6586`. The old `usbip-all.patch`
depends on the uncommitted baseline in the dirty main worktree, so it is not a
clean-main patch.

Verified on a clean `8aa6586` worktree:
- `git apply --check` and apply: OK;
- `tools/run-usbip-tests.ps1`: both host tests passed.

The same tree is on `merge/usbip` (`28b81a0`, parent `8aa6586`). The main
worktree currently has dirty files from the parallel session; commit or stash
them first, then:

```powershell
cd C:\Users\GYKJ\Desktop\esp32\oneprint-main-integration
git status                 # commit/stash the parallel session's work
git switch main
git merge --ff-only merge/usbip   # or: git merge merge/usbip
# bump CMakeLists.txt PROJECT_VER / rebuild
```

Do not merge the `usbip-opt` branch wholesale: it contains the shared
`60b3c9f` snapshot. The patch touches the USB/IP source, host tests and
Makefile, Windows README/tray source, device lock, OTA tools, build script and
Windows host test runner; it does not include the unrelated cloud/CA snapshot.

## Device lock

```powershell
.\tools\device-lock.ps1 status
.\tools\device-lock.ps1 run -Purpose "flash 0.3.116-ota-test" -Command {
    & esptool --port COM6 --baud 460800 write-flash 0x20000 build-usbip\usb_host_probe.bin
}
```

A lock whose owner process is gone, or older than 120 minutes, is treated as
stale. The lock is a convention; the other session must also use it to be
effective.

## OnePrint 0.4.49 publication (2026-12-16)

- Version `0.4.49`, N16R8 normal build; app `0x2266c0` bytes. Changes:
  24-model QPDL v3 association and SPLC/SPL-C color devices no longer
  select the monochrome `generic-spl2` driver.
- Verification: host matcher selftest `OK (0 failures)`, QEMU boot smoke
  `QEMU_SELFTEST ipp ready`, OTA signature/digest verified locally.
- Signed package
  `release-0.4.49/ota/OnePrint-0.4.49.espota` (2,254,668 bytes), SHA-256
  `1bc54f52fe2483905dece23c00ee7ab103eb934be28103019d01e932803ea2e1`,
  published to `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`.
  The public HTTPS download matches size and SHA-256. See
  `docs/release-0.4.49.md`.
- No device was flashed. Physical printing for the new associations, the
  HP Color Laser MFP 178/179 IPP-over-USB path, and per-model margins remain
  unverified.

## OnePrint 0.4.53 publication (2026-12-17)

- Version `0.4.53`, N16R8 normal build; app `0x22ad70` bytes (2,272,624),
  46% app slot free. Stable 0.4.50 was superseded; `0.4.51-rc3` and
  `0.4.52-rc2` candidate artifacts already existed, so 0.4.53 keeps ordering
  unambiguous.
- Changes: 101-model Owl-Maintain brlaser table and `brother-brlaser`;
  Gutenprint model-2/3/6 legacy PCL fallbacks; experimental HL-720/730
  `brother-hl7x0`; Gutenprint 5.3.6 color PCL models plus HL-5340D; PackBits
  compression-buffer fix.
- Verification: `host/bjl_host selftest` OK (0 failures), Gutenprint 5.3.6
  48/48 and Owl brlaser 101/101 host matches, `host/brother_host` reference
  hashes intact, synthetic HL7x0/color streams decoded, N16R8 build version
  `0.4.53`, QEMU boot smoke `QEMU_SELFTEST ipp ready`.
- Signed package `release-0.4.53/ota/OnePrint-0.4.53.espota` (2,272,764
  bytes), SHA-256 `b0905f0cfbdbdfbc61dbf633c7920863dfe7797a0cb01c4a58cfbaca49a4d19f`,
  published to `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`
  through the production publisher. Previous index backed up as
  `stable.json.bak-20261217-011410`. Fresh public HTTPS download matches the
  published size and SHA-256. See `docs/release-0.4.53.md`.
- No device was flashed, rebooted or pushed to. Physical printing for the new
  model associations, legacy PCL, HL-720/730 and color profiles remains
  unverified. No git tag was created and the branch was not pushed.

## OnePrint 0.4.54 publication (2026-12-17)

- Follow-up from the 0.4.53 cloud-log review. The `op-ae649b…` HP DeskJet
  1110 series reported driver `hp-deskjet1110` on custom 0.4.48, but that id
  was absent from `main` and the published 0.4.53 image. Added
  `components/printers/hp_deskjet1110.c`, a print-only 600 dpi RGB
  PCL3GUI2/Mode10 profile derived from HPLIP 3.26.4 (`PyramidRefresh15`,
  `03f0:df11`). It accepts the six HPLIP DeskJet 1110-family names and recalls
  the missing `hp-deskjet1110` id. The HPLIP ErnieFilter quality filter is not
  ported; draft/photo/duplex/borderless modes are not offered.
- The observed `03f0:079e` HP Laser MFP 1136-1139 1188 now selects new
  `hp-laser-mfp-1136-1188` (SpliX special-bandwidth QPDL v3: 1200 dpi,
  12.5 pt margins, A4 1216-byte / Letter 1248-byte bands) instead of
  `generic-spl2`. The rest of the newer SpliX special-margin group is still
  deliberately unmatched. Updated `docs/qpdl-v3-family.md` and added
  `docs/hp-deskjet1110-pcl3gui2.md`.
- The logged unknown `8866:0100` is the Jiabo GP-L80180I ESC/POS 80 mm
  receipt printer. Commit `2dd1c32` (in 0.4.53) already binds that pair to
  `thermal-escpos-80`; the old 0.4.42 report predates the binding. The
  logged EPSON LQ-630K, Brother MFC-7380 and HP 1020/178 fixes likewise
  belong to releases already before 0.4.54; no new code was needed for them.
  HP Color Laser MFP 178/179 still depends on its IPP-over-USB 7/1/4 path.
- Verification: `host/bjl_host selftest` OK (0 failures); new
  `tools/test_hp_1110_1136.py` 4/4; `tools/test_dell_b1163.py` 3/3; web 52/52.
  HP1136 synthetic fixture decodes to 1200 dpi QPDL v3, 9728-pixel bands and
  the expected 44,800 black dots in two bands per page. HP1110 test page has
  the PCL3GUI2 header and 6602 `Esc*b<n>W` rows. A temporary oracle compiled
  HPLIP 3.26.4's original Mode10/Compressor/Processor sources and matched our
  Mode 10 output byte-for-byte over 18 varied synthetic rows (0 mismatches).
  N16R8 build version `0.4.54`,
  app `0x22c0b0` bytes (2,277,552), 46% app slot free. QEMU boot smoke
  `QEMU_SELFTEST ipp ready`. No sanitizer run (toolchain lacks runtime).
- Signed OTA package `release-0.4.54/ota/OnePrint-0.4.54.espota`
  (2,277,692 bytes), SHA-256
  `f4e1bbcc62f8608a2f81d327702c190d26b1eb5b8cf77814d2979bb2e7017eb1`,
  published through the production publisher to
  `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`. Previous
  stable 0.4.53 was backed up as `stable.json.bak-20261217-024242`; a fresh
  public HTTPS download matches the published size and SHA-256. See
  `docs/release-0.4.54.md`.
- No device was flashed or rebooted, no git tag was created, and the branch
  was not pushed. Physical printing for both new HP profiles remains
  unverified.

## OnePrint 0.4.55 publication: Canon CAPT LBP2900 follow-up (2026-12-19)

- Follow-up from the 0.4.54 LBP2900 failure: matched `canon-capt` but
  `print=aborted`; diagnostics were 32 repeated control-endpoint STALL
  events (`transfer a=0 b=4`), about every 2 seconds. Those match the
  optional Printer Class `GET_PORT_STATUS` polls.
- `src/usb_printer.c`: cache unsupported after failed optional
  `GET_PORT_STATUS` / `SOFT_RESET` until the next attach; label control
  failures with static request names (`ctrl_port_status`, etc.) and request
  code in `a`; keep `port_status_valid` / USB/IP cache semantics unchanged.
- `src/usb_diag.c` + `components/printers/capt_diag.h` +
  `canon_capt.c`: record CAPT attachment failures through the existing
  `transfer` diagnostic kind using static labels (`capt_read`,
  `capt_timeout`, `capt_opcode`, `capt_len`, `capt_wait_buffer`,
  `capt_wait_ready`, `capt_wait_out`, `capt_wait_complete`, `capt_no_paper`,
  etc.); `a` is opcode/state, `b` is error/small detail. No server schema
  change. Add the reference captdriver one-second wait after CAPT_IDENT on
  ESP firmware only; host fixtures keep the old zero-delay timing.
- Verification: `host/capt_host` 1,940 checks / 0 failures; CAPT simulator
  tests 2/2 with unchanged byte baselines; `host/bjl_host selftest` OK
  (0 failures). N16R8 builds version `0.4.55`, app `0x22c440` bytes
  (2,278,464, final direct-send diagnostic refinement), 46% slot free;
  QEMU boot smoke `QEMU_SELFTEST ipp ready`.
  No sanitizer runtime on this toolchain and no physical LBP2900 job.
- Signed OTA package `release-0.4.55/ota/OnePrint-0.4.55.espota`
  (2,278,604 bytes), SHA-256
  `09542242a3224cf87a1c46fe49fd0a37a6d6f997c557ff5241ad927839b91ef6`,
  published through the production publisher to
  `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`. Previous
  stable 0.4.54 was backed up as `stable.json.bak-20261219-000615`; a fresh
  public HTTPS download matches the published size and SHA-256. See
  `docs/release-0.4.55.md`.
- Not yet done: further captdriver pacing changes and a fresh real-device
  capture. No device was flashed or rebooted; no git tag and no push.

## Cloud console compact device list (2026-12-20)

- `server/oneprint-control/app.js`, `index.html`, `style.css` (commit
  `20c38e1`): the overview now renders each known device as a compact
  clickable row with status dot, model, driver, print state, short device ID,
  firmware version and last-report time. Search and filters are available
  for all / with-printer / needs-attention / online / no-printer-info.
- All previous detail content (printer identity, firmware, driver
  adaptation, diagnostics, raw JSON, request-diagnostics / revoke / delete
  actions) moved into a modal `<dialog>` opened by clicking the row. No
  server API or state format changed. All 42 production devices (including
  the many empty-report devices) remain discoverable as compact rows.
- Verification: `node --check server/oneprint-control/app.js`;
  `node --test server/oneprint-control/*.test.js` 36 passed / 2 skipped;
  headless Edge against a mock `/api/v1/control/admin/devices` response:
  3 rows rendered, clicking row 1 opened the dialog with full detail.
- Production deployment: built `oneprint-control:0.4.55-ui-list` as an
  image-only overlay on `oneprint-control:0.4.53-stage` (same server.js,
  admin-auth, driver-check, cups-job, diagnose hashes); replaced only the
  control container with container `1740c38fa63e`; state backup in
  `/opt/op-deploy-ui-20261220/backup`; old container retained stopped as
  `oneprint-control-ui-rollback-20261220`. Public `/control/` returns 200
  and its hashed `app.js` contains the compact-list code; unauthenticated
  `/api/v1/control/admin/devices` still returns 401. No credentials were
  used, no device was flashed, and no git push/tag was made.

### Add-device dialog (2026-12-20)

- Follow-up `4be3df8`: removed the standalone `设备管理` sidebar view/tab.
  The existing enrollment form now lives in a modal `#device-add-dialog`,
  opened by the `添加设备` button in the overview device toolbar. Successful
  enrollment closes the dialog and refreshes the list. Legacy
  `/control/devices` URLs fall back to the overview.
- Verification: `node --check` and control tests (36 pass / 2 skip) pass;
  headless Edge mock confirmed `data-view="devices"` is absent, the
  `添加设备` button exists and opens the dialog with the `#enroll` form.
- Redeployed the UI-only overlay as `oneprint-control:0.4.55-ui-add-device`,
  container `5de3fe6ffaa9`; previous `oneprint-control:0.4.55-ui-list`
  container retained stopped as `oneprint-control-ui-list-rollback-20261220`;
  state backup `/opt/op-deploy-ui-20261220b/backup`. Public `/control/` has
  the add-device button/dialog and no `data-view="devices"` tab; public
  hashed app contains `deviceAddDialog`; unauthenticated admin API still 401.

### Device-list pagination and pending-registration removal (2026-12-20)

- Follow-up `91b7388`: overview list now uses 20 devices per page with
  previous/next controls and a `第 N / M 页` indicator. Search or filter
  changes reset to page 1; the visible count reports the slice and total
  matching devices. The obsolete pending-registration heading, `#pending`
  container, approve buttons and related JS were removed; registration is
  automatic. The add-device dialog text now says automatic registration.
- Verification: `node --check`; control tests 36 pass / 2 skip; headless
  Edge mock with 45 devices showed 20 rows on page 1, 20 on page 2,
  `第 1 / 3 页` and filter reset to a single 10-row page; no pending DOM/text
  remained. 
- Deployed image `oneprint-control:0.4.55-ui-pagination`, container
  `7f212ddea191`; prior container retained as
  `oneprint-control-ui-add-rollback-20261220`; state backup under
  `/opt/op-deploy-ui-20261220c/backup`. Public `/control/` returns 200 and
  exposes the pagination markup plus the new hashed app (`DEVICE_PAGE_SIZE`);
  no `待确认登记` text remains; unauthenticated admin API is still 401.

### Clear login success status (2026-12-20)

- Follow-up `c8299c7`: a normal admin login now calls `useSession` with an
  empty status message, so the transient `已登录。` text is no longer shown
  after signing in. The forced initial-password notice is unchanged.
- Deployed `oneprint-control:0.4.55-ui-nomsg` as container `a7c5ad3dcf3d`;
  previous pagination UI container retained stopped as
  `oneprint-control-ui-pagination-rollback-20261220`. Public hashed app
  returns 200 and no longer contains the `已登录。` string.

### All list pages paginated and action/list split (2026-12-20)

- Follow-up `efca89f`: added a shared 20-row pager for the CUPS job list,
  CUPS candidates, task records, audit records, catalog rules, cloud
  printer table, published firmware list, and HP printer firmware list.
  Each list shows `上一页 / 第 N / M 页 · 共 X 条 / 下一页` only when needed.
  The overview device pager remains separate and unchanged.
- Wrapped forms and refresh controls in `.action-panel`; lists are in
  `.list-panel` sections below. On the drivers page, add-rule and
  advanced compose/publish forms are grouped in the action panel above
  the rules and printer lists; advanced compose/publish is collapsed in a
  `<details>` until opened. CUPS was split into `#cups-jobs` and
  `#cups-candidates` with their own pagers; `useSession` clears and resets
  the new containers.
- Verification: `node --check`; control tests 36 pass / 2 skip; headless
  Edge mocks with 25 entries per list showed 20 rows on page 1 and all
  pagers reporting `第 1 / 2 页 · 共 25 条`; clicking next on tasks showed
  5 rows on page 2. Rules, printers, firmware, HP firmware, CUPS jobs,
  CUPS candidates, audit and tasks all rendered through the new pager.
- Deployed image `oneprint-control:0.4.55-ui-paged-all`, container
  `974b7ca0e1b1`; previous container retained stopped as
  `oneprint-control-ui-nomsg-rollback-20261220`; state backup under
  `/opt/op-deploy-ui-20261220e/backup`. Public `/control/` has every new
  pagination marker and `action-panel`/`list-panel`; public hashed app
  contains `pagedList` and `LIST_PAGE_SIZE`; unauthenticated admin API
  remains 401.

## HP LaserJet 1020-family migration (2026-12-21, 0.4.56 candidate)

- Referenced the PrintBridge `driver_for()` table and its identity tests,
  without copying its code. Added USB PID fallbacks for HP LaserJet
  1022n (`03f0:2d17`) and 1022nw (`03f0:3017`) to the existing
  `hp-zjstream` branch. They use the same 1022 encoder and need no
  runtime firmware; the base 1022/1018/1020 PID paths were already present.
- Host verification (sanitizer runtime unavailable on this WinLibs
  toolchain): rebuilt `host/bjl_host.exe` without ASan/UBSan and ran
  `selftest` -> `OK (0 failures)`; `match 03f0 <pid> "MFG:HP;"` now returns
  `hp-zjstream` for 2b17, 4117, 2c17, 2d17 and 3017.
- N16R8 candidate built as version `0.4.56`, final after the 300 dpi
  compatibility path and review fixes: app 2,279,712 bytes (`0x22c920`),
  SHA-256
  `4ce2a1ccfa8fc991c25bdade05ae3cb16ee831d749aba5dc9cc4c5a0c4f8a12f`.
  Published as stable `0.4.56` on 2026-12-22 (see publication section
  below); no device was flashed. Final QEMU boot smoke passed
  (`QEMU_SELFTEST ipp ready`).
- Cross-checked every model in PrintBridge's `compatibility/printers.json`:
  HP LaserJet 1020 Plus, 1020, 1018, 1022, 1022n and 1022nw all select
  `hp-zjstream` in OnePrint with their real model strings (added host cases
  for 1020 Plus, 1022n and 1022nw). 1018/1020 already have pinned startup
  profiles; 1022-family has none by design. Details are in
  `docs/printbridge-hp1020-family-coverage.md`. Only PrintBridge's older
  1020 Plus baseline is labelled tested; the other models are not newly
  physically validated here.
- Rewrote the tested macOS/iOS input mode in our own HP1020 family driver:
  `hp-zjstream` now advertises `{300, 600}` (ascending, default 600) dpi.
  A 300 dpi page is expanded into the same 600 dpi 4992 x 7016 raster
  before the existing Floyd-Steinberg dither/JBIG encoder. A review caught
  and fixed the initially reversed resolution order (which changed the IPP
  default to 300) and the missing final A4 column in horizontal scaling.
  The 600 dpi path stayed byte-identical to the pre-change fixture
  (`0bf76ef5…`). Host selftest passes with header, URF `RS300-600`, and
  300dpi fixture CRC `0x5401f27e` assertions, plus 600dpi CRC
  `0x130f172a`; independent `jbgtopbm` decoded the fixed 300 dpi fixture to
  4992 x 7016 with 877,981 black bits.
- Independent review and recheck found no OOB/crash issue after those
  fixes. Preflight (`-SkipTray -SkipSign -SkipWeb -SkipQemu`) passed static
  budgets, host USB/IP tests and both normal/USB/IP firmware builds
  (4 passed, 0 failed, 7 intentional skips). QEMU boot smoke passed. Still
  no physical HP1020/1018/1022 print or cold-boot test; no device was flashed
  or pushed.

## OnePrint 0.4.56 publication: HP1020-family migration (2026-12-22)

- Published signed `release-0.4.56/ota/OnePrint-0.4.56.espota`
  (2,279,852 bytes, SHA-256
  `11c107b8e578ec5cd2cc83d9680c9ad49751afdfbbb3a3f156b1b87dcc83a551`)
  through the production publisher to
  `https://oneprint.cloud/api/v1/ota/esp32s3-n16r8/stable.json`.
  Previous stable `0.4.55` backed up as
  `stable.json.bak-20261222-002847`; a fresh public HTTPS download matched
  the published size and SHA-256. See `docs/release-0.4.56.md`.
- Release artifacts: full image 16,777,216 bytes SHA-256
  `9c595442d3bf343e1c8364472a98adc3b8b921fc96859a3af1bc46f08a8f0f3a`;
  app 2,279,712 bytes (`0x22c920`) SHA-256
  `4ce2a1ccfa8fc991c25bdade05ae3cb16ee831d749aba5dc9cc4c5a0c4f8a12f`.
  No device was flashed or rebooted; no git tag and no push.

## Production cleanup of unreported devices (2026-12-22)

- Backed up the live control DB online to
  `/opt/oneprint-control-cleanup-20261222-003736/control-before.sqlite`,
  then deleted 48 device rows whose `report` was NULL (no valid USB printer
  identity). Applied the same dependent-table deletions as the admin
  delete action in one transaction: task/print_evidence/cups_job/diagnostic,
  pending_device, device_lan and device; 48 audit `delete_device` entries
  were added. Before: 71 devices, 11 tasks, 2 diagnostics. After: 23
  devices, 0 tasks, 0 diagnostics, 0 report-null rows.
- One deleted device (`op-0f9d45df52b4f9221708dc32`) re-registered during
  the next 30-second poll interval and reported a real printer
  (`M7605D`, `generic-pcl5e`, firmware 0.4.48), so it is now retained.
  Final live snapshot: 24 devices, 0 report-null, 0 revoked; all 24 have a
  real printer identity (5 currently have no driver selected). No
  Cloud/OTA/device firmware was changed.

### Persistent unidentified-device filtering (2026-12-22)

- The 48-row cleanup was not sticky: four still-polling blank devices
  (`op-ed535b…`, `op-21c61f…`, `op-3265ac…`, `op-ff02e0…`) re-registered
  through deterministic auto-enrollment within the next 30-second poll.
- Control server commit `af6d370`: add a persisted `identified` marker to
  `device` (automatic migration from existing non-null reports), set it
  when a poll carries a real printer VID/PID, and returned device listings
  now show only `report IS NOT NULL OR identified=1`. Explicit legacy
  enrollment sets `identified=1`; previously identified but currently
  stale/revoked devices remain visible. Automatic registrations with no
  real printer identity stay hidden while they continue polling and will
  appear automatically once a real printer is attached. A host test now
  covers blank-report-hidden then valid-report-visible and migration of an
  existing DB was tried against a production snapshot.
- Control tests: 36 passed, 2 optional fixtures skipped. Deployed
  `oneprint-control:0.4.56-device-inventory` as container `7034899fed16`;
  previous container retained as
  `oneprint-control-before-device-inventory-20261222`; DB backup in
  `/opt/op-deploy-control-20261222/backup`.
- Live check after startup: DB has 28 device rows, `identified=1` for 24,
  and the `GET /admin/devices` filter yields 24 visible / 4 hidden; the
  hidden IDs are the four blank re-registrations. Public `/control/`
  returns 200 and unauthenticated admin API remains 401. No device was
  flashed/rebooted; no firmware or OTA change.

## Physical-validation scope recorded (2026-12-22)

- Project-owner-confirmed physical records cover HP 1020/P1005/P1102/
  M125/M126/M153/M154; several Canon PIXMA models; LBP2900/3000/3010/6000;
  Samsung ML-1915; Dell B1163; Brother 7360/7470D. The canonical record is
  `docs/physical-validation-status.md`.
- `hp-laser-spl` (HP Laser 103a/107a/108a, MFP 13x) is a recent port using
  the ML-1915 geometry and has no physical record yet; it is also absent
  from this checkout's current `main`. `canon-g1010` remains experimental
  with no G1810 physical output. Neither may be labelled validated.
- This overrides any impression from the 0.4.56 software/QEMU checks or
  PrintBridge's upstream baseline; no new physical tests were claimed.

## 0.5.2 cloud worker stack and OTA upload diagnosis (2026-12-23)

- Signed package `build/ota-0.5.2/OnePrint-0.5.2.espota`, 2916204 bytes,
  image 2,916,064 bytes, header version `0.5.2`, file SHA-256 `7a72f171230f67f1be5b2c4eadb64a93f41bbbd78333f66491052071f78bcfd7`.
- Change: `src/cloud_control.c` uses `CLOUD_WORKER_STACK` (16 KB) at all three
  `xTaskCreate(worker,"cloud",...)` sites, bounded by two `_Static_assert`s
  (16 KB floor, 20 KB ceiling). The watermark warning threshold became a
  quarter of the stack and prints `stack low: %u B left of %d`.
  `tools/preflight.ps1` gained the matching bound check and reports
  `cloud 16384 B`.
- Gate before flashing: `tools/preflight.ps1` 8 passed / 2 skipped / 1 failed
  (only the QEMU self-test, because `Get-Command bash` resolves to the WSL
  stub and there is no `/bin/bash`); compensated per the Windows rule with a
  `-Qemu` build plus `tools/qemu-smoke.ps1` ->
  `QEMU boot smoke passed (QEMU_SELFTEST ipp ready)`.
- Flash: the first two uploads with `tools/signed_ota.py` were not confirmed.
  The first one failed inside the device and logged
  `web_ota: OTA worker unavailable, largest internal block 576`. A prefix
  probe (`build/ota_prefix_probe.py`: request head plus the 140-byte prefix,
  body withheld, so no `esp_ota_begin` and no flash write) proved the device
  accepts the signature, the version, the slot state and the print/scan gate
  (`/update/status` reported `uploading`). The next attempt used
  `build/ota_upload_diag.py` (single attempt, never retransmits, watches for
  an early reply while sending): body sent in 45.4 s, `HTTP/1.1 202
  Accepted`, then `GET /update/status` -> `0.5.2 / ota_0 / valid / locked`.
  The second failure was never reproduced, so its cause stays unknown.
- Measured on the device: boot
  `heap: internal free 40607 largest 31744 min 8560, psram free 7775308`;
  three cloud polls in the first 121 s produced no `cloud: stack low`
  warning, where 0.5.1 warned on every poll with 1196 B left. The printer
  firmware slot is unchanged (`sihp1020-builtin.dl`, 128,999 bytes, crc32
  `6973e45b`, eligible).
- Named the previously unknown 12 KB thread: `internal_http_thread`
  (`src/airprint_esp.c:566`), created by `web_http` (`:601`) for every
  flash-touching request (GET `/api/printer-fw`, `/api/cups-print`, and any
  write to `/api/settings/*`, `/api/printer-target*`, `/api/scan-target*`,
  `/api/printer-fw*`, `/setup/connect`). It needs a 12 KB internal block and
  failed with `rc 12` on a fragmented heap, answering
  `503 {"error":"busy"}`.
- Not verified: long-run internal heap behaviour on 0.5.2. On 0.5.1 the
  largest internal block fell to 576-7680 B after about five hours while
  free memory stayed at 18-28 KB, and that fragmentation is what made the
  OTA worker and the internal HTTP worker fail; the 16 KB cloud stack adds
  about 4 KB of internal RAM to that budget. No HP 1020 hardware is
  attached, so firmware download and paper output remain untested. The
  0.5.0 `Failed to create task!` at 44.8 s is still an inference, not proof.
- Nothing was committed; the working tree is still dirty.

## 0.5.3 internal-heap exhaustion during cloud polls (2026-12-25)

- Root cause: `CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC` (the IDF default) routes every
  mbedTLS allocation to internal RAM. One cloud poll handshake transiently took
  about 46 KB of the roughly 46 KB free internal heap, so while it ran the 12 KB
  `internal_http_thread` and the 8 KB OTA worker could not be created. Measured on
  0.5.2 under a 240 s load (one `/api/settings/health` sample per second, one
  `/api/printer-fw` every 2 s): one `503 Service Unavailable`, internal `minimum`
  104 B, largest block down to 9728 B.
- Fix: `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` in `sdkconfig.defaults` (TLS memory in
  PSRAM), with the QEMU variant pinned back to internal TLS in
  `sdkconfig.defaults.qemu` because QEMU has no PSRAM. The cloud worker stack is now
  pinned explicitly with `xTaskCreateWithCaps(..., MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)`
  at all three creation sites, so "a flash-writing task must not run on a PSRAM
  stack" no longer depends on `SPIRAM_MALLOC_ALWAYSINTERNAL`.
- Diagnostics: new `src/heap_diag.c/.h` (`PRINTSERVER_HEAP_DIAG`, off by default)
  logs internal free/largest/min at the cloud poll phases and reports whether the
  worker stack is internal. `web_http` now logs the previously silent 503
  (`internal HTTP worker unavailable, largest internal block %u, path %s`).
- Gate: `tools/preflight.ps1` now reads the sdkconfig the build actually uses
  (`build/sdkconfig`; a stale root `sdkconfig` could satisfy it before), requires the
  explicit internal caps for the cloud worker and requires the external mbedTLS
  allocator. Preflight: 8 passed / 2 skipped / 1 failed (only the QEMU self-test, WSL
  has no `/bin/bash`); `-Qemu` build plus `tools/qemu-smoke.ps1` passed
  (`QEMU boot smoke passed (QEMU_SELFTEST ipp ready)`).
- Signed package `build/ota-0.5.3/OnePrint-0.5.3.espota`, 2916908 bytes, image
  2,916,768 bytes, header version `0.5.3`, file SHA-256 `71ff1c5da81a0f89e6f05c351b8d9193bd8352443189b092474c4352c33eb3b9`. Uploaded once
  with `build/ota_upload_diag.py`: body sent in 33.4 s, `HTTP/1.1 202 Accepted`,
  `GET /update/status` -> `0.5.3 / ota_1 / valid / locked`.
- Verified on the device with the same 240 s load: 0 x 503 (was 1), internal
  `minimum` 7920 B (was 104 B), largest block worst case 22528 B (was 9728 B).
- Not verified: behaviour beyond the 240 s load; the cloud link was unreachable
  (`poll link=2`) during the test, so a fully successful TLS session with PSRAM
  buffers was not exercised end to end; no HP 1020 hardware, so firmware download and
  paper output remain untested.
- Nothing was committed; the working tree is still dirty.## Brother HBP rawtobr3 alignment (2026-12-25)

- Not committed, not flashed. The version was left at the build default
  (`0.4.56`); a release needs an explicit `-Version`.
- `components/printers/brother_7360.c` now implements the two page set-ups of
  Brother's own Linux filter (`rawtobr3`), selected by model: `family_2010`
  (128 wake bytes, `@PJL SET PAPER`, 72 dots left, A4 4760x6815, Letter
  4888x6400) and `family_2014` (no wake bytes, `ESC&l4096a<26|2>a6d1E`, 96 dots
  left, A4 4776x6816, Letter 4912x6400). One shared job header, `put_edit` plus
  `encode_changes` sparse multi-edit rows, 128 rows / 16350 bytes per band, and
  a trailer with no byte after the final UEL. Driver ids `brother-dcp7080` and
  `brother-brlaser` are replaced by `brother-hbp2260` and `brother-hl2240`;
  `brother-mfc7360`, `brother-mfc7380` and `generic-brlaser` keep their ids.
  All five declare `DUPLEX_ROTATED`. The job state is now about 17 KB, so on
  the board it comes from PSRAM (the 2010 path used to fit internal RAM).
- Matching in `components/printers/printers.c`: `brother_model()` (prefix plus
  trailing letters, optional ` series`), the `brother_y2014` / `brother_y2010` /
  `brother_hbp_only` tables, and strict PID gates for `04f9:0330` and
  `04f9:0045` shaped like the existing MFC-7380 gate. The 2014 set-up still
  requires the exact `HBP` token in `CMD`, as `brother-dcp7080` did; the 2010
  and hbp-only tables keep the previous "CMD must parse" rule. The 101-model
  `brother_models.c` table stays the last-resort fallback to `generic-brlaser`,
  and the FX / Lenovo re-badges now resolve to it too.
- Two-sided printing: `printer_driver_t.duplex`, `printer_io_t.sides`,
  `printer_driver_duplex()` (a `D` after the model number), URF `,DM3` / `,DM1`,
  IPP `sides-supported` and `pwg-raster-document-sheet-back`,
  `job-media-sheets-completed` from the new sheet counter, and
  `airprint_config_t.printer_id`. `printer_queues_get()` zeroes its config, so
  the extra queues never advertise two-sided printing.
- Verification: `host/brother_host` (5 drivers x 2 papers x 2 dpi: exact head,
  band framing, every decoded row, exact trailer; plus matching, duplex and
  `ESC&l2S`) and `host/bjl_host` build and pass with MinGW gcc 16.2;
  `tools/check_brother_print.py` re-decodes all ten fixtures and passes.
  `host/net_printer_host` and `host/airprint_host` cannot be built on this
  Windows host (they need POSIX headers), so their `printer_driver_urf` call
  sites were reviewed, not compiled.
- Preflight: 8 passed / 1 failed / 2 skipped. The only failure is the QEMU
  self test, which cannot run here (`wsl: execvpe(/bin/bash) failed`); the
  substitute `tools/build-n16r8.ps1 -Qemu` plus `tools/qemu-smoke.ps1 -Rebuild`
  passed (`QEMU boot smoke passed (QEMU_SELFTEST ipp ready)`).
  `tools/preflight.ps1` signed `OnePrint-0.4.56.espota` (2,748,828 bytes,
  USB/IP build) locally; nothing was uploaded.
- Not verified: no printer was attached, so there is no DCP-7080/7080D IEEE
  1284 identity and no paper output. A 7080D whose `CMD` lacks the `HBP` token
  still gets no driver — the agreed trade-off for keeping the strict gate. The
  default-version build replaced `build/usb_host_probe.bin`, which held a
  `0.5.3` diagnostic image.

## 2026-12-25 oneprint/lite printer migration (committed as `2cb16b3`)

- Firmware version: unchanged; preflight signed `0.4.56`. No flash, no OTA upload, no reboot. Committed as `2cb16b3`.
- Signed package: `OnePrint-0.4.56.espota` (USB/IP build, image 2,855,696 bytes), signed and verified locally by `tools/preflight.ps1`; not uploaded.
- Commands and results:
  - `tools/build-n16r8.ps1`: normal image `usb_host_probe.bin` `0x2c2c50` (31% of the app partition free). The first attempt failed at `gdi_jbig.c:169` (`%u` with `uint32_t` under `-Werror=format=`); fixed with explicit casts, afterwards clean.
  - `host/drivers_host`: `102 drivers, 0 failures` (table invariants plus "no `*-ref` / `*-jbig1` profile is auto-selected" over three matching paths).
  - `host/bjl_host selftest`: `OK (0 failures)`; `host/brother_host`: all fixtures PASS; `host/ml1915_qpdl_host` in five modes gives the same CRC as the pre-migration `jbig1_enc` (`1d0983d6`, `e5347aea`, `f9210268`).
  - `tools/preflight.ps1`: 9 passed / 0 failed / 2 skipped (the two skips are the opt-in web e2e and host full suites). The first run failed only on the QEMU self test, because the gate accepted the WSL launcher stub on PATH as `bash`; `Get-UsableBash` now probes the shell (PlatformIO and make inside it) and the Windows fallback rebuilds `-Qemu` before booting it.
  - `tools/build-n16r8.ps1 -Qemu` plus `tools/qemu-smoke.ps1 -Rebuild`: `QEMU boot smoke passed (QEMU_SELFTEST ipp ready)`, image `0x23d1e0` (44% free). The deeper `tools/qemu_selftest.sh` still cannot run on this host: no PlatformIO and no make.
- Scope: 15 new driver files, `canon_capt_v1.c`, additive merges into `generic_spl2.c` / `generic_pclxl.c` / `generic_ipp_pwg.c`, the lite `jbig1_enc` superset, 38 drivers registered in `printers.c` (102 total), IPP-over-USB transport and platform wiring, `/target` buffer sizing, web driver list and labels, README compatibility rows.
- Still unverified: every migrated profile on paper (no printer attached); `oki-hiperc` keeps advertising colour at 300 and 600 dpi, and a colour page that does not fit in the PSRAM still free is now refused in `page_begin` before any page data is produced (`color-out-of-memory`), which no hardware run has confirmed (`host/drivers_host` asserts it; no gate script runs that binary); a driver that requires IPP-over-USB now also claims a vendor interface (class 0xff, alt 0, bulk IN + bulk OUT) when the device has no 7/1/4 interface, so `hp-m15w` and `hp-deskjet-2700` can be selected (claiming IPP on `hp-deskjet-2700` gives up local scanning, and no printer was attached to confirm it); the PCL-XL duplex page attributes are ported and `brother-dcp-l2548dw` advertises two-sided printing for its own device id (unverified on paper); `canon_capt.c` now carries lite's cancellation detection, `io.note` failure reporting and error-path engine classification only, so the four validated v2/v3 variants keep byte-identical streams.

## 2026-12-25 vendor IPP-over-USB claiming, PCL-XL duplex and CAPT error paths

- Firmware version: unchanged (`0.4.56`); no flash, no OTA upload, no reboot, no push.
- Scope: vendor IPP-over-USB claiming (`src/usb_printer.c`, `src/usb_printer.h`, `src/usb_ipp.c`, `src/print_job.c`, `src/airprint_esp.c`), PCL-XL duplex page attributes with the corrected `SimplexPageMode` tag (`components/printers/generic_pclxl.c`), CAPT cancellation and error-path reporting (`components/printers/canon_capt.c`) with its pinned evidence hash (`docs/capt-evidence.json`), host assertions (`host/drivers_host.c`, `tools/test_usb_selector.py`) and the README/AGENTS rows.
- Commands and results: `host/drivers_host` → `102 drivers, 0 failures`; `tools/test_usb_selector.py` → 2 tests OK; `tools/test_capt_evidence.py` → 6 tests OK; `host/usb_share_host` → passed; `host/capt_host` → `CAPT: 1940 checks, 0 failures` with every FNV baseline unchanged; `capt_sim` → 9 captures byte-identical (SHA-256) to the pre-change baseline. `tools/preflight.ps1` is run on this exact tree immediately before the commit; its result is in the commit message.
- Still unverified: no printer was attached, so vendor IPP claiming, PCL-XL two-sided output and the corrected simplex tag have no paper output; `hp-deskjet-2700` loses local scanning once its vendor IPP interface is claimed; `ATTR_POINT` still places the image at `(0,0)`.

## 2026-12-25 CAPT v2/v3 reference port

- Firmware version: unchanged (`0.4.56`); no flash, no OTA upload, no reboot, no push. Committed locally on `main`; not pushed.
- Signed package: `OnePrint-0.4.56.espota` (USB/IP build, image 2,859,824 bytes), signed and verified locally by `tools/preflight.ps1`; not uploaded.
- Scope: `components/printers/canon_capt.c` (reference v2/v3 driver body with this repository's diagnostics, ESP/native split, status-bit mapping and 128-line LBP3000 bands), `host/capt_host.c` (re-pinned baselines and rewritten regressions/replies/progress/fault groups), `host/Makefile` (`CAPT_POLL_SLEEP_US=0` so the host fixture does not sleep), `tools/test_capt_sim.py`, `docs/capt-evidence.json`, `tools/test_capt_evidence.py`, and the README/AGENTS/capt-* docs.
- Commands and results: `host/capt_host` -> `CAPT: 1945 checks, 0 failures` (baseline 811, regressions 32, faults 570, progress 516, replies 16); `tools/test_capt_sim.py` -> 2 tests OK; `tools/test_capt_evidence.py` -> 6 tests OK. New A4/Letter single-page FNV baselines: `7deedc3282f9a051`, `436ee6a96f9bf16a`, `30d11dda104c11dd`, `fd15f152764ff914`, `47ae2f94f5897287`, `c73b9ee46d1faf1c`, `a3cb5a49be844846`, `b32e28d7ac805f15`. `tools/preflight.ps1` -> 9 passed / 0 failed / 2 skipped (the two skips are the opt-in web e2e and host full suites); normal image `0x2c3e40` (31% free), USB/IP image `0x2ba330` (32% free), QEMU image `0x23e260` (44% free), `QEMU boot smoke passed (QEMU_SELFTEST ipp ready)`. The gate was re-run on this exact tree immediately before the commit.
- Still unverified: no printer was attached, so the ported success-path streams, the 300 dpi path and the ACK-only mode have no paper or real-reply evidence; the 300 dpi path is only host-exercised for `canon-capt-lbp3000`; LBP3000 bands are 128 lines instead of the official 256, so the stream is not byte-comparable to an official capture; `canon-capt-lbp3000` has no independent reference and no firmware-emulator result for the ported stream.

## USB/IP proxy on main 7ce6372 (local 0.4.56)

- Feed the end-of-job detector after successful loopback writes. The original worker lost the first buffer when opening TCP 9100. The new fake-worker test failed before the fix. Single-buffer PJL, split PJL, split PostScript and unmarked raw data now preserve bytes under short writes. Simulated idle closes occur at 400 ms for marked jobs and 5000 ms for raw data.
- Docker GCC ASan/UBSan passed usbip_session_host, usbip_wire_host, usb_share_host and raw9100_host. Python test_oneprint_usbip and test_usbip_airusb_harness passed 20 cases. GUTENPRINT=1 AIRPRINT=1 bash tools/run_tests.sh stopped at test_capt_evidence.py because origin/main canon_capt.c and its recorded digest differ.
- Isolated PlatformIO ESP-IDF 5.5 builds used sample configuration and the CMake OTA embed step at configure time. pio run -e usbip (PRINTSERVER_USBIP=ON), gen_symbols.py check and esptool image-info passed. Unsigned application SHA-256 dfcdbd4b9bb630e716e6c5240957c20a21928eabf64175007a9c7df44a0be877. No signed package, deployment, flash or physical print.
- pio run -e qemu passed. Espressif QEMU 9.0.0 reached QEMU_SELFTEST ipp ready. GET / and /api/state disconnected with pthread connection-task creation failures. No USB/IP hardware in the emulator. Full acceptance remains open.

## 2027-01-01 LED stack fix and COM6 flash

- Firmware version: `0.5.24`.
- Source changes: `src/main.c` increases `led_state` task stack from 3072 to 6144 bytes. `src/remote_print.h` excludes all `canon-capt*` drivers from the remote-render channel because CAPT requires its dedicated handshake and printer back-channel.
- Verification: portable host suites passed, including `drivers_host`, `driver_pack_host`, `bjl_host`, `capt_host` and 12 Python suites. Normal firmware rebuilt successfully at 3,111,872 bytes with 26% application partition free. QEMU boot smoke and MFC-7470D QEMU checks passed earlier in the same preflight run. The preflight's first host failure was caused by the Windows `python` alias returning 9009 for the PDF vector generator. Re-running with the configured IDF Python passed all 21 C and 12 Python host suites.
- Flash: COM6 full application flash completed and all four written regions passed esptool hash verification. Boot log confirmed ESP32-S3, 8 MB PSRAM, application `0.5.24`, and no `led_state` stack overflow during the observed 35-second boot window.
- Current device state: recovery had cleared stored Wi-Fi credentials before the flash, so the device is currently in `OnePrint-Setup-8E2E3D` AP mode at `192.168.4.1`. Station-mode stability after entering Wi-Fi credentials remains to be verified.

## 2027-01-01 Cloud identity persistence rule

- Root cause recorded: the second registration returned HTTP `409` because the
  recovery path erased `cloud_v1`, and the old signer also tied the P-256 key
  owner to the rotating cloud bearer. The same eFuse MAC therefore produced a
  new public key and could not prove possession of the server-side key.
- Rule added to the N16R8 harness: ordinary serial flashing, OTA, reboot and
  recoverable settings reset must preserve the same `deviceRef`, `sign_p256`,
  `sign_bound`, cloud enrollment and permissions. Only an explicit full factory
  reset may erase those records and require re-enrollment.
- Implementation: `cloud_identity.h` now owns the signer by
  `OnePrint signing identity v1:<MAC>`. Legacy bearer-owned records migrate
  their owner marker in place without generating a new private key.
  `recovery.c` clears only cloud task/profile runtime state and keeps cloud
  enrollment. `tools/n16r8_harness.py` and `tools/test_n16r8_harness.py` enforce
  the policy.
- Verification: `HardwareRules` 10/10 passed, the normal N16R8 build passed,
  and `build/usb_host_probe.bin` was regenerated. No device was flashed and no
  server deployment was performed in this step.
