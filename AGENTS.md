# AGENTS.md: technical notes for working on this project

User-facing setup is in README.md. This file is the technical record: how the firmware works, what was observed on the real hardware, how everything is verified, and what to watch out for.

## Working rules

- **Verify before touching hardware.** Every change goes through the host tests (`tools/run_tests.sh`, with `GUTENPRINT=1 AIRPRINT=1` for printing, IPP, scanning or HTTP changes, `WEB=1` for the web UI) and, when firmware behaviour changes, the QEMU self test (`tools/qemu_selftest.sh`).
- **Flash only with the user's go-ahead.** That includes OTA updates (`pio run -t ota`, `tools/remote.py upload`), reboots and the `panic` test. Reading `/info`, the remote log, the status pages and the serial log of a running board is fine. A real scan is harmless but scans whatever is on the glass: the user's documents are private, so don't describe them and don't keep copies.
- **Never read or print the secrets** in `.env` or the generated `src/local_config.h`. To check whether a key is set, test for a non-empty value without printing it, e.g. `grep -qE '^WIFI_SSID=.+' .env`. Reading a non-secret key (`HOSTNAME`, `MODE`) is fine.
- **Keep the core portable.** `components/canon_bjl`, `components/airprint`, `components/printers` and `components/scanner` build both natively (`host/`) and for the ESP32. Platform specifics go behind hooks or `#ifdef ESP_PLATFORM`.
- **Optimisations must not change output.** Pure speed changes must keep the reference CRCs below unchanged.
- **Don't edit a script while it runs.** bash reads scripts as it goes; an edit during `qemu_selftest.sh` broke a run with a syntax error.

## Verification harness (mandatory, 2026-12-10)

- Run `pwsh tools/preflight.ps1` before a commit or flash. Follow [the N16R8 checks](docs/harness-coverage.md#n16r8) for offline validation and separate on-board acceptance. The gate checks normal and USB/IP builds independently. Its signed test packages stay in isolated temporary paths. Never publish a USB/IP, import, diagnostic or QEMU build as a normal release. Record skips explicitly.
- The default gate runs the portable scan/flash policy test, 7470D raster decode, USB/IP host tests, both firmware builds, tray, web checks and OTA verification. With a usable QEMU it also checks the emulator. The Windows fallback exercises boot, web state and a dedicated 7470D IPP/scan simulation. A bash launcher alone does not provide PlatformIO or make.
- Embedded budgets are compile-time assertions, not suggestions: USB print OUT DMA `OUT_XFER_SIZE * OUT_XFER_COUNT <= 8 KB`; the scanner worker stack `>= 20 KB` (the kept-scan path overflowed 12 KB); HTTP connection stacks `>= 16 KB` and allocated from PSRAM via `esp_pthread_set_cfg` in the airprint listen thread (flash-touching handlers must not run from this stack); events hub `<= 12 KB` (created from a non-pthread task, so its stack is internal); `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y`; `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL>=8192` (allocation preference only). The scan worker selects PSRAM when present, restores the caller configuration and falls back to internal RAM on PSRAM-less QEMU. Require internal stacks explicitly for flash writes.
- Management/cloud HTTP paths that write NVS or flash (`/api/settings/*`, `/api/printer-target*`, `/api/scan-target*`, `/api/printer-fw*`, `/api/cups-print`) must run on the internal-stack dispatch in `airprint_esp.c` (`http_touches_flash`); the 16 KB connection stacks stay in PSRAM. Cloud/CUPS printing uploads the document to `oneprint.cloud` for conversion, so keep `LAN_TOKEN`/ACL configured on shared LANs.
- Keep the development PC on its current network. Use a separate phone to test AP provisioning. After an authorized flash, capture the serial line `heap: internal free ... largest ...` from `main.c`, then exercise the exact path being claimed: `/events` (SSE), `/scan/last` (kept) followed by `/scan/last.jpg`, `/scan/stream.jpg`, phone IPP, and USB/IP `attach`. A passing build or a partial endpoint is not acceptance.
- Record in `WORKTREE.md`: firmware version, signed package, the commands/results, and anything still unverified. Do not tag a release while any acceptance item is pending.

## 2026-12-25 CAPT v2/v3 reference port (current)

- `components/printers/canon_capt.c` now carries the reference `oneprint/lite` v2/v3 driver body with this repository's adaptations kept: `CAPT_DIAG` events, `ESP_LOGW` on a refused reservation, the one-second ESP delay after IDENT and the native/ESP split. The reference's Linux `pb_capt_io.h` usblp wrapper is not ported.
- Changed on purpose, with the user's approval: the handshake gains `capt_go_online`, a `capt_reserve` retry, `capt_release` on cancel/failure and `capt_read_input_status`; data chunks are `0xFF00`; the read timeout is 15 s; a status reply shorter than 36 bytes switches the job to ACK-only mode instead of failing it; packed-BCD lengths are only accepted on IDENT; `capt_send` splits writes into a platform-sized stack block (1024 B on ESP, 4096 B native) without changing the wire bytes.
- `canon-capt-lbp3000` uses the reference official bit encoder, 128-line bands (not the official 256), margins 96/120, official page and Hi-SCoA parameters and an EOB band, so one job holds about 210 KB of band buffers. All four variants advertise `{300, 600}` dpi and scale 300 dpi input onto the 600 dpi page.
- Deliberately **not** taken from the reference: its status-bit mapping. Bit 7 stays busy, bit 4 uninit, bit 2 buffer-full, bit 1 no-paper and status1 bit 14 no-paper, as in this repository. Bit 9 was never interpreted here, so the reference's "input needed" meaning is added rather than remapped. The reference's `error-stays` check has no bit to read under this mapping and is dropped.
- Port adaptations beyond the reference: the 25 ms disambiguation read uses the `printer_io_t` contract (`>0` bytes, `0` timeout, `<0` link error) instead of `errno`, which ESP-IDF transports never set; and a `bad-reply` now marks the link dead, because a declared length that does not match what arrived desynchronises the stream and `capt_release` must not keep writing.
- Regressions the user accepted: a job without a back channel is refused before any byte is written; a rejected `page_begin`/`page_line` argument no longer latches, so `job_end` can pad and print the page and return success; the completion wait accepts a page once decoding has moved on, after a bounded grace period, even when `received != decoding`; the buffer-full wait is gone. A device counter that wraps to zero reads as "no page in the decoder" and stalls the page.
- Verified: `host/capt_host` 1945 checks / 0 failures with re-pinned FNV baselines, `tools/test_capt_sim.py` 2 tests OK with re-pinned goldens, `tools/test_capt_evidence.py` 6 tests OK. `docs/capt-evidence.json` now records `independent_reference` as `not-established` and `firmware_emulator` as `not-tested` for `canon-capt-lbp3000`, because the earlier captdriver band comparison and the `qemu_bridge_smoke.py --lbp3000` result describe the pre-port encoder and handshake.
- Not verified: no physical CAPT printer was involved, so the ported streams, the 300 dpi path and the ACK-only mode have no paper or real-reply evidence.

## 2026-12-25 vendor IPP-over-USB claiming, PCL-XL duplex and CAPT error paths

- Vendor IPP-over-USB: `src/usb_printer.c` gained `find_vendor_ipp_interface()` (class 0xff, alt 0 only, bulk IN + bulk OUT) after `find_ipp_usb_interface()`, so `tools/test_usb_selector.py` still slices the production selector and now also exercises the vendor one. `open_device()` prefers the standard 7/1/4 interface and falls back to a vendor one only for a matched driver whose `.usb_ipp` is set; an unmatched device keeps every interface. `usb_printer_info_t.ipp_usb_vendor` records which kind was claimed, `usb_ipp_open()` refuses a request whose `standard` flag does not match it, and both call sites pass `!info.ipp_usb_vendor`. `hp-m15w` and `hp-deskjet-2700` become selectable; claiming IPP on `hp-deskjet-2700` gives up local scanning.
- PCL-XL: real HP PCL6 captures show `0x34 = SimplexPageMode` and `0x35 = DuplexPageMode` (`eSimplexFrontSide = 0`, `eDuplexVerticalBinding = 1`, `eDuplexHorizontalBinding = 0`), so `ATTR_SIMPLEX_PAGE = 0x35` was sending a duplex page mode on every page. `generic_pclxl.c` now sends 0x34 for simplex and adds `DuplexPageMode` (0x35) plus `DuplexSide` (0x36, alternating on `pages & 1`) when `io.sides` asks for two sides; `brother-dcp-l2548dw` advertises `DUPLEX_NORMAL` again, still gated by `printer_driver_duplex()`. `ATTR_POINT` stays `(0,0)`: the reference's `(margin, margin)` would re-centre the image but changes every page's geometry.
- CAPT: `canon_capt.c` gained cancellation detection, `io.note` failure reporting and error-path engine classification only. The four hardware-validated v2/v3 variants keep byte-identical streams (`host/capt_host` 1940 checks / 0 failures with every FNV baseline unchanged, `capt_sim` SHA-256 unchanged); the reference's band encoders, `capt_go_online`, `capt_release`, input-status handling and its different status-bit mapping were not ported. `docs/capt-evidence.json` pins the new `canon_capt.c` hash.
- Verified: `host/drivers_host` 102 drivers / 0 failures (new PCL-XL duplex byte assertions), `tools/test_usb_selector.py` 2 tests OK, `tools/test_capt_evidence.py` 6 tests OK, `host/usb_share_host` passes (that target does not compile `open_device`). No printer was attached; nothing was flashed, rebooted or uploaded.


## 2026-12-25 oneprint/lite printer migration (committed as `2cb16b3`)

- Source: the read-only `oneprint/lite` branch of `Padavan-Print-Server` (`overlay/trunk/user/printbridge/`). Only committed content was used; its untracked `calibration_page.*` is not part of lite and was not migrated.
- New driver translation units: `canon_capt_v1.c` (CAPT v1 on its own; the four validated CAPT v2/v3 variants in `canon_capt.c` are untouched), `canon_carps.c`, `canon_ufriilt.c`, `epson_escp2.c`, `gdi_jbig.c`, `hp_cp1025_color.c`, `hp_pclms.c`, `hp_qpdl3_jbig1.c`, `kyocera_kpsl.c`, `oki_hiperc.c`, `pantum_pl.c`, `samsung_m2070_ref.c`, `brother_mode1030_ref.c`, `generic_ipp_usb.c`, `generic_urf_ippusb.c`. Additive merges: `generic_spl2.c` (five QPDL profiles), `generic_pclxl.c` (`brother-dcp-l2548dw`), `generic_ipp_pwg.c` (the `usb_ipp` scaling path and `hp-deskjet-2700`). `jbig1_enc.c/.h` is now the lite superset (any width, `no_tp`); existing drivers stay byte-identical (five `ml1915_qpdl_host` modes produce the same CRC as the HEAD encoder).
- Interface: `printer_io_t.x_shift_hmm` and `.note`, `printer_driver_t.usb_ipp`, `printer_reports_gdi()`, `printer_driver_match_kind()`, the `MMFG:` device-id key, and `usb_ipp_transport.h` plus `src/usb_ipp.c` (bounded 4 MiB PSRAM spool, 32 KB reply buffer, the transport owns the USB job gate), and `usb_printer_info_t.ipp_usb_vendor` (the claimed IPP-over-USB interface is vendor-specific).
- `components/printers/printers.c`: 38 drivers registered (102 in the table), matching is additive (+467/-0 against the pre-session file), and no automatic path can return a `*-ref` / `*-jbig1` profile. The reference's loose branches (HP model-name selection of zjstream/xqx, Pantum ZJS, Dell PIDs over `dell-b1163`) were deliberately not imported.
- Review fixes: `/target` sizes its JSON buffer from the driver table (the fixed 6144 bytes would have answered 503), `gdi_jbig.c` casts `uint32_t` for `%u` (xtensa `uint32_t` is `unsigned long` under `-Werror=format=`), `raw_driver()` in `src/printer_queues.c` keeps IPP-over-USB personas out of RAW 9100 queues, and `host/bjl_host.c` skips the ported profiles in its pre-existing identity assertions.
- Verified: `host/drivers_host` 102 drivers / 0 failures, `bjl_host selftest` OK, `brother_host` all fixtures PASS, normal N16R8 image `0x2c2c50` (31% of the app partition free), QEMU image `0x23d1e0` booting to `QEMU_SELFTEST ipp ready`, and `tools/preflight.ps1` 9 passed / 0 failed / 2 skipped (the two skips are the opt-in web e2e and host full suites). Preflight signed `OnePrint-0.4.56.espota` locally; nothing was uploaded.
- Not verified / open: no printer was attached, so no migrated profile has paper output. `oki-hiperc` keeps advertising colour at 300 and 600 dpi (neither URF nor IPP can express "600 dpi monochrome only"). A colour 600 dpi page needs about 17 MB of heap against 8 MB PSRAM, so `page_begin` now compares the CMY planes it would need with the PSRAM still free and refuses the job before any page data is produced (`color-out-of-memory`); monochrome is unaffected and the refusal is not a printer link failure. `host/drivers_host` pins those figures and asserts it, and no gate script runs that binary. A driver that requires IPP-over-USB now also claims a vendor interface (class 0xff, alt 0, bulk IN + bulk OUT) when the device exposes no 7/1/4 interface, so `hp-m15w` and `hp-deskjet-2700` can be selected; an unmatched device never has an interface claimed, and claiming IPP on `hp-deskjet-2700` gives up local scanning. The PCL-XL duplex page attributes are ported: `SimplexPageMode` is 0x34, `DuplexPageMode` 0x35 and `DuplexSide` 0x36, and `brother-dcp-l2548dw` advertises two-sided printing for its own device id (unverified on paper). `canon_capt.c` now also carries lite's cancellation detection, `io.note` failure reporting and error-path engine classification; the reference's band encoders, `capt_go_online`, `capt_release`, input-status handling and its different status-bit mapping were deliberately not ported, so the four validated v2/v3 variants keep byte-identical streams. Nothing was flashed or rebooted; the tree was committed as `2cb16b3`.

## 2026-12-24 HP 1020 upstream absorption

- Sources (permissive, absorbed as facts and small logic, no vendor bytes): `1745761934/hp1020-macos` (MIT), `Orthodox2000/hp-laserjet-1020-linux` (MIT), `FrankThomsen-2026/hp-laserjet-1022-macos-driver` (MIT-0). `DWCD-Bingo/ESP32-PrintBridge` stays out (PolyForm + GPL-derived).
- The pinned HP 1020 cold-boot payload was wrong: the admitted file (126,151 bytes, SHA-256 `c14fdf0a…`, md5 `86403c3b…`) is the build upstream lists as `FWVER:20041129`, accepted and echoed but printing blank pages. The pin is now 128,999 bytes, SHA-256 `9a6d03c8…`, md5 `0cd1ac3a…`, which loads as `FWVER:20080222`. Both files were downloaded and hashed here (`build/hp-online-source-review/`, gitignored).
- Readiness for pinned models now requires the pinned runtime build, not just any `FWVER:`; a mismatch blocks jobs and is not re-pushed while the printer runs (power-cycle to redeliver). `src/printer_fw_format.c` classifies the payload envelope and refuses anything but ACL/PJL before USB is claimed, because a wrong envelope is accepted, echoed and can wedge the printer's USB controller.
- Firmware delivery recovers a stalled bulk OUT: `usb_printer_recover_out_stall()` clears the endpoint and drops unsubmitted bytes, and the store resumes from `usb_printer_fw_bytes()` with at most three retries, never replaying the accepted prefix. Print data is never recovered this way.
- The classic 1018/1020/1022 driver gained A5, B5, A6, DL, C5, C6, Monarch and #10 with `DMPAPER_*` codes checked against wingdi.h; envelopes add `@PJL SET MEDIATYPE=ENVELOPE` because `DMMEDIA` has no envelope value. A4/Letter output is byte-identical (`bjl_host selftest` CRC locks). Tray selection is not implemented: `printer_driver_t` has no source/media parameter and upstream's tray codes are PCL.
- Not ported: the MIT-0 driver emits PCL 5e, while on-hardware reports say the 1022 only accepts ZjStream. Small-paper centre-feed padding is not implemented.
- Verified: `printer_fw_format_host` 28 checks, `printer_fw_host` 2408 checks, `printer_fw_manifest_host` 0 failures, `bjl_host selftest` OK, N16R8 build `0x2a7700` (34% of the app partition free). No printer was involved: delivery, stall recovery, envelopes and the new pin are unverified on hardware. Cloud artifacts must be republished under the new SHA-256 before the online path can serve it. See `docs/hp1020-upstream-absorption.md`.
## 2026-12-09 CUPS failure diagnostics

- The admin conversion list shows job IDs and enumerated failure reasons from eligible attempts (PDF envelope/size, upload or connection change, worker rejection/availability/timeout, PPD mismatch, invalid output and restart recovery). Pre-admission rejections do not create jobs. No raw input, output or exceptions stored. A separate SQLite table and deletion trigger keep reasons scoped to the existing jobs and preserve the original job schema and device-facing protocol.
- Cloud control 16 passed and two optional archived-fixture checks skipped; release API 15/15 and workbench 28/28, Svelte check clean. Loopback Edge test confirms readable failure details at mobile and desktop sizes, no out-of-scope output or paper-confirmation action. Host shell suite attempted, stops at missing GNU make. No firmware, worker image or production changes; no deployment, OTA, commit or push.

## 2026-12-09 Cloud adaptation diagnosis

- Cloud console now displays a read-only adaptation assessment, distinct missing/stale/USB/conflict/unreviewed/selected/fixture/software/paper states, current evidence timestamp, next step and CUPS eligibility. Offline snapshots cannot advertise current verification. Missing command evidence is explicit even when a reviewed family allows software fixture verification. The summary does not change driver selection, authorization, firmware, CUPS worker or signed maintenance.
- Local control tests 14 passed, two optional archived-fixture checks skipped; API 15/15; web 28/28 and Svelte check clean. Disposable Edge cloud console regression passed on mobile and desktop, including report arrival, software verification, offline state and conflicting fixture digest. The portable shell suite is unavailable in the current environment (bash/make not on PATH). No physical tests, production database changes, OTA, deployment, commit or push.

## 2026-12-09 Optional LAN administrator candidate

- `0.3.48-lan-admin` adds optional independent LAN administrator protection. Default remains open for migration (no shared default administrator password). Initial setup/recovery is available only in the explicitly requested physical provisioning AP and requires a previously changed hotspot password; automatic Wi-Fi failure recovery cannot reset it. The AP credential change takes effect at the next AP start. The new administrator password is chosen independently (16–63 printable ASCII bytes, recommend password manager generation). Normal login, password change and logout are in the workbench, without buttons.
- NVS stores a versioned salted PBKDF2-HMAC-SHA256 verifier (100,000 iterations), not the plaintext. Four bounded random 256-bit RAM sessions, fixed eight-hour expiry, HttpOnly/SameSite=Strict cookies, reboot/change/logout invalidation, global login cooldown and single concurrent KDF. The login CSRF token is separate from the management CSRF token. Host, existing LAN_TOKEN, existing USB/IP setup restriction and signed OTA verification are retained. This is trusted-LAN HTTP, not HTTPS or universal authentication; existing provisioning network/ACL recovery and signed/physical OTA authorization are independent. Protected routes include LAN network, ACL, cloud settings, USB diagnostics, target and queue writes, and printer firmware mutation. Queue selection and printer/scan discovery remain public subject to existing policies.
- Web tests 28/28, Svelte check zero errors/warnings; Edge full mobile/desktop workbench with login failure, login and password change passed. QEMU private setup fixture (`PRINTSERVER_QEMU_ADMIN_TEST=ON` with cloud provisioning, `--provisioning --cloud --lan-admin`) passed private hotspot initialization, NVS persistence, route denials, login throttling, logout, password change, reboot session invalidation and public IPP/scan status/queue reads. The Samsung cloud fixture has no scanner; physical scanning under this login policy is not verified. Rebuilt same QEMU profile with `PRINTSERVER_QEMU_ADMIN_TEST=OFF` and passed old setup flow and automatic cloud registration/approval/revocation. Full portable suite attempted with `GUTENPRINT=1 AIRPRINT=1 WEB=1` but stops at missing GNU make. Real hardware KDF timing and wrapped HTTP routes have not been tested on a physical board.
- Unsigned production N16R8 app `build-auto-register-n16r8/usb_host_probe.bin`, 0x217e80 bytes / 0x400000 slot, SHA-256 `ad16ae04d4a21a1dd23210686f5bc51de57ebc6aa653b83a07634694ee4f61bc`. Fixture flag OFF. No signing, flash, OTA, deployment, commit or push. Existing `.151` and stable release not changed.

## 2026-12-09 Registration resilience candidate

- `0.3.47-registration-status` preserves pending requests through short contact gaps: the 15-minute lifetime and 100-entry bound are unchanged. The server supplies `fresh` and still refuses approval at 90 seconds without contact. On expiry the device automatically requests again. The console renders the same device reference with a stale indicator, refreshes devices and CUPS separately, suppresses duplicate approval submissions, and discards old session/read responses.
- Workbench shows Wi-Fi unavailable, waiting for time sync, cloud unavailable/rejected, local synchronization error, and seconds since the last accepted cloud reply. A transient registration failure does not erase a previously pending indication. The timestamp is monotonic, RAM only, and cleared when cloud support is disabled or manually reauthorized. No new device metadata is sent before approval. Diagnostic, signed maintenance, and document-conversion consent are unchanged.
- Node control and release tests 30/30 with archived synthetic native and CUPS output fixtures; web 28/28 and Svelte check 0 errors/warnings. Edge workbench mobile/desktop, standalone OTA (mobile/desktop/dark) and new cloud console regression passed. QEMU auto enrollment included a local registration-service 503 and recovery; independent cloud signed OTA install and early rollback runs passed. CI now uses Node 24 and includes explicit API and cloud-console browser tests. Full portable C shell suite remains unrun (GNU make not available).
- N16R8 unsigned app built at `build-auto-register-n16r8/usb_host_probe.bin`, 0x2162d0 bytes in 0x400000 slot; SHA-256 `723eace0cc468e45952a1ad02a6a12b5381cf4294f8aa23177f0da123107f86c`. QEMU also rebuilt. No signing, production deployment, real device approval, OTA, print/scan, commit, push or stable update. Existing LAN administrator authentication design and production source reconciliation are still pending.

## 2026-12-08 Production automatic cloud registration

- Built and isolated-smoked `oneprint-control:auto-register-0.3.46`. Cutover preserved the administrator account, SQLite state, CUPS worker, release API, and byte-identical stable OTA index. HTTPS serves the pending registration UI; anonymous registration is 401 and oversized request bodies are 413. Online SQLite backup and prior Nginx include are in `/opt/oneprint-auto-register.eWfHv4El`; previous container retained as `oneprint-control-rollback-cloud-controls-0.3.45`.
- Signed and independently verified the existing N16R8 candidate against the production trust anchor: `build-auto-register-n16r8/OnePrint-0.3.46-auto-register-esp32s3-n16r8.espota`, 2,186,284 bytes, SHA-256 `ec1362a9cf5a1f111f4527a0b32a013e5811df8c619923466b60f42b09d7b40c`.
- One signed LAN OTA to `192.168.3.151` returned 202 and went from `ota_1` to `ota_0`, booting `0.3.46-auto-register` in `valid` / `locked`. Brother MFC-7470D still identified; print and scan idle. Device automatically reported registration `pending`, `flags:0`, `online:false`; read-only production SQLite confirmed the matching fresh pending reference, no active enrollment and no tasks. Left approval for the operator. No physical print/scan, cloud OTA, or stable publication.

## 2026-12-08 Automatic cloud registration candidate

- `0.3.46-auto-register`: enabled devices generate and persist a random identity and submit a metadata-free HTTPS registration. The admin overview lists at most 100 bounded pending requests by a separately derived reference. Only authenticated admin approval permits reporting. Remote signed OTA and profile scopes remain independently off after automatic approval; CUPS consent is unchanged. Explicit local off persists, existing manual enrollments keep their scopes, and revoked credentials cannot reappear as pending. The Nginx include requires its documented http-scope rate-limit zone before deployment.
- Control tests 13 passed / 2 optional fixture skips; release API 15/15; web 28/28, Svelte check/build and Edge mobile/desktop workbench passed. Local Edge verified admin approval at 390/1280px. QEMU auto discovery/approval, reboot persistence, separate permission checks and revocation passed. The separate QEMU legacy grant/profile/confirmed cloud OTA regression passed. Full shell host suite still stops at missing GNU make.
- N16R8 unsigned candidate `build-auto-register-n16r8/usb_host_probe.bin`: `0x215ba0`, SHA-256 `116406c1c7be01c4cc5699d89251b880da45347955b68fdff53060664c934969`. Built with the explicit `src` component dependency closure (unused SDK protobuf-c files are absent in this checkout). No production deployment, signing, hardware OTA or device registration performed.

## Cloud control local end-to-end validation

- On Windows use the actual ESP-IDF Python executable, not the WindowsApps alias. Ordinary provisioning QEMU passed Wi-Fi setup, LAN management, RAW/IPP/eSCL, queues and local cloud consent.
- The separate `PRINTSERVER_QEMU_CLOUD_TEST` profile runs the real firmware poll and real Node/SQLite control service on host loopback. A synthetic Samsung identity selects `generic-spl2`; a signed OPP1 switches the USB queue to `samsung-ml191x-252x`, an older revision is rejected, and a higher signed restore returns to the built-in driver. Confirmed actual device reports/receipts, independent profile consent, server-side signature/identity rejection, serial exclusion and revocation. This does not verify a real Samsung printer or public HTTPS.

## 2026-12-08 Production cloud controls and signed LAN OTA

- User approved deployment. Built `oneprint-control:cloud-controls-0.3.45` on the production host and passed six isolated Node admin/control tests under the 192 MiB service limits. Replaced `admin-v1` with the same SQLite, bootstrap configuration, read-only mounts and live CUPS worker. Previous container retained as `oneprint-control-rollback-admin-v1`; verified private online SQLite backup in `/opt/oneprint-cloud-controls.Xf4QQDkU/control-before-cloud-controls.sqlite`. No administrator password reset or new enrollment. Verified public HTTPS has the new password/registration controls and requires login; in-host HTTPS also verified Origin filtering. No production password was used for verification.
- Staged the signed `0.3.45-cloud-controls` artifact via `ota-test`; full external HTTPS download matched its SHA-256 and public stable channel stayed on `0.3.34`. No fleet-wide OTA task.
- Sent a single signed LAN OTA to idle `192.168.3.151`, which returned HTTP 202, rebooted from `0.3.43`/`ota_0` to `0.3.45-cloud-controls`/`ota_1`, and reached `valid` / `locked`. Cloud settings report `enabled:true, flags:0, online:false`: ready for button-free authorization, not bound. The device still identifies Brother MFC-7470D and reports idle print/scan. No physical paper test, scan or cloud OTA was performed.

## 2026-12-08 Cloud preference and credential lifecycle

- `0.3.45-cloud-controls` separates the default-ready preference from the granted scope. A fresh board makes no cloud requests until authorized. Off persists across reboot and upgrade, preserves explicit legacy `flags=0`, invalidates challenges and stops polling/CUPS/remote tasks. Enabling again requires a new grant; reviewed cached profiles stay local. The existing random bearer is migrated when present. A single NVS record saves scope and bearer together. Rotation needs its own signed scope bit; a normal grant cannot re-key.
- Cloud administrator enrollment replacement invalidates the old credential, clears its snapshot and print evidence, cancels queued tasks, and marks dispatched tasks unconfirmed. The console pre-fills a random new password on first login and can generate another or accept a custom one. It saves only after validating the current password. The operator-only generation utility does not read or change production state.
- Node 29/29; web 28/28 plus Svelte check/build and mobile/desktop workbench smoke. Local Edge verified first-login generation, regeneration, reveal, custom password and re-login. QEMU confirmed disable survives reboot, old grant and rotation separation, signed OTA with confirmed install receipt, and remote profile/revocation. The full shell host suite stops at missing `make`. N16R8 signed artifact independently verified: `build-hp126-n16r8/OnePrint-0.3.45-cloud-controls-esp32s3-n16r8.espota`, 2,184,332 bytes, SHA-256 `9cfbeb2296e9acf4ad93d3f4f4ab2f1a4b2c0db80226691e500a36d7cb89f348`. Neither .151 nor the production cloud service was updated in this change.

## 2026-12-08 Button-free workbench cloud authorization

- `0.3.44-web-cloud-auth` adds signed one-use consent in Settings, default off. Local CSRF/Host checks and any configured LAN token remain. OPCLD001 binds an exact permission byte to a 32-byte per-device RAM challenge (10 minutes, reuse until expiration, invalidated by successful authorization or off). It shares the release trust anchor but not the OTA signature domain. The non-exportable signer remains offline; no server signing endpoint. Physical BOOT/UART fallback stays available.
- Playwright desktop/mobile and web 28/28, Svelte check/build, Node 28/28 with synthetic fixtures, QEMU cloud authorization with negative cases and real local control OTA install receipt, QEMU CUPS regression and normal QEMU web print/scan/signed LAN OTA passed. The full shell host suite stops at missing GNU make on this PC.
- N16R8 app `0x214cf0` fits existing OTA layout. Signed package `build-hp126-n16r8/OnePrint-0.3.44-web-cloud-auth-esp32s3-n16r8.espota` (2,182,524 bytes) SHA-256 `338c39c25ac8c94c09e9d52a233e2dedfb5cf76390db8a677805db08e2568c20`. Node independently verified the package and a synthetic grant from the offline signer. .151 still runs .43; no new device POST, binding, cloud task or release publication.

## 2026-12-08 Physical .151 signed LAN OTA accepted

- On user authorization, verified the staged `0.3.43-cups-fallback` package SHA-256 and sent one signed LAN POST to `192.168.3.151`. HTTP 202; observed `ota_1`/`0.3.33-ota-page` transition to `ota_0`/`0.3.43-cups-fallback`, first `pending` then `valid`. No retransmission, serial, or authentication change.
- New GET `/api/settings/cloud` is reachable (HTTP 200), with `flags:0` and `online:false`. Physical consent, registration and a strictly newer targeted cloud OTA remain to be tested on hardware. No cloud task or stable channel change.

## 2026-12-08 CUPS candidate OTA staging

- Signed `0.3.43-cups-fallback` N16R8 package with the existing production CNG key. The immutable test artifact SHA-256 `3b360b8d6af8670b11b0cdcf504ab40b0fe57c059efc1557f4664dff3db846cf` (2,181,260 bytes) was published via `ota-test`; complete production HTTPS download and digest verified, stable index still `0.3.34`. First external download timed out at 35 s while still receiving; a bounded repeat GET completed.
- Production control DB has zero active enrollments. LAN `.151` still reports `0.3.33-ota-page` / `ota_1` / `valid` / `locked`; cloud route returns 404. No serial port present, no repeat of the previously rejected signed upload, no device write/reboot, no queued OTA. Use the documented physical BOOT/UART maintenance path for the initial upgrade, then enroll and enable cloud OTA.

## 2026-12-08 Cloud administrator login and dashboard

- Production image `oneprint-control:admin-v1` replaces direct operator bearer access with the single `admin` account, original operator token as restricted bootstrap, salted scrypt verifiers in SQLite, and server-side HTTPS sessions. Password changes require the current credential and invalidate all sessions. Existing device authorization, CUPS worker and stable OTA index were preserved. See `server/oneprint-control/README.md` for recovery; do not revert to legacy bearer mode after initial setup.
- All 28 server/release tests passed, plus administrator tests in the 192 MiB production Docker image. Local Edge exercised password migration, login persistence, dashboard navigation, 375px mobile layout and logout. Production HTTPS login assets, logged-out rejection and Origin checks passed without using the production credential. A private SQLite backup is in `/opt/oneprint-admin-v1.wlxxaI/control-before-admin.sqlite`.

## 2026-12-08 CUPS production pilot deployment

- Production OnePrint control replaced `pilot-0.3.41` with `pilot-0.3.43`, preserving the existing enrollment state and admin hash. The separate Canon/HP worker is non-root, read-only, without networking or published ports; the control service reaches it via a dedicated Unix socket. The exact HTTPS CUPS location rejects unauthenticated requests (401) and bodies above 2 MiB (413). The public console serves the CUPS UI. Stable OTA index unchanged; no device OTA, profile delivery or paper test initiated.
- On the production host, a disposable control instance with a tmpfs DB and synthetic enrollment invoked the running Linux worker for G3810 and M126a. Both real outputs passed strict format/raster checks, matched the digest returned with that response, and produced a `converted` audit result in the disposable DB. The wrong USB generation was refused. Output digests are not stable across separate CUPS filter invocations; use the per-response digest for integrity, not a byte comparison to a new reference run.
- Private rollback materials are under `/opt/oneprint-cups-0.3.43.YFY4b3` (online SQLite backup and previous Nginx include); `oneprint-control-rollback-0.3.41` is stopped and retained. Do not restore the DB over newer state blindly. No customer documents were used for verification.

## 2026-12-08 CUPS fallback and local profile promotion

- USB hotplug auto-matches locally without enrollment. An enrolled bridge can offer online workbench conversion for an unmatched approved identity, after per-job page upload consent. RAW 9100, AirPrint and scanning do not go through CUPS. Record converter, identity, USB receipt and distinct paper verdict, never job contents. Only paper-verified, operator-signed, exact Canon profiles can promote this fallback to the existing local IVEC encoder, with local NVS persistence and a higher-revision restore path. See `server/oneprint-control/README.md`.
- Final N16R8 candidate `0.3.43-cups-fallback` is `0x214800` bytes in a `0x400000` app slot. G3810 and cloud/provisioning QEMU passed, including hotplug, no-consent local matching, protocol conflict, existing print/scan/RAW, LAN ACL, checksum, hot-swap rejection, USB receipt and signed local promotion. Node 26/26 and web 28/28; Svelte check and production web build passed. Full shell suite not run (no GNU make).
- The QEMU worker boundary returns prior CUPS-generated bytes; it is not a live Linux-worker integration or paper verification. No production worker or OTA deployment, no signed candidate and no physical testing.

## 2026-12-08 Driver-check follow-up

- URF ending before its declared page count now aborts, including an otherwise complete HTTP request ending between pages. G3810 emits no incomplete spooled page. After a local encoding failure it can close a previously transmitted page without resetting USB; a write failure or cancellation inside `SendData` requests transport recovery instead of appending invalid XML.
- Native UBSan self-tests verify full two-page IVEC boundaries, first/second page overflow, interruption before and during payload, and a clean next job. QEMU G3810 tests confirm missing-page and truncated inputs abort and a subsequent job completes; HP M126 and ordinary Canon regressions retain their expected CRCs and scan behavior. Control 8/8, release API 15/15, web 28/28 and Svelte check passed. Full shell suite was not run (no GNU make).
- Site verdict proof additionally binds the enrolled device ID and fixture length; missing/stale/corrupt CUPS references are unavailable, not a mismatch. The hardware `0.3.41-driver-check` image is `0x2128b0` bytes. No signature, OTA, production deployment or physical printer test.

## 2026-12-08 G3810 native IVEC and CUPS self-check

- Canon 5.60 CUPS output for `canong3010.ppd` confirms the IVEC job envelope, per-page PWG data, and PPD imageable sizes. G3810 uses 600 dpi sRGB with a bounded shared spool; RAW and independent scanning remain. Confirmed QEMU PWG/URF dual-page print, rejection without output, truncated input abort, eSCL and web scan, RAW CRC, and normal Canon print/scan/queue regressions. The existing HP M126 QEMU sample CRC is unchanged.
- Isolated non-root Linux CUPS workers for Canon and HP generated structurally validated output for fixed fixtures without a real printer. ESP32 QEMU and native probe digests agree; Node covers model conflicts, unreviewed protocols, missing/incorrect probes, verdict authentication and USB reconnect scoping. Hardware N16R8 candidate builds. No public service deployment, OTA or real paper/USB verification. See `docs/canon-g3810-offline-print.md` and `server/oneprint-control/README.md`.

## 2026-12-08 HP M125/M126 PCLmS candidate

- Customer USB `03f0:222a` is a shared M125/M126 identity (HPLIP); interface 1 was already claimed. Use a dedicated 600 dpi monochrome PCLmS driver with a per-page ticket and 64-row grayscale RLE bands. RAW stays byte passthrough; no HP SOAPHT scan backend. See `docs/hp-m126-offline-print.md`.
- Native UBSan matcher and write-failure tests pass; independent A4 and Letter decode matches exact pixels. HP M126 synthetic QEMU completes the web PWG and IPP URF jobs (two pages each, CRC `3111adbe`), rejects 300 dpi before writing, and preserves RAW. Separate Canon G3810 scan-only and ordinary Canon print/scan regressions pass. Web unit 28/28 and Svelte checks pass; full shell suite stops at missing `make`.
- Built local `0.3.39-hp126-test` N16R8 app (`0x20f9e0`) and verified profile and digest. No signed package created, hardware update, server deployment or real printer test.

## 2026-12-08 HP M154a color candidate

- Customer photos show `03f0:ae2a` claimed as mono `generic-pclxl` and an M154a badge. HPLIP 3.22.10 identifies this PID as shared ColorLaserJet M153-M154. Dedicated color PCL XL 600 dpi profile checks HP identity, exact supported models and any explicit command set; leaves unknown and contradictory identities on their existing fallback. Print-only; RAW passthrough unchanged. See `docs/hp-m154a-offline-print.md`.
- Native UBSan registry regression: six expected failures with the old implementation, zero with the fix. GhostPCL 10.06.0 independently renders the test page (`cb0ba51a`), including colored pixels. Synthetic USB QEMU completes 600 dpi RGB jobs via the USB queue and AirPrint/IPP, advertises color, and rejects 300 dpi without output. Canon RAW/IPP/eSCL and signed LAN OTA QEMU regression pass. Web tests 28/28 and Svelte check clean. Full shell suites blocked by missing GNU make/PlatformIO.
- N16R8 `0.3.38-hp154-test` app `0x20e130` and production signed package built and independently checked; no QEMU profile or test key. No device update or server publication. `.151` still has Brother and its locked pre-cloud firmware. Physical HP output unverified.

## 2026-12-08 Physical .151 cloud pilot preflight

- The test bridge at `192.168.3.151` remained on `0.3.33-ota-page`, `ota_1`, `valid`, and still claimed Brother MFC-7470D (`04f9:0271`). Print/scan idle. A single authenticated-by-signature LAN bootstrap request for `0.3.37-cloud-test` returned HTTP 403 `signature_or_version` before flash writes. Independently verified the candidate and local archived 0.3.33 package against the same embedded production public key; candidate version ordering, N16R8 profile, size and digest passed. The deployed binary and precise device-side failure reason were not confirmed. No POST retry, reboot or security change. No serial port visible on this PC.
- Public stable index still served 0.3.34; the cloud control page and API both returned 404. No server change, cloud enrollment, remote task or physical print/scan was performed. Next use the documented physical UART/BOOT-authorized bootstrap on this device, then a separately authorized isolated cloud deployment. The attached Brother cannot verify Samsung paper output.

## 2026-12-08 Cloud OTA device-to-service validation

- The isolated cloud QEMU fixture now reloads saved network settings after boot. The real Node control/release handlers and a temporary SQLite DB exercised per-device OTA using a test-signed image (`0.3.37-cloud-test` -> `0.3.38-qemu-test`). With diagnostics/profile-only consent, stale version or an untrusted signer, the task is rejected. A download interrupted after 8 KiB returns `failed` and keeps `ota_0` valid. An intact retry boots `ota_1` pending, remains dispatched until healthy, then records one `installed` transition. A separate fresh QEMU run reboots before confirmation, boots `ota_0` valid and records one `rolled_back` transition. Both receipts clear on acknowledgement; enrollment persists through reboot.
- An initial combined sequence (rollback followed by a second upgrade in the same QEMU process) hit a Windows QEMU access violation after OpenEth RX drops. The two isolated runs passed, with the harness waiting on UART rather than hammering guest HTTP during resets. The combined sequence has not been revalidated. No production OTA or boot logic was changed for this validation.
- Normal hardware/QEMU builds, non-cloud Canon print/scan plus signed LAN OTA, control 3/3, release API 15/15 (including both publisher channels rejecting QEMU packages), web 28/28 and Svelte check passed. Hardware app `0x20df00`: N16R8 profile, production HTTPS host, no QEMU host, printer identity or test public key. Full shell suites remain blocked by missing GNU make/PlatformIO. Production HTTPS, production signed package delivery and physical printer output remain untested. No deployment or device operation.

## 2026-12-07 Cloud control pilot

- `0.3.37-cloud-test` adds a separate opt-in HTTPS control client, independent NVS bearer/enrollment hash, physical one-time code, structured USB/RAW/print/scan metadata and distinct OTA/profile permissions. The normal print path remains local. The legacy debug ports are not exposed to cloud. QEMU never calls the production endpoint.
- `server/oneprint-control` uses Node 24 and SQLite with one operator, isolated devices, per-device signed tasks, audit, revocation and a Chinese console. `ota-test` publication preserves the stable index. The first OPP1 profile only selects the existing Samsung shared-family encoder for exact approved identity; selector 0 restores built-in matching at a higher revision. No universal driver loader or customer roles. See its README for deployment and limitations.
- Hardware and QEMU builds passed; hardware app 0x20dcc0 in a 0x400000 slot. Canon QEMU smoke passed print/scan and signed LAN OTA guard/confirmation; provisioning QEMU passed local cloud consent/default-off/replay/disable and existing setup, multi-queue and LAN settings. The portal language assertion now accepts the equivalent unquoted HTML attribute. Node control integration two tests, release API 15 and web 28 tests plus Svelte check passed. Full shell suites blocked by missing make/pio. Actual device-to-cloud HTTPS, cloud-initiated OTA, production signing, customer USB compatibility, container deployment and physical tests remain unverified. No firmware installed or server modified.

## 2026-12-07 Samsung shared-family candidate

- Customer `04e8:3297` screenshot shows generic SPL2. Use `samsung-ml191x-252x` for the shared family with compatible identity, not a fabricated exact ML-1915 name. SpliX ML-1910/1915/2525 share v3/plane 1/0x11/128 rows; the candidate reuses ML-1915 margins pending paper validation. Explicit contradictory model/vendor is not overridden by PID.
- Native UBSan registry and independent raster checks pass (family CRC `bd77fe6e`, generic unchanged `920d1033`); QEMU family selection, caps and RAW pass; 28 web tests and Svelte check pass. Full shell suites blocked by missing make/pio. No real printer available. See `docs/ml1915-offline-print.md`.

## 2026-12-07 Samsung ML-1915 candidate

- `samsung-ml1915` needs an exact IEEE 1284 model or Samsung USB product string. `04e8:3297` / `ML-191x Series` alone is ambiguous. 600 dpi-only profile uses SpliX's v3/plane byte 1, A4/Letter dimensions, 128-line sparse 0x11 bands, and hardware origin; generic output CRC stays `920d1033`.
- Native UBSan A4/Letter/blank captures, independent decode, synthetic QEMU model selection/capability and RAW CRC, normal QEMU print/scan regression, and web/OTA browser checks pass. QEMU does not have PSRAM for ML-1915 600 dpi encoding. `0.3.35-ml1915-test` signed N16R8 package locally verified; no physical printer, Win11 runtime or deployment. See `docs/ml1915-offline-print.md`.

## 2026-12-07 Canon LBP3000 print diagnosis

- Separate CAPT web/IPP and RAW 9100 paths. QEMU `PRINTSERVER_QEMU_LBP3000` injects the matched identity and uses a bounded synthetic peer, not USB OTG or Windows. Web USB queue at 600 dpi completes two pages (45032 bytes, CRC `1132cb3a`); missing IDENT/short XSTATUS correctly abort; 300 dpi emits zero bytes. RAW delivers IDENT but does not return the pending CAPT response, which is not the same as reproducing a Windows port-monitor failure. IPP then recovers.
- Native CAPT 1924/0 with UBSan; RAW seven cases; evidence ledger six tests. Optional captdriver band comparison: 673/700 exact, 27 reference-only trailing padding words. Normal S3 build and regular QEMU smoke pass. See `docs/lbp3000-offline-print.md`; no physical acceptance, production protocol changes, OTA, or USB writes.

## 2026-12-07 LBP3000 Windows offline probe

- Unpacked only Canon's signed x64 CAPT 3.30 package, verified the EXE, Setup and catalog signatures, and confirmed the LBP3000 USBPRINT ID and CNAB3 language monitor in the INF. Canon's support page for this package lists Win10 x64, not Win11. Did not install either the Canon driver or a USB/IP controller on the current non-elevated host.
- Loopback-only `tools/lbp3000_usbip_probe.py` models USB/IP enumeration, Printer Class ID/status and the first two CAPT probes; unsupported bulk commands stop the session. Four TCP tests pass. Its guessed IEEE 1284 string is not a confirmed INF match and it does not render jobs. No physical printer is available or needed for the next isolated Win11 test. See `docs/lbp3000-offline-print.md`. No production/firmware or deployment change.

## 2026-12-07 LBP3000 independent full-page raster check

- QEMU-only one-shot bounded serial capture uses 128 bytes of staging (a full-job buffer starved the emulator allocation). The web and IPP retry captures are identical, 45032 bytes and CRC `1132cb3a`. Independent pinned captdriver Hi-SCoA decoder under UBSan reconstructs both 600 dpi A4 synthetic pages byte for byte, each with exactly 44800 expected black pixels. Three host parser tests pass. This tests raster content, not real CAPT replies, Windows runtime or paper output; no production driver or board changes. See `docs/lbp3000-offline-print.md`.

## 2026-12-07 LBP3000 CAPT control and job-ID regression

- Verify the captured cold-start job/control milestones against the experimental captdriver sequence, including two zero bytes for E0A6, job-setup flags and per-page FIRE indices. This is not a physical timing or USB transaction check. Synthetic 88-byte XSTATUS succeeds in binary and packed BCD, whole and split 6+64+18; arbitrary read boundaries can still be ambiguous and the length heuristic is unchanged.
- Shared CAPT now refuses an A2A0 reply missing the device-issued job ID rather than falling back to dry-run ID 1. The new host regression first failed two checks on old code; QEMU with the fix aborts at 24 OUT bytes without job setup/raster/FIRE. Valid 45,032-byte two-page output is byte-identical to the original capture; no RAW changes or board deployment. See `docs/lbp3000-offline-print.md`.

## 2026-12-07 LBP3000 reservation rejection and virtual startup

- Loopback probe `A1A1` now uses ValdikSS's published 56-byte LBP3000 reply (pinned CC0 studycapt entry), with synthetic idle `E0A0`, `A0A8` and `A0A1` replies. Stops on non-query CAPT without acknowledging a job; five TCP tests pass. Candidate IEEE 1284 ID and actual Win11 driver binding are still unverified.
- LBP3000 firmware now rejects a full `A2A0` reply with error bit `0x80` before using its ID; no device reset, clear or retry is sent. Native UBSan normal/NDEBUG each pass 1,940 checks. QEMU rejection stops at 24 OUT bytes (zero pages, no setup/FIRE/end); successful two-page CAPT output and independent pixel comparison remain unchanged. RAW remains forward-only. See `docs/lbp3000-offline-print.md`; no driver installed or board deployment.

## 2026-12-07 LBP3000 Windows RAW observation harness

- The AXIS 1650 manual distinguishes vendor CAPT-over-TCP from Raw TCP; its Windows Standard TCP/IP example uses LPR. This does not establish LBP3000 over Win11 RAW, nor exclude a usable RAW mode.
- `tools/lbp3000_raw_probe.py` measures loopback connection, byte counts, termination and up to eight CAPT-looking prefix headers. `observe` is silent; `ident` is a diagnostic comparison sending at most one reference `A1A1` reply, never a job ACK. It does not store payloads. Six synthetic tests pass. Guest procedure and result interpretation are in `docs/lbp3000-offline-print.md`; no Win11 guest/Canon runtime, no changes to installed drivers, print queues or firmware.

## 2026-12-07 LBP3000 virtual USB/IP port reset

- The loopback probe simulates hub `PORT_RESET`; production ESP32 USB/IP still returns `EOPNOTSUPP` without forwarding the request or power-cycling the port. A failed or canceled IMPORT before export now rolls back interface claims without power-cycling when release succeeds. If release fails, keep the claim recorded and fall back to existing teardown. Native wire and session regressions pass under UBSan (session also with NDEBUG); USB/IP-enabled S3 build and 16 LBP3000 Python tests pass. No Win11 Canon runtime, physical USB validation or deployment. See `docs/lbp3000-offline-print.md`.

## 2026-12-07 OTA page parallel-load failure

- On the live MFC-7470D bridge running `0.3.32-ota-test`, Chromium navigation from the workbench reproduced reset/empty responses for OTA CSS and JS, although each resource responded when fetched separately. The exact resource that exhausted connection acceptance was not measured.
- Package `/update` as a single HTML response with inline CSS and script, authorized only by their build-generated CSP hashes. The page shows before a status poll succeeds and retries status independently; upload authentication, signature checks and confirmation remain unchanged. Browser regression denies unrelated requests and checks desktop, mobile, mobile dark and recovery from an unavailable status endpoint. No board deployment for this fix yet.

## 2026-12-07 Standalone OTA page refresh

- `/update` remains independently served so it works even if the workbench bundle cannot load. It embeds the workbench base CSS and uses local HTML, CSS and JS under `src/ota_ui/`. The existing status, raw/signed upload, access-token and signature contracts are unchanged.
- Svelte check, 28 web tests, the three browser OTA helper tests and the mocked desktop/mobile/dark OTA browser flow passed. Normal S3 and QEMU builds pass; `qemu_bridge_smoke.py --ota` verifies the embedded page assets and exercises raw guards and signed update/confirmation in QEMU. Full shell suites still require GNU make and PlatformIO on this Windows host. No real board update, reboot or deployment.

## 2026-12-07 Scan delivery and broader local regression

- eSCL no longer turns a failed scan into a padded JPEG or terminates the response as a successful chunked transfer. Preserve the terminal scan state before releasing the ring, stop sending buffered data on failure, and do not expose a failed kept scan from `/scan/last.jpg`. Pin a kept scan's buffer while checking its ID so concurrent requests cannot retrieve a different document under the previous ID.
- QEMU injected `StartJob` timeout: `/NextDocument` is interrupted (headers may already say 200), eSCL job is `Aborted` with zero images, no retained JPEG, and a new job succeeds. Also tested invalid/oversize settings, safe geometry clipping, and an actual HTTP reset during `read_image` followed by a clean retry. These tests do not fix or validate the physical MG2580S `StartJob` exchange.
- Normal ESP32-S3 and Canon/MFC-7360/MFC-7470D QEMU builds succeed. Canon smoke passes RAW/IPP/eSCL, 300 dpi A4/Letter exact JPEG comparisons, and signed OTA in the emulator. Both Brother profiles match host print fixtures (7360 HBP, 7470D PostScript) and pass web scan, including malformed/truncated scan cases. Brother eSCL remains unadvertised. Native strict UBSan focused scanner and IPP output tests pass; 28 web tests, Svelte check/build, and mocked mobile/desktop workbench pass.
- Synthetic 600 dpi RGB URF and PWG inputs with identical pixels both pass QEMU IPP and produce 718647 bytes, CRC `55c86d56`. This is not independent CUPS filter output or IPP Everywhere conformance. The CUPS QEMU harness now requires the intended DPI, a fresh completed job and matching nonempty host output. The host browser harness accepts plain and gzip CUPS sample files and preserves full diagnostics. Both shell scripts pass syntax checks, but the full runs still stop at missing GNU `make` / `pio` on Windows; previous live-browser assertion and CUPS/JPEG results are not cleared by the focused checks.
- Still open: original CUPS 600 dpi and independent URF/PWG fixtures, live browser integration suite, physical MG2580S scan, physical Windows/Brother USB/IP sharing, and full administrator authentication. Keep USB/IP exclusivity and current LAN access defaults. No physical programming, OTA, restart, commit or push.

## 2026-12-07 QEMU full-page Canon scans

- Before the fix, 300 dpi A4 and Letter streams both stopped at 607 JPEG bytes / zero lines in the constrained QEMU profile. The simulated scanner shared the ESP32 heap with the driver and still allocated a complete image block plus a raw RGB row; the row allocation at ScanParam reported failure as a scanner cancellation. Generate the requested image byte range directly into the emulated bulk-IN destination. Control replies, image headers, seeded block boundaries and transfer fault behavior stay the same. This does not change production USB, scan resolution or JPEG settings.
- About 26 KiB less emulated working storage at 300 dpi Letter (20064 -> 1024 response bytes, no 7680-byte raw row). With the existing 48 KiB ring, QEMU streams A4 (376798 bytes) and Letter (367685 bytes) to completion with zero emulator protocol violations and exact host JPEG hashes. Both are assertions in `tools/qemu_bridge_smoke.py`. Strict host scanner UBSan tests and four JPEG/PPM before/after comparisons pass; normal S3 and QEMU builds pass. An additional active HTTP disconnect during 150 dpi A4 image read now passes in the new QEMU build, and the next scan completes.
- A separate synthetic 600 dpi RGB IPP job completes in QEMU (201966 bytes received, 718647 emitted, CRC `55c86d56`), as do tiny grayscale and RGB fixtures. The older failing CUPS input was not re-run; no general 600 dpi interoperability claim. Full shell suites require tools not installed in the Windows environment. No physical print/scan, flashing, commit, push or OTA to a board.

## 2026-12-07 IPP output and PIXMA image cancellation hardening

- IPP zero-length fields and fragments bypass the buffer copy; the regression checks exact collection bytes and sticky allocation failure. The previous code trips UBSan when given an empty fragment.
- Do not treat a local PIXMA cancel as a device failure. The old code queried `ERROR_INFO` with 2543 image bytes still unread in a seeded regression. Finish only the current reply, matching a pending IN's requested length. Limit cleanup to two seconds/two timeouts; if the reply boundary remains unresolved, do not send more scanner commands and use existing reconnect diagnostics to quarantine the attachment. Brother cleanup is unchanged.
- Strict host UBSan checks for IPP and Canon scanning pass; synthetic 150 dpi A4 and 300 dpi Letter JPEGs are byte-identical to baseline. ESP32-S3 and QEMU builds pass. QEMU bridge smoke (RAW/scan/IPP order, eSCL, web scan and signed OTA) passes. A separate QEMU web-stream test disconnected while reading the image: canceled, zero emulator protocol violations, next scan returned a complete JPEG.
- The full host suite cannot run in the current Windows workspace (GNU make is missing). A separate concurrent HTTP cancel probe on QEMU 150 dpi A4 observed a task creation failure; it is not evidence of a successful active cancel via HTTP. Previously reported IPP 600 dpi, QEMU 300 dpi scan memory, IPP Everywhere JPEG and URF/PWG differences are not addressed. No physical flash, scan, OTA or USB/IP driver acceptance.

## 2026-12-06 MFC-7360 persistent USB/IP sharing foundation

- User approved stage A only: exact `04f9:024d`, bounded HBP boundary observer, single-task job/mount arbiter and fake USB. No changes to firmware source registration, boot modes or hardware. The observer validates framing, not all raster semantics or physical printer idle. `clean` requires a verified adapter; test-only evidence must not enable production sharing.
- Final focused strict ASan/UBSan normal and NDEBUG: 225791/0 each using three real encoder-generated fixtures. Core + Gutenprint host run exits 0; 28 comparisons. Extended AIRPRINT/WEB run exits 1 at existing browser assertion and retains separate IPP/scan diagnostics. See `docs/mfc7360-sharing-foundation.md` for evidence and later gates. Real driver operations, reply isolation and polling/cancel timing remain unverified. No customer release or concurrent port availability is claimed.

## 2026-12-06 HP cold-boot optimization (pre-online baseline)

- This records the offline baseline; the newer opt-in, device-authorized HTTPS path is documented in `server/oneprint-api/README.md`. Exact 1018/1020 model, length and SHA-256 pins are unchanged. The third-party HTTP scheme is historical.
- Use the existing USB FIFO for the initializer, wait for firmware evidence before claiming ordinary print admission, and do not retry after an attempted OUT write on the same attachment. Strict USB device-ID decoding and a nonempty `FWVER` indicate firmware only, not media/engine state or output. The supervisor runs outside exclusive USB/IP; no Flash hashing in the USB client connection callback.
- Split the existing 512 KiB `prn_fw` internally; verify inactive bank before publishing a sequenced CRC commit marker. Legacy PFW1 is read at offset zero until the first commit. A tombstone prevents interrupted replacement from undoing deletion. No scatter layout, partition table, OTA identity or licensing changes.
- Focused strict ASan/UBSan host 1571/0 normal and NDEBUG; genuine offline file cases 1592/0 for each model/mode. Review added pre-write device-ID confirmation, limited print gating to the reviewed pair, guarded the legacy delete marker, and disabled cache mutations during OTA confirmation. Both firmware builds and symbol checks pass, web 28/0 and mocked mobile/desktop pass. Full native and the QEMU subset exit 1; exact observations and scope are in `docs/hp-coldboot-optimization-validation.md`. Physical acceptance, deployment and publication remain open.

## 2026-12-06 requested HP / USB-IP source integration

- User requested merging `fix/hp-coldboot-safety` into main after updating main to `17322cc`. Retain both USB/IP/queue and HP changes; the HP supervisor starts only outside USB/IP mode. Historical candidate records below retain their original acceptance limits; this merge does not declare a customer-qualified release.
- Fresh focused HP normal/NDEBUG ASAN/UBSAN: store 1554/0, adapter 2668/0; USB/IP fake-USB harnesses pass, CAPT ledger 6/6, branding 8/8, web 29/0 and Svelte 0/0. Mocked mobile/desktop workbench passes after correcting main's stale pre-queue scanner assertions. S3/QEMU isolated builds and a synthetic USBIP=1 S3 build succeed.
- Complete native exits 1 at browser `no page errors`; IPP JPEG, URF/PWG differences, scanner cleanup and ipp.c:189 UBSAN remain. Fresh current-image QEMU subset exits 1 for IPP 600 driver-error/zero output and 300 dpi scan OOM plus cleanup. No physical validation or deployment. See `docs/merge-validation-2026-12-06.md` for current evidence; do not substitute historical pass counts.

## 2026-12-05 HP online acquisition (uncommitted candidate)

- Opt-in S3 download/cache/separate USB delivery for only the already-reviewed HP1018/1020 pins. Fixed third-party HTTP sources, no redirects/arbitrary URLs; hash pinning is not vendor authenticity or licensing. Default-off persisted consent is isolated in NVS `printer_fw_auto/enabled`; existing settings, auth, PFW1/partition/USB/encoder/OTA identity stay unchanged. No payloads in source/web/OTA and no support-count increase.
- Real HTTP adapter checks header errors, exact complete body, cooperative deadline/cancellation and cleanup. Store guards attachment generation and consent before erase and through commit, holds USB/network maintenance gates during fetch, and reuses the separate pinned USB worker afterward. Three consecutive scheduling attempts; a full 60-second cooldown starts at failure completion. Successful acquisition resets the budget so its cache can be delivered on the next poll. Obsolete workers cannot delay a new attachment. Disabling acquisition does not disable matching offline cache.
- Final strict normal/NDEBUG ASAN/UBSAN: adapter 2668/0 each, store 1231/0 each; genuine-file offline cases 1279/0 and 1278/0 each. Synthetic orchestration hash substitution remains test-only and explicit. Header-error RED 2 failures, third-attempt delivery RED 3 failures, slow-failure cooldown RED 4 failures. Web 27/0, Svelte 0 errors/warnings, production build and actual mocked mobile/desktop controls pass. Both isolated firmware builds/symbol checks pass; selected production sources and all seven assets are identical to the build tree.
- Final complete native rerun exits 1 at browser no-page-errors: CAPT 1924/0, ledger 6/6 and 28 Gutenprint matches, but IPP Everywhere 25/1, URF/PWG DIFFER, two scanner violations (3786/5544 unread bytes) and ipp.c:189:5 UBSAN diagnostics remain. General native/QEMU acceptance remains open, not overridden by focused passes. The observed current-image QEMU run stalls in 600dpi IPP with Ethernet receive-buffer allocation failures; its displayed CRC is the previous 300dpi job, not completed 600dpi output. Later scan checks are not reached; do not copy prior scan-OOM counts. Final rebuilt emulator image is byte-identical to that run. See `docs/hp-online-validation.md` for exact general-native diagnostics and historical separation.
- Local review only, no independent reviewer. Preserved preexisting safety work; no actual secrets read, hardware/serial/print/scan/flash/OTA/reboot, commit or push. Usage: `docs/hp-online-firmware.md`. Do not merge or distribute as a customer-qualified release.

## 2026-12-05 manual HP firmware upload correction (uncommitted candidate)

- Review correction: manual `/api/printer-fw` now holds the existing USB and network maintenance gates through receive, hash validation and cache commit, rolls back partial gate acquisition, releases on every admitted error/success path, and starts the asynchronous USB delivery only after releasing them. A second busy check closes admission races. The existing delete endpoint was not broadened in this correction.
- Manual uploads check the cooperative deadline after each blocking read, after hash finalization and before commit. A late final read/hash returns HTTP 408 and preserves the previous cache; a blocked read is not forcibly interrupted. The single-slot power-loss caveat remains.
- UI distinguishes acquisition (`已缓存`) from USB delivery (`正在通过 USB 下发固件`, historical failure/completion). Current `usb_needs_fw` takes precedence over stale `last_upload=ok`; completion is not printer acceptance or print success.
- Fresh strict store tests: 1554/0 normal and NDEBUG; genuine offline 1018 1606/0 and 1020 1605/0; adapter 2668/0 in both modes. Web 28/0, Svelte 0/0, build and mocked mobile/desktop browser pass. Isolated S3/QEMU builds and symbol checks pass. Full native/QEMU remain not accepted with the known unrelated diagnostics recorded in `docs/hp-online-validation.md`; no hardware, serial, print, scan, flash, OTA, reboot, commit or push was performed.

## 2026-12-05 HP cold-boot safety (uncommitted candidate)

- Explicitly approved bounded scope: exact model/length/SHA-256 pinning for reviewed 1018 `03f0:4117` and 1020 `03f0:2b17` files only. P1007/P1008 remain blocked; PPDs are offline references. Hashes are not vendor signatures, provenance or physical compatibility proof. No payloads in source/web/OTA and no printer-support-count increase is claimed.
- `src/printer_fw_policy.c` is portable; `printer_fw_store.c` stages and validates before erase, commits the unchanged 64-byte PFW1 header last, and separates CRC integrity from eligibility. Legacy PID=0 records remain visible but blocked. One atomic owner serializes slot status/write/USB reads; attachment generation and exact VID/PID rechecks protect worker acquisition/read/write/flush/completion. Cancel before job_end on transfer error to suppress its buffered flush. The existing USB job pins the old device until teardown; no USB-driver/encoder/layout/auth changes.
- Strict focused host normal/NDEBUG ASAN/UBSAN: 576/0 each. Genuine-file offline tests: 624/0 and 623/0, with one-byte tamper rejection preserving old flash. Synthetic success-path digest substitution is explicitly separate. Host critical sections are stubbed; not a physical or arbitrary threaded race proof. Web 25/0, Svelte 0 errors/warnings, build and mocked mobile/desktop pass; both isolated firmware builds/symbols pass.
- Final full native run exits 1 at browser no-page-errors assertion: 28 Gutenprint comparisons retained; IPP Everywhere 25/1 JPEG, URF/PWG DIFFER, scanner cleanup 0/1/1 = 2 violations, and ipp.c:189:5 UBSAN null-argument diagnostics remain. Do not reuse earlier runs' scanner counts or claim a sanitizer-clean suite.
- Fresh QEMU subset exits 1: direct 300/600 and IPP 300 match; IPP 600 job 14 aborts driver-error with 0 output/2040 received, scan 300 fails OOM, cleanup has one violation. No USB OTG/store endpoint in QEMU and no emulator OTA/crash subset coverage. See `docs/hp-coldboot-validation.md` and `docs/hp-coldboot-safety.md`.
- No actual secrets read, hardware/serial/print/scan/flash/OTA/reboot, commit or push. Candidate remains on `fix/hp-coldboot-safety`; general integration and physical acceptance remain open.

## 2026-12-05 CAPT review corrections (current candidate)

- Counter-dependent decisions now force fresh XSTATUS even without the ordinary-status change hint. Capture a pre-page decoding baseline; require receive/decode equality AND progress before FIRE. Bind out/completed to that confirmed remote page sequence. Nonzero and wrapped initial counters are covered; no per-job counter-reset assumption, new driver family or runtime external converter.
- Independent synthetic receive/decode/out/completed delays and stalls replace coupled counters. Always-on REQUIRE preserves setup calls and transport checks with NDEBUG. Short XSTATUS is independently rejected at page_begin, so progress gating cannot mask deletion of the length guard. Narrow LF attributes and a real isolated Git autocrlf checkout test protect the two exact-byte ledger source hashes.
- Fresh strict ASAN/UBSAN CAPT results: normal 1924/0, NDEBUG 1924/0; ledger 6/6. Old production progress tests fail 166/504. Receive-wait bypass fails 24/504; removal of progress gate, pre-page baseline or forced XSTATUS fails; old out/completed equalities fail 4/504 and 8/504. NDEBUG plus removed short-status guard fails 8/29. The isolated first-page baseline subset passes 120/0, and removing its baseline fails 56/120. Healthy FNV signatures unchanged. These are regression fixtures, not an independent CAPT protocol oracle.
- Final complete native suite exits 0, CAPT 1924/0, ledger 6/6 and 28 Gutenprint comparisons. Still open: IPP Everywhere 25/1 (JPEG), URF/PWG DIFFER, scanner cleanup 4 violations across 3 sessions (1/1/2), and ipp.c:189:5 UBSAN null-argument diagnostics in airprint.log and airprint-cancel.log. Do not label the entire suite sanitizer-clean.
- Both firmware builds/symbol checks pass. Fresh isolated QEMU output /tmp/tmp.oFnciPJ2b3 exits 1: direct 300/600 and IPP 300 match; IPP 600 job 14 aborts with driver-error/zero output, scan 300 fails OOM, scan cleanup has one violation. Web and scan 150 pass. General QEMU remains unaccepted; no CAPT firmware emulator or physical acceptance. See docs/capt-validation.md for latest logs and exact scope.
- Preserved preexisting changes. No hardware, serial, print/scan, flashing/OTA, reboot, commit or push; no 6000-printer compatibility claim. host/Makefile and tools/run_tests.sh unchanged in this correction round.

## 2026-12-05 standalone CAPT first implementation

- Written scope explicitly approved by the user. `canon_capt.c` now rejects extended status without all consumed counters (36-byte payload minimum) and latches page callback validation failures. Regression tests reproduced false completion/FIRE before the fix; valid output signatures remain unchanged. This does NOT establish the user's physical fault root cause.
- `host/capt_host` exercises public callbacks with bounded synthetic replies, 1400 assertions, all four variants/A4/Letter/multipage, transport and five allocation failures. Test-only compiler allocation redirection preserves production APIs and avoids GNU --wrap in default host builds. Its replies deliberately avoid the unresolved binary/BCD framing ambiguity. `docs/capt-evidence.json` separates local identity, regression, synthetic transport, independent-reference, emulator and physical evidence; hashes must track source changes.
- Final full native suite exits 0 with CAPT 1400/0 and ledger 5/5; 28 Gutenprint comparisons retain known blank padding. It is not universally clean: IPP Everywhere 25/1 (JPEG), URF/PWG differ, scanner cleanup totals 4 violations across 3 sessions, and ipp.c:189:5 UBSAN null-argument warnings appear in airprint.log and airprint-cancel.log. These non-CAPT diagnostics remain open.
- Both firmware builds/symbol checks pass. Latest QEMU output `/tmp/tmp.GBKaVAExTE` exits 1: direct 300/600 and IPP 300 match; IPP 600 explicitly aborts with driver-error/zero output, scan 300 fails OOM, scan cleanup has one protocol violation. Web and scan 150 checks pass. This newer run does not overwrite the earlier timeout history below. General QEMU remains unaccepted; no CAPT device emulator or physical acceptance. See `docs/capt-validation.md`.

## 2026-12-05 USB identity / catalog audit

- User confirmed standalone S3 and approved the shared-encoder/model-profile direction with CAPT priority on 2026-12-05: no runtime PC/NAS/cloud conversion dependency. The written spec `docs/superpowers/specs/2026-12-05-s3-standalone-printer-design.md` was explicitly approved by the user on 2026-12-05 for its bounded production implementation. The goal is about 6,000 actually working printers, not catalog entries. Reuse existing driver/model boundaries; host development tests/catalog generation are not runtime dependencies. This does not authorize hardware operations or commits.
- The final reviewed-candidate QEMU adapter exited 1: direct 300/600 and IPP 300 CRCs match, but IPP 600 stalls with repeated emulated Ethernet receive-buffer allocation failures; later web/scan checks were not reached. The adapter may print a stale previous-job CRC on timeout; do not label that a completed 600 dpi result. Earlier scan results below belong to a separate run. Both firmware builds/symbol checks and all 15 catalog tests pass; native suite exit 0 retains documented protocol diagnostics. No hardware operation occurred.
- Preserve exact VID:PID priority. IEEE1284 key/value boundaries accept case/whitespace variations, but oversized MFG/MDL values must reject model fallback rather than disappear into the USB product path. PS/PCL aliases are exact spellings, not arbitrary prefixes; known Canon model-only profiles still require a non-conflicting VID.
- `host/bjl_host match` exposes the portable matcher; `tools/audit_printer_catalog.py` audits local Foomatic XML without installing drivers. USB/general identities are not merged; neither top-level model names nor upstream driver recommendations prove protocol support. The investigated 6,023-record snapshot has 3,308 matches vs 3,296 baseline; this is NOT a hardware support count. Hashes and limitations are in `docs/printer-compatibility.md`. Keep unknown `04b8:003b` unsupported absent additional evidence; this is not a CAPT repair.

## 2026-12-05 experimental G1010 / G1810 investigation

- `canon-g1010` matches observed G1810 `04a9:183c` and exact Canon G1010/G1810 names. It is explicitly experimental, print-only, and based on the **G1000**, not G1810, Gutenprint 5.3.5 oracle. Its ink declaration is seven KCMY slots / 24 bytes, but raster blocks stay CMYK; no cartridge-selection `ESC (T`. Preserve the legacy default-driver ordering, foreign-VID guard and existing MG stream bytes. No tank level measurement or physical G1810 acceptance is claimed. See `docs/canon-g1010-experimental.md` for source and validation boundaries.
- `raster_decode` may return positive callback stop codes, not only page counts. Always latch driver callback errors before IPP decides completion. `tools/test_print_diagnostics.py` injects initialization/page-begin/line/page-end failures; successful driver cleanup must never turn these into completed jobs.
- The isolated Windows-build/Linux-QEMU print/scan adapter run passed direct 300/600 dpi test-page CRCs and 300 dpi IPP, but **failed** the 600 dpi IPP and 300 dpi scan cases with a low-memory condition (and one scan cleanup violation). The zero-output IPP job now correctly aborts. This is not a full QEMU pass or physical acceptance; no flashing, reboot or real job was performed.
- G1810 RAW/PrintHand output is not evidence for LBP3000 CAPT. CAPT USB encoding is bidirectional, but the current RAW9100 socket session does not relay backend replies. That limitation alone does not prove the Windows unsupported-port root cause. No CAPT fix is included here.

## 0.3.31 USB print/scan admission

- Normal-mode USB RAW, IPP and web/eSCL scans wait in the same bounded FIFO (`usb_job_gate`, three waiters, 90 seconds). Wait without spooling payloads. Maintenance and other non-waiting callers cannot cut ahead. Detach invalidates waiters by device generation; cancellation never frees an active job's slot early.
- Scan admission releases the scan-service mutex before waiting and does not allocate the shared image buffer during the wait. Keep the one active/pending IPP and single scan-service limits; do not claim durable or multi-document spooling. USB/IP still uses boot-time exclusive ownership and cannot infer vendor job boundaries.

- Queue review fixes: while waiting, IPP reuses the bounded HTTP receive buffer to detect a terminal socket error or provably incomplete EOF without draining/spooling the document. A valid TCP half-close is not cancellation. A full buffer can still mask a clean FIN until normal body reading resumes, and the existing wait limit remains.
- Force-cancel is disarmed inside the USB/RAW network backend finalizer before relinquishing ownership, serialized against its timer callback. Web kept and streaming scans treat explicit queue cancellation as a normal outcome. The QEMU smoke test covers partial uploads ending in FIN/reset with another job still holding USB, then a complete chunked upload half-closing and printing after the scan. The hardware cancel timer and last-page print/scan handoff still need physical validation.

## 0.3.30 experimental USB/IP

- `USBIP=1` with `MODE=normal` swaps the USB Host owner at boot; default `0` is unchanged. Keep the local USB driver and the exported USB device strictly exclusive. The existing OTA/restart/BOOT gate must also cover the import and cleanup states. Do not enable debug mode to test raw USB.
- TCP 3240 is plaintext, not administrator authentication. Export requires an on-subnet station IPv4 connection and an enabled IP/MAC rule with both permissions on one entry. LAN writes to that ACL are blocked in USB/IP mode; use the physically entered setup AP. Keep printer/scan payloads and USB string descriptors out of logs.
- USB/IP wire encoding is portable and tested by `host/usbip_wire_host`. `host/usbip_session_host` runs the production session loop against a fake TCP stream and USB controller; it tests import/control, chunking and cancellation, not electrical or driver compatibility. The ESP USB client task owns USB descriptors, interfaces, slots and DMA completions; never free a transfer lacking its callback. Only one hardware URB per endpoint; parallel endpoints, bounded PSRAM payloads. EP0 cancellation closes the tunnel. The normal QEMU profiles do not prove USB hardware behavior or Windows vendor driver compatibility.

## 0.3.27 mixed IP/MAC access control

- The whitelist is disabled by default. Mixed IPv4, IPv6 and unicast MAC rules share the 12 slots, with OR matching per requested permission. The `acl_v1` blob keeps its existing layout and IP types; a new MAC family uses six bytes and zero padding. Older firmware cannot interpret a MAC rule and fails closed if MACs were saved. The setup hotspot can restore the list.
- Resolve MACs only from the actual socket peer/local address and the exact on-link neighbor on a unique matching interface, on the lwIP core. Do not use a routed next hop or a default gateway as client identity. No cache miss grants access; an independent IP rule can still match. Keep MAC visibility in the settings API, not in status events or logs. This is an optional LAN filter, not administrator authentication.
- `tools/qemu_bridge_smoke.py --provisioning --mac-acl` tests real IPv4 ARP on OpenEth, mixed rules saved and reloaded, and enforcement over IPP, RAW and scan. The same QEMU profile tests IPv6 cache hits across two peer addresses and rejection of wrong zones, routers and incomplete entries with synthetic neighbors. This is not physical AirPrint or Wi-Fi acceptance.

## 0.3.20 workbench fixes

- Physical MFC-7360 bridge: a single signed LAN OTA from `0.3.19-zh-ui` (`ota_0`) returned HTTP 202. `0.3.20-workbench` booted in `ota_1` and reached `valid`. The served HTML and JavaScript match the local build; USB printer and scanner are present and idle. No physical print or scan was requested.

- Decode uploads independently of IndexedDB. Printing can proceed with the original browser Blob if the file transaction fails; only a committed write enters Files. Thumbnail encoding failure is not a document read failure. Never claim that a failed write was saved.
- Distinguish IPP operation success from the returned job state. Missing or nonterminal job state is unconfirmed, not printed. Scan Cancel acknowledges the request, not the final state. PDF export rejects missing source pages or card sides that were set but are no longer available, rather than dropping them.
- A visible tab polls `/api/state` if `/events` isn't delivering snapshots. Stop polling on valid SSE recovery, and discard superseded responses. The device and its print/scan protocols are unchanged.

## 0.3.19 Simplified Chinese web review

- Localized print/scan/files/process pages, their dialogs, status/reason/phase labels, firmware update display, provisioning error pages and the built-in fallback status page. UI labels are separate from scan/diagnostic JSON, signed OTA status values, IPP and eSCL. File/SSID/model names and diagnostic IDs may intentionally be non-Chinese. Device logs and the optional OLED were not localized.
- Includes English-browser desktop/mobile coverage for print options, scanner errors, file grouping, card editor and diagnostics; web unit tests include known and unknown device states. Provisioning and Brother signed OTA are checked in QEMU. This UI candidate was not installed or physically tested.

## 0.3.18 Brother page-end fix (physical 7360 acceptance)

- Physical MFC-7360 (04f9:024d), 2026-11-27: signed LAN OTA returned HTTP 202 and booted `0.3.18-brother-tail` in `ota_1` (`valid`). Exactly one A4/150 dpi web stream returned a complete 331029-byte, 1240x1754 JPEG (SOI/SOF/EOI and clean HTTP chunked finish) in 15.5 s. `done`, 1754/1754 output lines, `brother_close`, no USB reconnect or scan diagnostics, `last=0`. No retry or image retained. This is physical acceptance of the 7360 flatbed streaming path at 150 dpi, not a physical 7470D, 300/600 dpi or ADF test.
- After wrapped records, parse `0x82`, LE16 length (3 or 7), exact known status shape and a separate `0x80` marker. Reject missing or invalid fields and incomplete color planes. The short form requires every commanded wire row; the existing one-row bed-edge exception applies only to the known long form. Timeout diagnostics identify length, status or marker, with no raw trailer bytes retained or shown. Verified bytewise fragmentation, all trailer truncation points, malformed fields, short page/plane and bed edge natively; both pinned DCP-1510 raster captures replayed cleanly. Both Brother QEMU profiles passed kept/streaming checks and reject missing end marker even with full raster. Workbench desktop/mobile and web tests passed.

## 0.3.17 Brother page-end diagnosis (physical 7360)

- Physical MFC-7360 (04f9:024d), 2026-11-27: signed LAN OTA returned HTTP 202 and booted `0.3.17-brother-taildiag` in `ota_0` (`valid`), from `0.3.16-brother-edge` in `ota_1`. Ran exactly one A4/150 dpi streamed scan. All 1718/1718 physical rows arrived at the negotiated 291 mm limit with `planes=0`; the A4 output canvas is 1240x1754. The final `brother_wait` on endpoint `0x85` showed `label=trailer`, `missing=4`, `zlp=250`, `polls=0`, `trailer_hex=03 00 01 00 84 80`. HTTP 200 stream then ended incomplete after 20.5 s (328287 bytes, JPEG SOI present, no EOI); scanner remained present, `reconnect_usb=false`, `last=0`. No retry or image retained.
- The observed page-end record `82 03 00 01 00 84 80` and reference long form `82 07 00 01 00 84 00 00 00 00 80` are consistent with `0x82`, LE16 body length, body, then `0x80`. The old fixed 10-byte read after `0x82` consumes the end marker and waits for four bytes that never arrive. The diagnostic build intentionally does not change success criteria. Its only bounded exception to metadata-only logging is the received prefix of the trailer, exposed via the volatile diagnostic ring only after all commanded raster rows and planes have arrived. Do not log any pixel bytes. A follow-up fix should validate both known forms, require the end marker, and continue to reject incomplete raster, status, or marker.

## 0.3.16 Brother scan edge (physical 7360 verification)

- Physical MFC-7360, 2026-11-27: one authorized signed OTA from 0.3.15 ota_0 to 0.3.16-brother-edge ota_1 (valid), then one A4/150 dpi web stream. The scanner reported 291 mm / 1718 physical rows and all 1718/1718 commanded rows arrived with planes=0. Decoder reached the wrapped 0x82 trailer branch and received 6 of the 10 expected bytes after the header; missing=4, zlp=250, polls=0 in the final refill. Those six bytes were not compared, logged or retained, so the exact shorter trailer format is not yet established. Result: 20.5 s, 329311 bytes, JPEG SOI and 1240x1754 frame header, no EOI, incomplete transfer; scanner still present, no reconnect needed, last=0. No retry or image retained. Do not diagnose missing raster rows or assume any short trailer indicates success.

- The 1718/1754 observation is *output* progress, not proof the physical job was complete. Only at the negotiated bed limit, reconcile the dot limit with fractional whole-mm conversion if they differ by exactly one. Exact extended trailer at original bed edge can corroborate one-row alignment; repeated ZLPs alone require all **commanded** physical rows and no outstanding plane or timed-out IN in the terminal refill. Never retry or promote partial fields or incomplete pages after timeout.
- `brother_wait` is one terminal input timeout, distinct from parser rejection. Report physical rows/goal/bed limit, field and byte deficit, plane mask and counts of completed empty IN vs transport timeout in the final refill. No image data retained. Host tests exercise 291 mm / 150 dpi rounding, short ZLP-only page, full page with pending IN, partial fields and image margin. External replay uses the captured geometry rather than fitting the fake to the completed row count.

## 0.3.15 wrapped Brother color records (partial physical 7360 verification)

- Physical MFC-7360 on 2026-11-27: one authorized signed Wi-Fi update from 0.3.14 (ota_1) to 0.3.15-brother-wrap (ota_0, valid). One A4/150 dpi web stream reached 1718/1754 output lines (width 1240) before a timeout in brother_read on EP 0x85. HTTP 200, incomplete transfer after 20.4 s, 329311 bytes with JPEG SOI but no EOI. Only new diagnostic: scan_failed (-2); no parser rejection. Scanner remained present, reconnect_usb=false, last=0. No retry or image retained. Missing 36 output rows; whether end-of-page framing, reported geometry or USB wait caused this is unconfirmed.

- Physical evidence is limited to the previous rejection: 0x44, first length 7, zero lines. DCP-1510 public capture evidence matches that prefix but is not proof of full MFC-7360 compatibility. Accept wrapped uncompressed Cr/Y/Cb (44/48/4c) only with seven metadata bytes and a second bounded LE16 length. Keep strict image checks and old direct framing. Recognize the exact reference extended trailer only after all wire rows and complete planes. No automatic USB actions.
- `tools/replay_brother_reference.py <host executable>` replays complete color raster data and actual trailers from two pinned public DCP-1510 captures; session and geometry are simulated. Host regressions include fragmented and truncated wrapper layers (including LE16), real-width synthetic color, failed trailers, and legacy line types. Both Brother QEMU profiles use the wrapped emulator for retained and streamed JPEG checks.

## Signed LAN OTA (0.3.13 bootstrap / 0.3.14 release)

- Hardware acceptance, 2026-11-27: verified COM6 and LAN target identity and on-device partition table. App-only serial installation of bootstrap 0.3.13 at ota_0, leaving NVS and boot metadata untouched. Posted the signed 0.3.14 package once via `/update/signed` over Wi-Fi: HTTP 202, rebooted to ota_1 and reached `valid`; same LAN address, raw OTP guard `locked`. No physical scan or print job requested.

- POST `/update/signed`, fixed-length octet-stream. ESPSIGN1 signs magic, exact ESP version field, LE image size and ESP appended digest. Verify P-256 signature and strictly newer numeric release before taking the device gate. Compare the descriptor and hardware profile, independently hash streamed image content, validate the inactive slot and exact size before selecting it. OTP-protected maintenance for raw images is separate. `locked` on status is the *raw image* gate. Do not disable auth to test OTA.
- Production signer is a Windows current-user non-exportable CNG key, not stored in the tree; `src/ota_public_key.inc` is public. QEMU's known test key is compiled only under the simulator define. `tools/qemu_bridge_smoke.py --ota` exercises signature/replay/substitution rejection and wireless upgrade through health confirmation. `tools/signed_ota.py` uses the same public HTTP interface and checks version, slot change and valid; no POST retries.

## 0.3.12 Brother image protocol diagnostics

- Physical MFC-7360 (04f9:024d), 2026-11-27, 0.3.14-signed-ota: one authorized A4/150 dpi stream failed at brother_read, EP 0x85. First rejected record: width, header 0x44, declared 7 bytes, interpreted as 7 dots vs expected 1240, zero complete wire rows. HTTP 200 followed by incomplete chunked transfer: 607 bytes without JPEG EOI, 0/1754 output rows, 4.2 s. Scanner remained present; no reconnect requested, no document retained or retry. Meaning of this record is not yet established; do not relax the row width check on this evidence alone.

- On `brother_read` decoder rejection, keep the existing strict checks, `PIXMA_EPROTO`, and cancellation/close path. Emit one `brother_reject` event before cleanup. Field `row` counts complete wire rows; `header` and `declared` (payload bytes) use -1 when unavailable. `a` and `b` carry reason-specific counts, bounds or masks. Do not log payloads or add retries. A successful job, transport timeout or cancellation must not emit a parser rejection.
- Host faults cover bad size, unknown row kind, truncated PackBits, RGB alignment, wrong row width and early end. Both Brother QEMU profiles exercise streamed/retained success and a bad size: reject on row zero, no retained partial JPEG, metadata visible over HTTP. These are synthetic tests; there is no new physical scan or verified 7360 format fix in this change.

## 0.3.11 Brother scan startup and diagnostics

- Local MFC-7360 (04f9:024d), 2026-11-27, 0.3.11: one authorized A4/150 dpi streamed web scan reached `brother_read` after opening the session, obtaining geometry and sending the scan command. Terminal protocol error (-3), last endpoint 0x85, 0/1754 image rows, 607 bytes without JPEG EOI after 4.2 s; scanner still reported present, reconnect_usb=false, last=0. No document retained or retry issued. The specific parser rejection is not yet instrumented.

- Never drain a quiet bulk IN after session-open on the S3: a software timeout does not return ownership of the URB. Send geometry OUT first and read its response. Preserve the USB quarantine and same-IN retry guard; no command replay. `brother_scan_host` models a pending idle IN using the real wait policy and checks the first failure stage/endpoint through cleanup and a secondary close failure.
- Brother forwards five static stages to scan_service; latch the original failure before cancel/close. Session transfers that actually use endpoint zero must not inherit the previous bulk endpoint. Both QEMU Brother profiles assert the close phase after a successful scan. The diagnostics links open a separate tab with no opener; keep the streaming tab alive until the scan is saved.

## Local fork: read-only USB diagnostics

- `0.3.10-usb-diag`: `src/usb_diag.c` records typed USB metadata in a 32-entry RAM ring. Writers use a short critical section, no dynamic allocation, no formatting and no USB I/O. Snapshots are copied under lock, then encoded outside it. Never add raw device strings, serial numbers, filenames, documents, scan buffers, arbitrary log text or configuration secrets. A rejected device is history only, not a current claimed printer.
- The standalone `/usb-diagnostics.html` polls `GET /api/usb-diagnostics` only; deliberately does not mount the SPA/scan-sync. The portal has its own server; diagnostics is LAN only. `tools/qemu_bridge_smoke.py` checks the capped ring, synthetic lifecycle, read-only access and retained failure stage/endpoint. `node tests/workbench.mjs` covers navigation, refresh/error/recovery and mobile layout. Synthetic enumeration is not physical USB acceptance.

## Local fork: Wi-Fi setup

- `0.3.8-wifi-setup`: the provisioning hotspot uses APSTA with automatic station retries disabled. One provisioning worker serializes blocking RF scans with credential trials; HTTP only requests a refresh and renders the published snapshot. No scan route runs on the normal LAN. Cap the list at 12 unique named open/personal networks, strongest first, and escape SSIDs in both text and form fields. No network names or keys in scan logs; no scripts, CDN or internet dependency. `/manual` always works, including while RF scanning. QEMU provisioning uses synthetic RSSI/SSIDs and exercises empty/error/refresh and successful handoff; only a physical setup session can verify RF discovery with a phone.

- `wifi.c` owns STA and temporary WPA2 AP state. `wifi_portal.c` serves the AP-only form; the network task starts 9100, IPP, mDNS and debug services only once that portal and AP are closed. AP trial uses RAM configuration, and only commits `net_setup/wifi_v1` after STA gets IPv4. No station password is logged. The WPA2 hotspot starts with the public initial password `12345678` if `net_setup/ap_pass_v1` has not been set. The AP-only `/manage` form requires the current hotspot password and CSRF token and commits the replacement to NVS for the next hotspot start. No hotspot password is logged.
- Holding BOOT 6 s while idle and releasing schedules one setup boot via `net_setup/setup_once`; it does not delete working settings. The older 2 s job cancel is separate. See README.zh-CN.md for use and the QEMU provisioning test.

## Local fork: status LED and web OTA

- One dimmed GPIO48 WS2812. `led_state.h` defines the patterns and priority; `main.c` samples Wi-Fi/AP/USB/IPP/scan/OTA state. OTA write or pending boot verification wins over work; scanning wins over printing; recent errors win over armed/idle. Blue = connecting (slow) or setup AP (solid), yellow = online/no USB, green = ready (solid) or print (blink), cyan = scan (blink), purple = OTA armed (slow) or writing/verifying (fast), red = recent failure (fast); idle Identify blinks white. Board power LED is separate.
- `web_ota.c`: independent `/update` in normal builds, disabled in dev simulator mode, never served on the provisioning hotspot. Hold idle BOOT 3–6 s (less than 6) and release for a one-time 8-digit code, local UART only, 120 s, at most five guesses. Holding 6 s or longer still requests setup; a cancellation press doesn't authorize OTA. OLED wake-only press behavior is unchanged.
- Only fixed-length `application/octet-stream` requests are accepted. The body starts with the eight ASCII code bytes, then one ESP32-S3 application bin. Project and hardware profile marker are checked before writing. The device gate blocks RAW, IPP, scans and local jobs during upload. Only the inactive app slot is written; select it only after the image validates. The updated app is confirmed after Wi-Fi, IPP and web listeners, and network services are healthy for 20 s (180 s deadline). No HTTPS/signature; do not expose to untrusted networks. First installation requires approved serial update that preserves NVS; never use a full merged image for OTA.
- `tools/qemu_bridge_smoke.py --ota build/usb_host_probe.bin` tests app-slot switch, health confirmation and failed uploads on a temporary emulated flash. Re-run with `--ota-rollback` to reboot before confirmation and verify rollback on a fresh emulated board. `/test/ota-arm` exists only in QEMU, which has no BOOT button or WS2812. The build for real hardware is only the wrong-profile test fixture in that run.

## Local fork: additional printer profiles

- MG2580S aliases map to the existing Canon MG2500 driver (`04a9:176d`). The provisioning QEMU profile matches the MG2580S USB product string and tests the Canon IPP and eSCL path. The reported upstream real device is MG2550S, not MG2580S.
- MFC-7470D (`04f9:0271`) uses its own PJL-wrapped PostScript Level 2 output for the BR-Script3 engine; it does not share the MFC-7360/7360N HBP encoder. `host/brother_7470d_host` / `tools/check_brother_7470d_print.py` cover the raster, multiple pages and sink failures. Use `-Qemu -Brother7470D` with `qemu_bridge_smoke.py --expected-7470d-prn` for IPP, RAW and web scan. Hardware output/USB and Bonjour still need validation.

- Both Brother profiles (including 7360N) support experimental web-only flatbed scanning using the standalone `components/scanner/brother_scan.c`. Use the USB ID allowlist and interface 1, not model aliases, to enable it. It shares the scan worker and device lock with PIXMA; eSCL is gated off for Brother. See docs/brother-web-scan.md for evidence, tests and unresolved hardware checks.

## Upstream hardware notes (2026-10-07)

- The board sits at the printer, plugged into its USB port, with no USB cable to a computer. Everything is remote: `tools/remote.py`, `pio run -t ota`, `pio run -t logs`.
- `.env` has `MODE=debug`, `HOSTNAME=canon-mg2500`, `PRINTER_NAME=canon-mg2500`. The board is at <board-ip>. `canon-mg2500.local` takes about 5 s to resolve from the Mac (the firmware is IPv4-only and macOS also waits for an IPv6 address); the IP answers at once, so `remote.py --host <board-ip>` is quicker.
- Flashed over USB once with the rollback bootloader and the partition table with the `coredump` partition; since then updated over OTA (eSCL build on `ota_1`, confirmed).
- Working on the real hardware: printing (AirPrint from iOS), scanning from the web page (kept and streamed), eSCL from macOS Image Capture, remote log, OTA with confirmation.
- Not yet on the board: the Svelte web UI, the event stream and the button scan (tested on the host, in headless Chrome and in QEMU).
- 2026-11-08: a streamed 600 dpi scan crashed the board (panic, cache error) on a build whose ELF was gone. From the core dump alone: the panic landed in the `/events` hub thread inside `select()` while the scan thread was in `encode_block` on the other core; the bad access itself is not identified yet. The user also reports boards that stay dead after such scans (no reboot): more likely a hang than a panic, since a panic always resets (RTC watchdog armed by the panic handler). Since then: the symbol table, `.pio/elf`, the scan state in the core dump and the panicking task watchdog, on the board since 2026-11-08 (OTA to `ota_1`, confirmed; `/symbols` answers with the build's 6743 functions).
- 2026-10-07: an I2C OLED wired to SCL GPIO41 / SDA GPIO42; the screen build went on over OTA (`ota_1`, confirmed) and finds the display at 0x3C. Whether the picture is right (SSD1306 vs SH1106) is still to be checked by eye.

## Layout

```
components/canon_bjl/   portable C
  canon_bjl.c           MG2500-family job/raster stream generator (A4, Letter; per-model
                        variants), PackBits, dither, CRC
  bjl_render.c          RGB/gray lines -> CMYK, dot gain correction, dithering
  testpage.c            line-by-line test page renderer
components/airprint/    portable C (BSD sockets + pthreads)
  include/printer_driver.h  the printer model interface (capabilities, raster -> printer data, status)
  printer_driver.c      shared driver helpers: paper for a page, URF string
  airprint.c            HTTP/1.1 + IPP server (ports 631 and 80), job table,
                        raster -> printer pipeline, http_handler hook, status JSON
  events.c              live state for the web UI: GET /events (SSE), /api/state
  ipp.c                 IPP message codec
  raster.c              streaming URF / PWG raster decoder
  icon_png.h            128x128 PNG, generated by tools/gen_icon.py
components/printers/    portable C: the printer drivers
  printers.c            the list of drivers, printer_driver_find(), printer_driver_match()
  canon_pixma.c         Canon MG2500 and 22 related series: canon_bjl + bjl_render, test
                        page, IVEC status
components/scanner/     portable C (pthreads)
  pixma_scan.c          MG2500 scan protocol (from SANE's pixma backend)
  jpeg_enc.c            baseline JPEG encoder fed line by line (integer only)
  scan_service.c        scan jobs, stream / last modes, /scan and /eSCL endpoints, button
  shared_buf.c          the big PSRAM buffer shared by scans and the dev capture
  fake_scanner.c        emulated scanner: device side of the protocol, test page
components/oled/        portable C: the status screen
  oled_ui.c             128x64 layout from the print/scan state, 5x7 font
components/webui/       portable C: the web UI's files from flash (gzip, ETag)
  web_assets.c          generated by tools/gen_web.py from web/dist (git-ignored)
web/                    the web UI: Svelte 5 + TypeScript + Vite (see Web UI)
  src/lib/              logic: urf, ipp, layout, pdfwriter, source (pdf.js), print,
                        scan, files (IndexedDB), process, device (events)
  src/views/            Printer, Scanner, Files, Process
  src/components/       sidebar, dialogs (print, viewer, picker, crop, ID card)
  tests/                node unit tests (*.test.ts), e2e.mjs (headless Chrome)
src/                    firmware (ESP-IDF via PlatformIO)
  main.c                button, LED, screen, startup, OTA confirmation task
  usb_printer.c         USB host driver: printer class (bulk OUT + IVEC back
                        channel) and the scanner interface (synchronous bulk I/O)
  airprint_esp.c        glue: printer and scanner hooks, status mapping, mDNS
                        (_ipp, _uscan), shared buffer allocation, dev mode
  debug.c               MODE=debug: log ring + live stream, RTC log tail, core
                        dumps, OTA with rollback, /info (HTTP 8080, log 2323)
  symtab.c              reads the symbol table after an app image (crash names, /symbols)
  wifi.c                WiFi station, SNTP
  print_job.c           the driver (the attached printer's, else CONFIG_PRINTER_DRIVER), its
                        handshake, the test page job
  status_led.c          WS2812 over RMT; portable rules in led_state.h
  web_ota.c             physical authorization and browser OTA (no debug server required)
  oled.c                status screen: I2C (SSD1306 / SH1106), state polling, sleep
  qemu_selftest.c       app_main of the `qemu` env (dry runs, IPP, scans, debug server)
  Kconfig.projbuild     test page resolution, LED GPIO/brightness, button GPIOs
                        (BOOT, its twin, the user button), screen pins /
                        controller / rotation / sleep
host/                   native builds of the portable code (make -C host)
  bjl_host              test page / encoder / unit tests
  airprint_host         the AirPrint server on the Mac with the web UI, jobs ->
                        out/job-N.prn, scanning from the emulated scanner,
                        SIGUSR1 = the button, GET /dev/oled.pbm = the screen
  scan_host             scanner protocol tests, JPEG output for check_jpeg.py
  oled_host             screen drawing tests, every screen -> out/oled-*.pbm
tools/
  run_tests.sh          all host checks (optional parts via env vars, see below)
  qemu_selftest.sh      the firmware on emulated ESP32-S3: IPP, prints, scans, OTA, crash
  remote.py             MODE=debug board over WiFi: info, log, upload, reboot, crash, panic, level
  ota_target.py         PlatformIO targets: pio run -t ota / -t logs; after each firmware.bin
                        the symbol table and the ELF kept in .pio/elf/<elf sha256>.elf
  gen_symbols.py        function names appended to firmware.bin (add, check, lookup)
  bjl_decode.py         decodes a printer stream, validates it, renders PNGs
  raster_to_png.py      shows a URF / PWG document as a PNG
  check_jpeg.py         strict JPEG decode (djpeg), size, dpi, PSNR against a reference
  compare_gutenprint.py byte-for-byte comparison against Gutenprint
  gutenprint_ref/       builds Gutenprint 5.3.5 and renders its reference streams (MG2500 and
                        one model per canon_bjl stream variant; GP_DRIVER=<driver> for others)
  gen_local_config.py   PlatformIO pre-script: .env.example + .env -> src/local_config.h
  gen_web.py            PlatformIO pre-script (and host/Makefile): builds web/ when
                        it changed (npm ci, npm run build), packs web/dist
  gen_icon.py           printer icon -> components/airprint/icon_png.h
  oled_preview.py       out/oled-*.pbm -> out/oled.png (all screens on one sheet)
  gen_sd_pinout.py      docs/sd_card_pinout.png (SD card idea, parked)
  testdata/             PPD for cupsfilter, ipptool cancel test
sdkconfig.defaults      all ESP-IDF settings
sdkconfig.defaults.qemu added for the qemu env only (DIO flash)
partitions.csv          nvs, otadata, phy_init, ota_0, ota_1 (4 MB each), coredump (128 KB)
```

## Configuration

- `.env.example` (committed) lists every key with its default. `.env` (git-ignored) overrides them, and is created from the example on the first build. Every key becomes `#define KEY "value"` in `src/local_config.h`. Keys: `WIFI_SSID`, `WIFI_PASSWORD`, `PRINTER_NAME`, `HOSTNAME`, `MODE`.
- `MODE`:
  - `normal`: printing and scanning.
  - `debug`: `normal` plus remote access (log, core dumps, OTA; see Debug mode). What the board runs now.
  - `dev`: fake printer (jobs converted and captured, nothing printed) and the emulated scanner (scans of the test page at about USB speed).
- `sdkconfig.defaults` holds all ESP-IDF settings; the qemu env adds `sdkconfig.defaults.qemu` through `board_build.cmake_extra_args`. The generated `sdkconfig.<env>` is git-ignored; delete it to pick up changed defaults. Notable settings: `-O2`, 32 KB I-cache / 64 KB D-cache, QIO flash with DIO 80 MHz flash arguments, octal PSRAM (`SPIRAM_MALLOC_ALWAYSINTERNAL=8192` default), `LWIP_MAX_SOCKETS=30`, rollback bootloader, ELF core dump to flash, a task watchdog that panics (`ESP_TASK_WDT_PANIC`: a hang leaves a core dump and reboots), FreeRTOS trace facility (task list in `/info`).
- `PROJECT_VER` is set in `CMakeLists.txt`, because ESP-IDF's `git describe` fails in a repository without commits. The project name is `usb_host_probe` (OTA uploads must match it).

## Build and test

```
pio run -e esp32s3                  # firmware
pio run -e esp32s3 -t upload        # flash over USB (only with the user's go-ahead)
pio run -e esp32s3 -t ota           # build + update over WiFi (MODE=debug board; go-ahead needed)
pio run -e esp32s3 -t logs          # follow the board's log over WiFi
tools/run_tests.sh                  # unit tests (C and web), test pages, scans + JPEG checks, firmware build
GUTENPRINT=1 AIRPRINT=1 tools/run_tests.sh   # + Gutenprint equivalence, AirPrint, scanning and eSCL over HTTP, events, button
WEB=1 tools/run_tests.sh            # + the web UI in headless Chrome (needs Google Chrome)
QEMU_XTENSA=/path/qemu-system-xtensa QEMU_LIB_PATH=/opt/homebrew/lib tools/qemu_selftest.sh
cd web && npm run dev               # the web UI with live reload, against host/airprint_host on 8631
                                    # (DEVICE=http://<board-ip> npm run dev: against the board)
cd web && npm run check             # svelte-check (types)
```

The npm registry configured on this Mac does not answer; install with `npm install --registry=https://registry.npmjs.org/`. `typescript` stays at 6.x: `svelte-check` 4.7 refuses 7.

What the host tests cover:
- `bjl_host selftest`: encoder unit tests; every driver's test page against the direct `canon_bjl` one; the choice of driver for a device (`printer_driver_match`: USB ids, model names with and without " series", other makers); test page streams decoded by `bjl_decode.py`.
- `GUTENPRINT=1`: our encoder fed Gutenprint's ink planes must reproduce Gutenprint's stream byte for byte: the MG2500 at 300 and 600 dpi, Letter, 2 pages, and the same four for one Gutenprint model of each other stream variant (`compare_gutenprint.py --model`).
- `scan_host selftest`: the pixma protocol against `fake_scanner` at 75-600 dpi and odd areas (x not a multiple of 32, a 6 px strip at the right edge), busy retries, a consumer stopping the scan, a cancel during warm-up, a scanner error mid-image, invalid parameters. Every delivered line is compared pixel by pixel with the test page; the fake flags any protocol violation, unread reply or unclosed session. JPEG encoder: odd sizes, padding, early finish.
- `scan_host scan`: whole pipeline to JPEG for A4/Letter at 150-600 dpi, checked by `check_jpeg.py` (djpeg strict decode, size, dpi, PSNR >= 38 dB).
- `oled_host`: pixel layout, glyphs, scaling, clipping, UTF-8; then every screen (booting, no printer, ready, ink low, no paper, printing, printed, test page, scanning, scanned, failed, no WiFi) into `host/out/oled.png`. Look at it after any layout change.
- Web unit tests (`web/tests/*.test.ts`, run by node's type stripping, so `src/lib` files they import must stay plain TypeScript: no parameter properties, no extension-less imports): URF round trips (colour, gray, every packet kind, > 256 equal lines) against a decoder written from the format description, plus `raster_to_png.py` on the same output; the PDF writer (xref offsets, read back by pdf.js); layout (paper pixels equal canon_bjl's, rotations, fit inside the printable area); IPP encoding, JFIF dpi, auto-crop.
- `AIRPRINT=1`: ipptool IPP 1.1/2.0/Everywhere, printing URF/PWG documents rendered by macOS's own filters, cancel while printing; scanning over HTTP (stream through a 64 KB ring identical to the direct scan, a kept scan that does not fit, busy, client leaving mid-scan, cancel); an eSCL session (capabilities XML, a 5 x 4 in region compared with the test page crop, one page per job, job state, cancel of a queued job, feeder refused); the web UI's files (gzip, 304), a button scan (SIGUSR1) read while it is scanned and identical to the direct scan, its progress on `/events`; the status screen drawn from the live state (`/dev/oled.pbm`) while printing, after the cancel, while scanning and after the scan (`oled-live-*` in `oled.png`).
- `WEB=1` (`web/tests/e2e.mjs`, playwright-core driving the installed Chrome): upload a PDF and a photo, print 2 pages at 300 dpi and the photo at 600 dpi (the jobs are decoded by `bjl_decode.py`), scan from the page, a button scan that a second browser shows live and saves (and two tabs of one browser save once), Process (rotate, ID card from a file, PDF export, viewer), the phone layout. Screenshots in `host/out/ui-*.png`; no page errors allowed. The CUPS sample files are gzipped on disk (ipptool unpacks them): the test unpacks them first.

What the QEMU self test covers (about 10 minutes):
- dry-run test pages (CRCs), IPP conformance, URF prints whose CRCs must match the host build; the web UI on port 80 (page, gzip asset, 304, `/scan` redirect), `/api/state` and the first `/events` event;
- scans through the emulated scanner: streamed 150 dpi A4 and 300 dpi Letter (ring wraps) byte-identical to the host build; a kept scan refused cleanly;
- debug server: `/info`, `/log`, the live log; OTA: a non-image and a truncated image refused, an update rebooted before it confirmed itself rolled back by the bootloader, an update through `remote.py upload` confirmed; a deliberate crash: reset reason, crash summary in the log with the board's own function names (`panic_cb+0x...`), `/symbols` is the running build's table, core dump decoded by `remote.py crash --symbols` (the board's table: `panic_cb`, `StoreProhibited`) and by `remote.py crash` with the ELF kept in `.pio/elf` (finds `panic_cb`), erased;
- no display on the emulated I2C bus: reported, screen disabled, no `oled` task in `/info`.

QEMU setup: builds are at https://github.com/espressif/qemu/releases (`esp-develop-9.2.2-20260417`, `qemu-xtensa-softmmu-...-aarch64-apple-darwin`). That build only needs `/opt/homebrew/lib` (pixman, libgcrypt, SDL2); older builds also needed Homebrew's `libslirp` (`brew fetch libslirp`, unpack, add its lib dir to `QEMU_LIB_PATH`). macOS strips `DYLD_*` variables before they reach scripts, so the script sets them itself. Host ports forwarded: 18631 (IPP), 18000 (web), 18080 (debug), 12323 (log). A QEMU left running by an aborted run keeps those ports: kill it before the next run.

To try things on the Mac: `cd host && ./airprint_host` (port 8631), then http://localhost:8631/ (the web UI) or the eSCL endpoints; `pkill -USR1 airprint_host` presses the button. `FAKE_SCANNER_KBPS` (0: no delays, default 800) and `SCAN_BUF_KB` (default 7680) vary the emulated USB rate and the buffer size. To try macOS Image Capture against it, announce it: `dns-sd -R "MG2500 Test Scanner" _uscan._tcp local 8631 txtvers=1 vers=2.0 rs=eSCL "ty=Canon MG2500 series" pdl=image/jpeg cs=color is=platen duplex=F UUID=<uuid> adminurl=... representation=...` (use a name that cannot be mistaken for the real printer).

Reference CRC-32s (any change to these must be intentional):

| stream | CRC-32 |
|---|---|
| test page 300 dpi (`DRY RUN` info line) | `ff7b1f0b` |
| test page 600 dpi | `b10887b8` |
| macOS `document-a4.pdf` -> URF 600 dpi, 4 pages | `7e989e74` |
| macOS `onepage-a4.pdf` -> URF 600 dpi | `fa541aca` |
| macOS `onepage-a4.pdf` -> URF 300 dpi | `537df0da` |

Emulated scanner JPEGs (quality 85, test page): 150 dpi A4 158071 bytes, 300 dpi A4 376798, 300 dpi Letter 367685.

## The MG2500 on USB (observed)

```
04a9:176d "Canon" "MG2500 series"
  interface 0 alt 0: class ff/00/ff        scanner (pixma protocol)
    endpoint 0x07 bulk OUT, 0x88 bulk IN, 0x89 interrupt IN, max packet 64
  interface 1 alt 0: class 07/01/02        printer, bidirectional
    endpoint 0x01 bulk OUT, 0x82 bulk IN, max packet 64
IEEE 1284 ID: MFG:Canon;CMD:BJL,BJRaster3,BSCCe,IVEC,IVECPLI;MDL:MG2500 series;
  CLS:PRINTER;DES:Canon MG2500 series;VER:2.050;STA:10;FSI:00;HRI:D;...
port status 0x18 (selected, no error)
```

- The ESP32-S3 USB OTG port is full-speed only (12 Mbit/s, 64-byte bulk packets); the MG2500 falls back to it.
- `usb_printer.c` claims both interfaces at attach and logs the descriptors. One client, one device; print jobs and scans share the `job_active` claim (`claim_device()`), so they exclude each other. The printer's status polling pauses during a scan (`scan_active`).
- USB-OTG VBUS: a spec-compliant printer only appears on the bus when 5 V is on VBUS, so the board's USB-OTG pads must be bridged.

## Printer drivers (`printer_driver.h`, `components/printers/`)

- A driver is a `printer_driver_t`: id, make and model, IEEE 1284 MFG/MDL, USB VID:PID (0 when unknown), colour, whether the device has a pixma scanner, resolutions (the last is the default), papers (the first is the default), margins in 1/100 mm, `model` (the driver's own data); then the job (`job_begin(driver, io, dpi, paper)`, `page_begin(src_w, src_h, bytes_pp)`, `page_line(y, px)`, `page_end`, `job_end`, optional `job_stats`), an optional `test_page(driver, io, dpi, label)` and an optional `status(state, detail, data, st)` that maps the back channel's last status reply into IPP reasons, message and supplies.
- The driver writes through a `printer_io_t`: `write`, `sync(what)` (flush, then wait for the printer's reply to `what`; the platform waits 5 s, 180 s for "EndJob" if the printer answered "StartJob" (else 5 s), and carries on without a reply) and `progress` (test page: yield every 64 lines).
- `airprint.c` takes everything printer-specific from `airprint_config_t.driver`: IPP media, margins, resolutions, colour attributes, the URF string (`printer_driver_urf`, also in the mDNS TXT record), the paper of a job (`printer_driver_paper_for`: the driver's paper closest in height to the first page), the conversion. The host server picks the driver with `PRINTER_DRIVER=<id>`.
- Choice of driver on the board (`print_job_driver()`): when a printer is plugged in, `printer_driver_match` looks for a driver with its USB VID:PID, then one with its IEEE 1284 MFG and MDL (case and a " series" suffix ignored); that driver stays until another printer is plugged in (a printer switched off keeps it). Before any printer, and for an unknown one (logged), `CONFIG_PRINTER_DRIVER`. When the driver changes after startup, `airprint_esp_driver_changed()` updates the IPP make and model and device id, the eSCL make and model and the mDNS records (removed and announced again, so `Scan=T` and `_uscan` follow the new model). Printer-only models without a known USB id (iP2700, iP2800, P200) are matched by name only; their MDL strings are inferred from Canon's naming, not seen.
- Still Canon-specific outside the driver: `usb_printer.c` reassembles back-channel replies as IVEC XML (`</cmd>`) and fills `state`, `detail`, `data` from `GetStatusResponse`; the scanner is Canon's pixma protocol; the web UI's print dialog has A4/Letter at 300/600 dpi with canon_bjl's printable area (`web/src/lib/layout.ts`).
- Adding one: a Canon model whose stream is one of the `canon_bjl` variants is a `CANON_PIXMA(...)` line in `canon_pixma.c` plus its entry in `printers.c`. Another printer: a new source file in `components/printers/`, listed in `printers.c`, `components/printers/CMakeLists.txt` and `PRINTERS` in `host/Makefile`. Try it with `PRINTER_DRIVER=<id> host/airprint_host` (jobs land in `host/out/job-N.prn`); set `.scanner = false` unless the device is a Canon pixma scanner. The board picks it by USB id or model name; `CONFIG_PRINTER_DRIVER` in `sdkconfig.defaults` only sets the default.
- `bjl_host selftest` checks that every Canon driver's test page is byte-identical to the direct `canon_bjl` test page of its model at every resolution; the reference CRCs below go through the driver on the host (AirPrint prints) and in QEMU (dry runs and prints, `canon-mg2500`, the default with no printer).

## Printer protocol (MG2500 series)

- No page description language: Canon BJ raster commands wrapped in IVEC XML. Sources: Gutenprint 5.3.5 `print-canon.c` (the MG2500 series is the "PIXMA MG2400" model there, model 8002400) and Canon's cnijfilter 4.00 (model 423), which uses the same IVEC operations.
- Job: `StartJob` XML, `ModeShift` XML. Then per page: `ESC [K` reset (first page only), page setup (`ESC (b (q (d (t (c (p (P (T (l (v`), multiraster mode (`ESC (I`, `(J` 8 lines per block, `(L` "CMYK"), and `ESC (F` blocks of PackBits lines, each line terminated by `0x80`, one block per ink per 8 lines. A page ends with FF and `ESC (b 0`. The job ends with `ESC @` and the `EndJob` XML.
- Modes (Gutenprint's MG2400 table):
  - `600x600dpi`: C/M 2 bits per pixel with 3 levels, Y/K 1 bit
  - `300x300dpi`: CMYK all 1 bit
- Paper: A4 (`ESC (P` size `0x03`, 4961×7016 in 1/600") and Letter (`0x0d`, 5100×6600). Borders are 10/10/9/15 pt (left/right/top/bottom).
- Our streams are byte-identical to Gutenprint's, except Gutenprint drops a page's last 8 lines when the height is a multiple of 8 (`canon_write_multiraster` never flushes that block).
- Other models (`bjl_model_t` in `canon_bjl.h`, found by rendering every Canon family in Gutenprint 5.3.5 and comparing it with the MG2500's stream): these send the same XML, modes, inks and raster blocks, and differ only in the page setup. Gutenprint's caps behind each difference: `ESC_P_len`, the `ESC (P` tray byte (`0xff` for these models), `ESC_l_len`, `CANON_CAP_v`, `CANON_CAP_w` (`ESC (w 00`, first page only) and the `control_cmdlist` (an `ESC [K 00 1f` + `BJLSTART\nControlMode=Common\n<cmd>\nBJLEND\n` block before the first reset).

  | variant | `ESC (P` | `ESC (l` | `(v` | `(w` | BJL | series |
  |---|---|---|---|---|---|---|
  | MG2400 | 9 bytes, last `00` | 3 | yes | | | MG2400, MG2500, P200 |
  | MG2900 | 9, last `ff` | 2 | yes | | | MG2900, MG3000, E470, E460 |
  | iP2800 | 9, last `ff` | 3 | yes | | | iP2800 |
  | E3100 | 9, last `ff` | 2 | yes | yes | | E3100, TS3100 |
  | MP230 | 9, last `00` | 3 | | | | MP230 |
  | iP2700 | 6 | 3 | | | `SetSilent=OFF` | iP2700, MP250, MP270, MP280, MP490, MP493, MP495, MX340, MX350, MX360, MX410, MX420 |

  Only the MG2500 was tried on paper. Whether the older ones (iP2700 variant, 2010) answer the IVEC status requests is unknown. Next candidates (2-bit black at 600 dpi, otherwise header bytes): MX370/430, MX390/450, MX470, MX510, MX520, MX530, E500, E510, E560, E600, E610, MG3500.
- Back channel: when read, the printer answers with about 1 KB of `GetStatusResponse` XML (status, `status_detail` such as `MarkerSupplyAttention`, Canon fields such as `CIR:CL=000,BK=UK` for ink), e.g. `idle (MarkerSupplyAttention) BST:04;...;CTK:CL,LOW,/,BK,SETZ; CIR:CL=000,BK=UK;...`. Poll it at most every 2 s when idle and every 250 ms during a job, and reassemble replies from the 512-byte reads. Like Canon's driver, we wait up to 5 s for the `StartJob`/`ModeShift` replies and up to 180 s for `EndJob` (the page is done), and carry on if a reply never comes.
- Cancel: stop at a line boundary, finish the page (eject) and end the job. If the printer stops accepting data, after 8 s abort the transfer and send the printer-class SOFT_RESET.

## Scanner protocol (MG2500 series)

Verified on the real scanner (2026-10-03): the first scan worked unchanged.

- Source: SANE's pixma backend, `backend/pixma/pixma_mp150.c` (sane-backends master). The MG2500 (`MG2500_PID 0x176d`) is a "generation 5" flatbed there: CIS sensor, `DEVICE("Canon PIXMA MG2500 Series", ..., 0, 600, 0, 0, 638, 877, PIXMA_CAP_CIS)`: 75-600 dpi (75 x 2^n), 638 x 877 units of 1/75 in (8.5 x 11.69 in), no ADF. SANE uses interface 0.
- The other all-in-ones with a driver (MG2400, MG2900, MG3000, E470, E460, E3100, TS3100, MP230: generation 5; MP250, MP270, MP280, MP490, MP493, MP495, MX340, MX350, MX360, MX410, MX420: generation 4) take the same path in SANE for a flatbed scan up to 600 dpi: the pixel reordering of generation 4 only applies above 600 dpi, and the rest that differs is the ADF. Some of them go to 1200 dpi; we stop at 600. Untested.
- Command: u16be code, 10 zeros, u32be payload length (+ expected reply data length) at offset 12, payload whose last byte makes its sum 0 (mod 256). Reply: u16be status (`0x0606` ok, `0x1414` busy (byte 3 = 0x21), `0x1515` failed / canceled), 6 zeros, data whose last byte makes its sum 0. A failed command may answer with the bare 8-byte header. XML commands (IVEC, servicetype `scan`) go raw on the same endpoints; the reply contains `<ivec:response>OK</ivec:response>`.
- Commands: `0xdb20` start session, `0xee20` gamma, `0xd820` scan parameters, `0xd920` start scan, `0xda20` status (8 bytes), `0xd420` read image, `0xef20` abort session, `0xff20` error info (16 bytes).
- Scan sequence:
  1. XML `StartJob` (jobID 00000001, bidi 1) and `VendorCmd/ModeShift` (ijmode 1).
  2. Start session; while busy retry every second up to 10 times; if still busy or timing out, drain bulk IN, abort session, wait 500 ms, retry once.
  3. Gamma table three times: payload 2056 bytes, `[0] = 0x10`, u16be `0x0804` at 2, then 1024 x u16le of `65535 * (i/1023)^(1/2.2)`.
  4. Parameters, 0x38 bytes: `[0]=1` (flatbed), `[1]=1`, `[2]=1`, `[5]` calibrate, u16be dpi `| 0x8000` at 8 and 0xa (x = y), u32be x - xs at 0xc (xs = x mod 32), y at 0x10, raw width `ALIGN(w + xs, 32)` at 0x14, height at 0x18, `[0x1c]=0x08` colour, `[0x1d]=24` bpp, `[0x1f]=1`, `[0x20]=0xff`, `[0x21]=0x81` (0x83 + `[3]=1` would be the scanner's own JPEG, which SANE only uses for ADF models), `[0x23]=2`, `[0x24]=1`, `[0x30]=1`.
  5. Start scan; poll `0xda20` until byte 0 bit 0 or 1 is set. Between polls, wait up to 1 s for interrupt IN, or sleep when the interface has no supported interrupt endpoint. The readiness loop has a 120 s budget before starting a new poll. Wait 1 s before image reads.
  6. Read image: command `0xd420` with u32be `512 KB + 8` at 12 (`32 + 8` once flags had 0x20). Reply: 8-byte header, flags at 8 (0x08 end of scan, 0x10 no more paper, 0x20 no more data), u32be length at 12, then raw data. Repeat until `flags & 0x28 == 0x28`. Length 0 = not ready: sleep 10 ms. A failed block: read error info, stop.
  7. Always: abort session, then XML `EndJob`. Otherwise the scanner reports `PCScanning` and may need a power cycle. (SANE skips `EndJob` when `ModeShift` fails; we send it whenever `StartJob` succeeded.)
- Image data: 8-bit RGB lines of the raw width (padded to 32 pixels), not aligned to blocks; we assemble lines and crop `xs` on the left. No pixel reordering at 600 dpi on generation 5.
- Transfers: we read blocks in 8128-byte pieces (`PIXMA_READ_CHUNK`, 127 full-speed 64-byte packets on the ESP32-S3), so nothing block-sized is held. Timeouts as SANE: 1 s per transfer, 8 tries for a reply. Zero-length packets after replies that are a multiple of 64 bytes are skipped (whether the MG2500 sends them is unknown; harmless either way). IN transfers are rounded up to the max packet size (an ESP-IDF requirement); a read never asks for more than the reply has left except at its end.
- Calibration on every scan (`scanimage` reopens the device each run, so SANE's "once" default means every scan).
- Measured: 150 dpi A4 takes 15.2 s, about 6 s of it warm-up and calibration; 394 KB of JPEG for a printed A4 document; 2 s of encoding.
- Since `0.3.5-pixma-scan`, the Canon USB path optionally reads the scanner interface's interrupt IN endpoint (`0x89` on MG2500). As in SANE, an event with byte 9 bit 1 set triggers legacy status command `0xf320`; no physical button action is performed. A timed-out interrupt IN read leaves the transfer queued; detach flushes and reaps it. Brother does not use this endpoint path.
- Logs mark XML handshake, session, calibration, first image row and cleanup. Continuous zero-length image packets are rejected, and the block loop stops after 30 s with no line progress (checked between blocks). Host tests exercise event-gated calibration, a missing event, short status, empty image blocks and zero-length tails, including a healthy next scan. These tests are not a hardware USB trace. The ESP-IDF bulk pipe can still stall inside endpoint halt; the log prints the endpoint just before calling it so this failure can be distinguished on the board.
- Local MG2580S hardware, 2026-11-27 (`0.3.5-pixma-scan`, app-only serial update): first stream failed on bulk OUT `0x07` during `StartJob` (USB transfer status 1). Power-cycling the printer left it unrecognized until the USB cable was reinserted. After replug, the next stream completed the write and failed on bulk IN `0x88` while waiting for the `StartJob` reply, also status 1 (`USB_TRANSFER_STATUS_ERROR`). Both attempts ended with zero image lines and no kept scan. This does not yet test `ModeShift`, calibration interrupts or image reads on this printer. The printer returned to idle after each failed job. The user then confirmed a direct PC scan worked.
- `0.3.6-usb-scan` reopens the scanner host pipe on `USB_TRANSFER_STATUS_ERROR` without automatically replaying a transfer, and defers opening a new USB device if the old one has a pending disconnect. This addresses repeat failures on a halted pipe and a dropped reconnect event, not the cause of the initial transaction error. The shorter image URB is independent of failures during `StartJob`.
- Local `0.3.6` hardware stream (2026-11-27): only the JPEG header (607 bytes), 0/1754 lines, no EOI. The same ID still reported scanning at 501.3 s despite an acknowledged cancel. No UART trace for this request: its endpoint and stage were not established. In USB component 1.6.1 the live DWC pipe HALT can wait without a deadline; `scan_xfer` used to call it synchronously after its software timeout. This is a candidate, not a hardware stack trace.
- `0.3.7-scan-recovery`: a timed-out scanner bulk IN retains the exact URB for subsequent identical reads; no duplicate submit. A pending OUT, change of request, or job end with unresolved DMA quarantines the device until unplug. On DEV_GONE the pinned USB host stack flushes endpoints before announcing removal; client teardown waits nonblockingly for completion before freeing buffers/handles. Never clear quarantine on a late callback alone. A pending interrupt alone is not a fault. Canon phase and last endpoint are visible via `/scan/status` and the Scanner UI; a primary failure is latched before protocol cleanup. QEMU-only `/test/scan-no-start-reply` exercises terminal timeout/cancel, preservation of the failing stage/endpoint, no retained partial JPEG and the next successful scan. QEMU has no OTG controller; physical recovery after disconnect still needs an authorized test.
- Local MG2580S, 2026-11-27, `0.3.7-scan-recovery`: app-only serial flash to ota_0 verified, boot valid, original Wi-Fi retained. One A4/150 dpi web stream: first StartJob bulk OUT (0x07, 288 bytes) completed with USB transfer status 1. Pipe reopened, job promptly reached `failed` / `StartJob` / `usb_ep:7` / `I/O error` with `reconnect_usb:false` and scanner still present. No reply, ModeShift, calibration or image transfer was tested. HTTP 200 then incomplete chunked stream (607-byte JPEG header, no EOI, 0/1754 lines); no image retained, no retry. This first attempt was a returned USB error, not a missing callback.
- Follow-up on the same 0.3.7 board (2026-11-27): after printer power-cycle USB was initially absent, subsequently present again. A single A4/150 dpi stream (job 987427be-2) hit the StartJob bulk OUT 0x07 software deadline with the transfer still pending. The real worker exited in 1.0 s, 0/1754 lines, 607-byte header only, no EOI or kept image; `reconnect_usb:true` and `scanner:false`. This verifies the deadline and quarantine on hardware, not release after the next physical disconnect or the cause of the original USB failure. No automatic retry.

## JPEG encoder (`jpeg_enc.c`)

- Baseline, YCbCr 4:2:0, standard Annex K tables, libjpeg's quality scaling, JFIF with the dpi. Lines are converted as they arrive: Y into a 16-row strip, Cb/Cr averaged over 2x2 into 8-row strips; each full strip is one row of 16x16 MCUs and is encoded at once. Memory: 1.5 bytes per pixel of width x 16 rows plus small tables.
- Integer only (libjpeg's `jpeg_fdct_islow`, fixed-point colour conversion, 2^18 reciprocals for quantisation), so the output is byte-identical on the host, in QEMU and on the board. Coefficients clamped to the baseline range.
- `jpeg_enc_finish` pads missing lines with white: the header carries the height, so a stream always ends as a complete image.
- Quality on the test page: PSNR 40-47 dB (limited by 4:2:0 on sharp colour edges); about 2 s of CPU for a 150 dpi A4 page on the board.

## Scanning (`scan_service.c`)

- Pipeline: scanner lines -> crop -> `jpeg_enc` (quality 85) -> shared buffer -> HTTP. Colour only (a design decision: no grayscale).
- Every scan has an id, `<boot>-<n>` (`boot` from `esp_random()`), and a source: `web` (kept, from the web UI), `stream`, `button`, `escl`.
- One scan thread at a time (8 KB stack, about 3 KB used). The connection that streams is the ring's consumer; the thread waits for it before giving the buffer back. Statuses: idle, scanning, done, failed, canceled.
- Shared buffer (`shared_buf.c`): all PSRAM but 512 KB, allocated at boot (7.5 MB on the board). Users take turns (scan, dev print capture); whoever wrote it last owns the content until the next user takes it; readers block writers.
- Stream mode (`GET /scan/stream.jpg?dpi=150|300|600&paper=a4|letter`): the buffer is a ring between the scan thread and the connection. Usually the whole JPEG fits. A client that falls behind pauses the scan (the scanner waits); one that stops reading for 60 s cancels it (and the connection's 30 s send timeout ends it); one that disconnects cancels it at once. A stream always ends with a complete JPEG (missing lines white), unless nobody reads it any more.
- Last ("kept") mode (`POST /scan/last?dpi=75|150|300|600&paper=...`, 150 dpi by default; answers `{"ok":true,"id":...}`): kept whole for `GET /scan/last.jpg` until the buffer's next user. A JPEG that does not fit fails the scan (300 dpi A4 documents are a few hundred KB to a few MB, so the web UI keeps scans up to 300 dpi and streams 600 dpi).
- A kept scan can be read while it is scanned: `GET /scan/last.jpg?id=<id>&from=<offset>` returns what was encoded so far from the offset (possibly nothing), with `X-Scan-State: scanning|done|...`; the bytes before `wpos` never change in this mode. The thread keeps the buffer until such readers are done (`S.readers`). `id` not kept -> 404. This is how every browser shows a scan someone else (or the button) started.
- The button (`scan_service_start_button`, from `main.c`): a kept A4 scan at 150 dpi (the user's choice; the web UI also defaults to A4 150 dpi).
- `GET /scan/status` (JSON: scanner, state, mode, id, source, dpi, paper, width, height, lines, bytes, elapsed, recent, error, last, last_id, last_paper, last_dpi, button) is also the `scan` member of the `/events` snapshot. `recent` = ended less than 10 minutes ago (a flag, not an age, so the snapshot does not change every second). `POST /scan/cancel` stops at the next block. A second scan gets 409; a scan while printing gets 503, and print jobs get `server-error-busy` while scanning. Holding BOOT 2 s also cancels a scan. `GET /scan` redirects to `/#/scanner` (the old page is gone).
- Areas: the service scans any `{dpi, x, y, w, h}` (pixels at that dpi); presets in 1/600 in: A4 4961x7016, Letter 5100x6600, and `card` 2400x1700 (4 x 2.83 in from the corner of the glass, room for an 85.6 x 54 mm card: a 300 dpi card scan is about 3 MB of raw RGB instead of 26 MB).

## eSCL / AirScan

- Same server (ports 80 and 631) under `/eSCL`; mDNS `_uscan._tcp` on port 80 with `txtvers=1 vers=2.0 rs=eSCL ty=... note= pdl=image/jpeg cs=color is=platen duplex=F UUID=<printer UUID> adminurl representation=/icon.png`. The IPP record says `Scan=T`. The instance name is `PRINTER_NAME`.
- `GET /eSCL/ScannerCapabilities`: version 2.0, make and model, UUID, admin and icon URIs, platen 16..2552 x 16..3508 (1/300 in), one setting profile (RGB24, RGB, discrete 75/150/300/600, `image/jpeg` as DocumentFormat and DocumentFormatExt), intents Document, TextAndGraphic, Photo, Preview, MaxOptical 600.
- `GET /eSCL/ScannerStatus`: `Idle`, `Processing` (a scan runs) or `Stopped` (no scanner), plus the last 4 jobs (state Pending, Processing, Completed, Canceled, Aborted; reason JobQueued, JobScanning, JobCompletedSuccessfully, JobCanceledByUser, AbortedBySystem).
- `POST /eSCL/ScanJobs` (scan settings XML, read with `airprint_http_read_body`): InputSource other than Platen -> 409; region units other than ThreeHundredthsOfInches -> 409; the resolution becomes the lowest native one at least the requested one; the region is converted to pixels and clipped; ColorMode and format are ignored (always RGB24 JPEG). Answers 201 with `Location: /eSCL/ScanJobs/<id>` (a path, as AirSane). 503 when no scanner or a scan runs.
- `GET .../NextDocument`: starts the scan and streams the JPEG chunked while it is scanned (as AirSane does; macOS accepts it). The next request for the job is 404 (one page per platen job). 503 if the device is busy.
- `GET .../ScanImageInfo` (actual width, height, bytes per line); `DELETE /eSCL/ScanJobs/<id>` cancels (queued: canceled at once; running: the scan stops and the stream ends).
- macOS seen on the real Mac (macOS 26.3, AirScanScanner 63.2): capabilities and icon once, `ScannerStatus` every 3 s while a session is open, then `POST ScanJobs` (`TextAndGraphic`, A4 region 2480 x 3508 with `pwg:MustHonor="true"`, `image/jpeg`, Platen, RGB24, the chosen dpi), `NextDocument`, and a `DELETE` of the finished job. Canceling in Image Capture sends `DELETE` mid-stream. Verified end to end: on the host server through Image Capture, and on the board (150 dpi A4 in 15 s).
- References: AirSane (https://github.com/SimulPiscator/AirSane, works with macOS; its NextDocument is chunked, Location a path, macOS needs power-of-two icon sizes and may need IPv6), sane-airscan.
- Debugging macOS: the driver is `/System/Library/Image Capture/Devices/AirScanScanner.app`; its log messages are `<private>`. The most useful tool was a logging proxy between macOS and the server (see the session history: a 30-line Python TCP proxy on another port, announced with `dns-sd -R`). A scripted ImageCaptureCore client (`ICDeviceBrowser`, `requestScan`) found the scanner and read the capabilities but never got the driver to `POST` (it polled status forever) and crashed in `requestSelect`: test with Image Capture itself. In zsh, `log` is a builtin (use `/usr/bin/log stream --process AirScanScanner`).

## Web UI (`web/`)

- Svelte 5 (runes) + TypeScript, built by Vite into `web/dist`, packed into the firmware by `tools/gen_web.py` (each file gzipped, about 590 KB in all; the firmware is 1.67 MB of the 4 MB slot) and served by `components/webui` with `Content-Encoding: gzip`, an ETag (304 on `If-None-Match`) and `immutable` caching for the hashed `/assets/` files. The app (51 KB gzipped) loads pdf.js (156 KB + the worker, 1.3 MB raw, legacy build for older Safari) only when a PDF is opened. It works with no internet access. Without Node.js and without `web/dist`, the table is empty and the server shows its plain status page at `/`.
- Layout (0.3.9-workbench): `/` and `#/` open the Chinese workbench at all widths. Desktop sidebar and mobile back links preserve the four existing hash routes. The home cards navigate only; bridge reachability, USB connection, scanner discovery and quarantine are distinct. A stale snapshot must not imply a currently attached printer. Light and dark themes.
- Live state: `EventSource('/events')`. The server keeps one JSON snapshot (`{"printer":..., "scan":...}`, built every second by `events.c` from `airprint_status_json` and `scan_service_status_json`) and sends it when it differs from the last one; a keep-alive comment every 15 s. The listener's socket is handed over (`airprint_http_detach`) to one hub thread, so it uses neither a connection slot nor a thread; at most 4 listeners (the oldest is dropped), a listener whose send buffer is full is dropped, and EventSource reconnects (`retry: 2000`). Server-Sent Events rather than WebSockets: the data only flows to the browser (commands are plain requests), and it reuses the HTTP server (no SHA-1 handshake, no framing). The printer status inside costs a USB control transfer, so it is cached for 2 s.
- Files: IndexedDB (`printer-web`, stores `files` and `kv`) in each browser, nothing on the device. Each file keeps its blob, a JPEG thumbnail, its pages (PDF), pixel size and dpi (JFIF / PNG pHYs, below 75 means unknown). The tab groups files by day (local date of `created`, newest first: Today, Yesterday, "Mon, 28 Sep"); Select mode numbers files in the order they are picked (a day's check picks the whole day) for Delete or Save as PDF: every page of the picked files, in that order, through the Process export at their own size ("as cropped", 200 dpi; PDF pages are rasterized).
- Scans reach Files: every open page follows a kept scan as it grows (polling `last.jpg?from=` every 1.2 s), shows it, and saves it as `scan-<id>` with `add()`, which fails for a second tab of the same browser (`ConstraintError`); saved ids are remembered in `kv.importedScans`, so a deleted scan does not come back. A page opened later saves a kept scan only if it is `recent`. 600 dpi scans are streamed to the asking page.
- Printing: the browser renders the pages and sends URF over IPP to `/ipp/print` (port 80), so the device only sees what AirPrint clients send. A page is drawn in bands of about 2.5 Mpx (phones cap a canvas near 16 Mpx; A4 at 600 dpi is 35 Mpx): pdf.js renders each band with a translation, images are drawn with `drawImage`; bands outside the content are white without drawing. `urf.ts` compresses the lines (line repeats, runs, literals, "rest is white"); pages are kept as Blobs, copies reuse them. The request goes through `XMLHttpRequest` for upload progress (streamed request bodies need HTTP/2 in browsers), whose pace is the printer's since the server prints while it receives; the response comes when the job is done. Sizes seen: the 2 first pages of `document-a4.pdf` at 300 dpi 7.1 MB, a 512 x 768 photo on A4 at 600 dpi 10 MB. Options: copies, page ranges, A4/Letter, fit (inside the printable area) / fill / actual size (a scan of a full page lands where the original was: a copy), orientation (auto turns landscape content a quarter counter-clockwise), colour or gray (sgray), 600 or 300 dpi. Scans default to actual size, everything else to fit.
- Process: a workspace (`kv.workspace`) of items: a page (file, page, rotation, crop normalized in the rotated page) or an ID card (front and back crops, landscape or portrait). The crop editor locks the card's shape and has an auto-detect (`autocrop.ts`: the box of pixels that differ from the border's median, ignoring specks). ID card: "Scan front/back" makes a `card` scan and crops around the card; both go on one A4/Letter sheet at 85.6 x 54 mm, in the upper and lower halves. Export: each sheet is rendered at 150/200/300 dpi, JPEG-encoded and written by `pdfwriter.ts` (pages of DCTDecode images); page size A4, Letter (landscape pages get landscape sheets; real size when known and it fits, else as large as fits) or "as cropped".
- http:// on the LAN is not a secure context: no `crypto.randomUUID`, Web Locks, service workers or clipboard writes. IndexedDB, Blob URLs, workers and EventSource work.

## AirPrint / IPP and the HTTP server

- One server (`airprint.c`), two listening ports: 631 for IPP (and the pages), 80 for browsers (`web_port`; the mDNS `adminurl` points there). Port 80 also accepts IPP.
- Routing: POST to `/` or `/ipp*` is IPP; other POST and DELETE requests go to the `http_handler` hook (which may read the body with `airprint_http_read_body`; the rest is drained after it), GET/HEAD go to the hook first and then to the built-in pages (`/`, `/icon.png`). Response helpers: `airprint_http_send(_ex)` (extra headers such as `Location`), chunked `airprint_http_stream_begin/write/end` (30 s send timeout; plain close-delimited for HTTP/1.0), `airprint_http_host`, `airprint_http_if_none_match`, `airprint_http_detach` (the socket is the caller's from then on; the connection slot is freed). The platforms chain the hooks: `scan_service_http || events_http || webui_http`.
- mDNS: `_ipp._tcp` on port 631 with the `_universal` subtype (needed by iOS) and `_print` (IPP Everywhere). The TXT record follows Bonjour Printing, with `URF=V1.4,CP1,W8,SRGB24,RS300-600,MT1,PQ3-4-5`, `air=none`, `Scan=T`. Plus `_uscan._tcp` (eSCL). `CONFIG_MDNS_MAX_SERVICES=4`.
- Operations: Print-Job, Validate-Job, Create-Job, Send-Document, Cancel-Job, Cancel-My-Jobs, Close-Job, Get-Job-Attributes, Get-Jobs, Get-Printer-Attributes, Identify-Printer (flashes the LED blue).
- Formats: `image/urf` and `image/pwg-raster` (8-bit sRGB or sgray, 300/600 dpi, sniffed for `application/octet-stream`). The page's dpi picks the printer mode, and its height picks the paper (under 11.35 in means Letter). `application/pdf` is rendered on the device (`components/pdf`: FreeType for embedded font programs, baseline JPEG for DCTDecode images) and is advertised in `document-format-supported` and the mDNS `pdl` only when PSRAM is present.
- PDF: the document is spooled in PSRAM (at most `pdf_spool_bytes`, 2 MB) before the printer is claimed, then rendered page by page on a thread of its own (64 KB stack) at the driver's default dpi; the interpreter yields and honours a cancel through `pdf_sink_t.tick`. A body over the limit is answered with HTTP 413 and the connection is closed, like cupsd. What the reader cannot do (encrypted documents, progressive JPEG, JPX/CCITTFax/JBIG2, shadings, ExtGState, standard 14 fonts without embedded outlines, a page over the display list budget) fails the job with an explicit status: a page is never printed with content missing.
- The shared PSRAM buffer (`components/scanner/shared_buf.c`) is allocated when a job takes it and freed when it holds nothing, so a scan and a PDF print never hold it at the same time; a PDF job drops a scan that is only kept for download first (`free_memory`).
- Pipeline: socket -> raster decoder (one line at a time) -> `bjl_render` (crop to the printable area, sRGB -> CMYK with full black generation `C = (c-k)/(1-k)`, dot gain curve, ordered dither) -> `canon_bjl` -> `job_write` hook. One job at a time; a second one gets `server-error-busy`.
- iOS flow seen on hardware: Validate-Job, Create-Job, then Send-Document with URF at 600 dpi colour. No IPPS was needed.
- HTTP: keep-alive, chunked bodies, `Expect: 100-continue`. Unread document data is always drained before replying: closing early resets the connection, the client loses the response, and libcups retries the whole job.
- iOS keeps several keep-alive connections open while it watches a job, so the limit is 8 connections with a 15 s idle timeout. Refusals are logged.
- Status mapping: `MarkerSupplyAttention` becomes `marker-supply-low-warning`. The `CIR` field gives ink levels (`UK` means unknown). The port status "paper empty" bit becomes `media-empty-error` (not checked while scanning). The names used for jam and cover open are guesses (never seen on hardware). While scanning, the printer state is "processing" with the message "Scanning".
- Conformance (ipptool): IPP 1.1 and 2.0 pass everything, and IPP Everywhere passes all but `image/jpeg`. Results are the same on the host, in QEMU and on the board.

## Debug mode (`MODE=debug`)

For a board left at the printer without a USB cable: normal printing and scanning, plus (`src/debug.c`, driven by `tools/remote.py`):

- HTTP server (`esp_http_server`, port 8080, 3 sockets, 12 URI handlers; the default of 8 is too few): `GET /` (help), `/info`, `/log`, `POST /ota`, `/reboot`, `GET /coredump`, `POST /coredump/erase`, `GET /symbols`, `POST /loglevel?tag=&level=`, `POST /panic`. Live log on TCP 2323 (one client at a time; `nc <host> 2323`).
- Log: `esp_log_set_vprintf` copies every line (cut at 255 chars) into a 64 KB PSRAM ring (started first thing in `app_main`). The last 3 KB also go to RTC memory (`RTC_NOINIT_ATTR`, survives panics, watchdogs and software resets, not power loss) and open the next boot's log as "end of the previous boot's log", followed by the reset reason. A PSRAM noinit segment is not possible: it conflicts with `SPIRAM_IGNORE_NOTFOUND`, which QEMU needs.
- Crashes: ELF core dump to the `coredump` partition (128 KB at 0x820000; `COREDUMP_CAPTURE_DRAM` does not fit: it adds the whole internal heap, and the write fails with "Not enough space". Variables worth having are `COREDUMP_DRAM_ATTR` instead: the scan service's state `S`); the next boot logs the crashed task, PC and backtrace, each frame named from the symbol table of the build that crashed (either slot). `remote.py crash` downloads the dump; with the build's ELF (`--elf`, else `.pio/elf/<sha>.elf`, else the last build if it is the same) it decodes it with `esp_coredump` (PlatformIO's Python) and `xtensa-esp32s3-elf-gdb` (found in `~/.espressif/tools`), saves the core as `<dump>.core.elf` and prints the scan state `S` with gdb; without it (or with `--symbols`) it reads the dump itself (exception cause, EXCVADDR, every task's backtrace, unwound through the windowed ABI's base save areas as `esp_backtrace` does) and names the frames with the board's `/symbols?sha=<dump's build>`. `--file dump.bin --table firmware.bin` works offline. `remote.py panic` crashes on purpose (null write in a timer callback).
- Symbol table (`tools/gen_symbols.py`, `src/symtab.c`): after every build, the function names (IRAM, flash, RTC, and the ROM's from the linker scripts; C++ demangled without parameters) are appended to `firmware.bin` after the ESP image (header, segments, checksum padding, SHA-256), so the image is unchanged and the bootloader and `esp_ota_end` ignore the table; USB flashing and OTA both carry it, each slot keeps its own build's. About 6700 functions, 181 KB (sorted u32 addresses, u16 sizes, names), CRC-32 and the ELF SHA-256 in its header; the firmware takes it only if that SHA is its slot's. Names only: no line numbers, inlined functions show as their caller. `GET /symbols[?sha=]` serves it. `gen_symbols.py check` (in `run_tests.sh`) looks up every function of the ELF in the table.
- Cache errors (EXCCAUSE 64 + 7): an illegal access to flash or PSRAM (an unmapped address: MMU entry fault, or a write to flash). ESP-IDF routes that interrupt to both cores, so the crashed task may be a bystander that happened to run on the core that took it: look at what the other running task was doing.
- OTA: `POST /ota` with `firmware.bin` (the image is checked: ESP32-S3, project name, then `esp_ota_end` validation), refused while printing or scanning (409), written to the other slot, then a restart 1 s after the reply. Rollback (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`): a new image stays "pending" until `debug_ota_confirm` sees Wi-Fi and network services healthy for 20 s, also requiring the debug server in debug mode; any reset before that, or 180 s without, brings back the previous image. The rollback bootloader marks the image it first boots (USB-flashed) valid.
- `/info`: version, `elf_sha256` (first 8 bytes of the image's ELF SHA-256, formatted from `app_elf_sha256`; `esp_app_get_elf_sha256` is limited to 9 chars by `CONFIG_APP_RETRIEVE_LEN_ELF_SHA`), mode, partition, OTA state, next slot, uptime, `boot_id` (random per boot), reset reason, internal and PSRAM heap, RSSI, core dump, task list with stack high-water marks.
- `remote.py upload`: reads the ELF SHA from the image (offset 32 + 144), uploads, waits for a new `boot_id` (uptime comparisons failed in QEMU), then for `ota_state valid`; reports a rollback if the old build comes back. `REMOTE_HTTP_PORT` / `REMOTE_LOG_PORT` redirect it (QEMU tests). An OTA of the 1 MB image takes about 11 s; the whole `pio run -t ota` with the confirmation about 45 s.
- Legacy debug endpoints have no authentication: anyone on that network can update firmware in MODE=debug. Normal builds use the separate, physically authorized `/update` path above. Do not enable debug merely for OTA.
- The bootloader and the partition table only change with a USB flash.

## Status screen (`oled.c`, `components/oled`)

- Optional 128x64 I2C OLED: SCL GPIO41, SDA GPIO42 (Kconfig `OLED_*`; GPIO 39-42 are the pad JTAG pins, unused while JTAG goes over USB), 400 kHz, internal pull-ups on top of the module's. SSD1306 by default, `CONFIG_OLED_SH1106` for 1.3" modules (column offset 2), `OLED_FLIP` for a module mounted upside down. Address 0x3C, else 0x3D.
- A task (4 KB stack, priority 2) gathers the state every 250 ms (`airprint_get_activity`: the cached printer status and the running or last job with the page's progress; `scan_service_get_info`; WiFi IP and RSSI), draws it with `oled_ui_render` and sends only the 128-byte pages that changed (page addressing on both controllers).
- Priority on screen: a scan, a print job, the local test page, a result (printed / scanned / canceled / failed) for 60 s, no printer, a printer problem (paper, jam, cover, ink) as the headline, else READY with the message and ink bars.
- The bus is probed at boot (0x3C then 0x3D, 3 tries 50 ms apart). No display: logged, the I2C bus deleted (GPIO41/42 released) and no task started, so a screen plugged in later needs a reboot. A display found at boot that stops answering (a failed transfer) is probed again every 5 s.
- Sleep (burn-in): off after `OLED_SLEEP_MIN` (10) minutes with the same picture (the WiFi bars don't count); any change or a button press turns it on. `oled_wake()` (at press-down) returns true when the screen was asleep: that press is swallowed (no scan, double press or cancel), so a press on a dark screen never starts anything. Without a display it returns false and the buttons work as usual.

## Buttons (`main.c`)

- All active low with the internal pull-up, polled every 10 ms, 30 ms debounce. BOOT (GPIO0) and `PRINT_BUTTON2_GPIO` (GPIO4) are ORed into one button: press = kept A4 150 dpi scan, double press (400 ms) = test page, hold 2 s = cancel the running print or scan.
- `USER_BUTTON_GPIO` (GPIO5): debounced, wakes the screen, then calls `on_user_button()`, which only logs. Deliberately unassigned, for forks to give it a feature. -1 disables either extra button.
- GPIO4/5: no strapping, PSRAM, flash or other use (the parked SD card plan uses 9-14).
- On the board the display answers at 0x3C; the picture is not yet confirmed by eye.

## Dev mode (`MODE=dev`)

`airprint_esp.c` swaps the printer hooks for a fake printer: always ready, jobs converted and checksummed, the printer data kept in the shared buffer (if it fits) and served at `http://<host>/dev/last-job.prn` (decode with `tools/bjl_decode.py --png`). Scans come from `fake_scanner` at about USB speed (800 KB/s). The USB host still runs.

## Performance and memory (ESP32-S3 @ 240 MHz)

- Printing an A4 page: 300 dpi about 2.2 s, 600 dpi about 8 s (text) or 9 s (photo). The MG2500 needs 7.5 s or more per page. Each job logs its time split (network / output / render / decode) and the CPU cycles per render stage.
- What mattered for printing, in order:
  1. Pass white lines as `NULL` from the decoder and fill runs in bulk.
  2. A tight white-skipping loop, with the CMYK conversion `noinline`. At `-O2` GCC hoisted the conversion above the white test and spilled registers, costing about 50 cycles per white pixel.
  3. Skip dithering inks that have no coverage, skip all-zero groups of 8 pixels, and dither only the inked span.
  4. `-O2` (ESP-IDF defaults to `-Og`), IRAM for hot functions (`BJL_HOT`), 32 KB instruction / 64 KB data caches, QIO flash. Small gains each.
- Scanning: 150 dpi A4 in 15 s; higher resolutions are limited by full-speed USB (raw RGB: 300 dpi A4 is 26 MB, roughly 0.5-1 MB/s expected); the encoder costs about 2 s per 150 dpi page.
- Memory on the board (debug mode, printer attached, idle): internal 92 KB free (48 KB largest block), PSRAM 573 KB free after the 7.5 MB shared buffer. Per-line print buffers come from internal RAM (`BJL_MALLOC_FAST`), Canon block buffers from PSRAM (`BJL_MALLOC_BULK`). The lowest free internal RAM seen during a 600 dpi job is about 67 KB. These historical measurements predate the current stack policy. Use the scan, connection and flash stack rules in Verification harness above.
- The print conversion loop and the scan thread yield every 64 lines (`vTaskDelay(1)`). Without that, the task watchdog fires.

## Gotchas

- QEMU cannot emulate octal PSRAM; `CONFIG_SPIRAM_IGNORE_NOTFOUND=y` lets the firmware boot without it. So in QEMU everything is internal RAM: its scan buffer is 48 KB (176 KB starved the emulated Ethernet during the 600 dpi print test: "no mem for receive buffer"), and a kept 150 dpi scan does not fit there.
- QEMU does not emulate the quad I/O read command: with QIO, direct flash reads (`esp_partition_read`: OTA image check, core dump) return garbage while mmap reads work. The qemu env builds with DIO (`sdkconfig.defaults.qemu`); the board keeps QIO.
- PlatformIO's `board_build.flash_mode` only affects the uploader. QIO is set by `CONFIG_ESPTOOLPY_FLASHMODE_QIO` (the header still reads "dio", which is expected on the S3).
- Symbol clash: the WiFi blob exports `scan_cancel` (and friends), so the scan service's API is prefixed `scan_service_`.
- After renaming or removing a source file, PlatformIO may still build the old one from its cached CMake configuration ("Source ... not found"): delete `.pio/build/<env>/CMakeCache.txt`.
- Sockets: `CONFIG_LWIP_MAX_SOCKETS=28` covers IPP (8 connections + 2 listeners), mDNS, SNTP, the debug server (3 + listener + control), the log stream (listener + client) and 4 event listeners, with a little room.
- The ESP-IDF WiFi driver logs the SSID at info level. Its log level is set to warn so the network name doesn't end up in logs.
- The app partitions start at `0x20000` (OTA layout); the bootloader with rollback is 22.6 KB (limit 32 KB before the partition table at 0x8000).
- A serial port can only be opened by one program: a log reader from another session blocked a USB flash ("device reports readiness to read but returned no data").
- Shell (zsh) traps when scripting: unmatched globs abort the command (`setopt null_glob`), there is no `timeout`, `log` is a builtin, `$VAR` holding a command with arguments is not split, and macOS `sed` has no `\b` (use perl).

## Investigated and parked

- AirDrop from the board (ESP32Drop, https://github.com/s-iwaki-d/ESP32Drop, 0BSD): a working AWDL + AirDrop implementation for ESP32-S3 with PSRAM, mostly ESP-IDF code (Arduino only in the BLE part). It can list nearby AWDL peers with an average RSSI and leaves the choice to the caller (its example takes the strongest above -30 dBm, "phone in hand"; -43 across the room). Against it here: AWDL cannot share the radio with the WiFi station (and the router is on another channel than AWDL (6)), so every send takes the board off the network for 30-60 s; BLE wake-up needs about 26 KB of internal RAM and TLS two 16.6 KB contiguous internal blocks; only files under 128 KiB are confirmed to reach an iPhone (our 150 dpi scan is about 390 KB); receivers must be in "Everyone" mode and see a preview, and the receiver's name is not decoded yet. The user chose the web page for the iPhone instead.

## Limitations and ideas

- Printing: plain paper only (no photo media, no borderless). A4/Letter only. No copies (clients repeat the pages), no duplex, no JPEG over IPP (the web UI renders pictures itself; PDF over IPP is rendered on the device, with the limits listed above), no gzip, no IPPS, no authentication, IPv4 only. Wi-Fi provisioning saves credentials to NVS; legacy build-time defaults are optional. The colour tuning (dot gain 0.25 CMY / 0.15 K, full black generation) has not been checked on paper yet.
- Scanning: colour JPEG only, platen only, one page per eSCL job. Paper comes out light grey (gamma 2.2, no white point correction): stretching the levels so paper maps to white would make documents cleaner.
- Web UI: printing a photo at 600 dpi sends about 10 MB per page, and a page only starts printing once all pages are rendered (one request). Deskew, multi-page PDF scans and "scan to Process" are not there; pdf.js gets no CMaps or wasm decoders (rare CJK fonts without embedding and JPEG 2000 images will not render).
- Ideas: white point correction; PDF output for eSCL (a JPEG wrapped in a one-page PDF); IPv6 (faster `.local` resolution on macOS; AirSane notes macOS can need it); the scanner's own JPEG mode (less USB traffic, untried on the flatbed); reading the scanner's interrupt endpoint for the printer's buttons; finishing the iPhone web flow; buffering converted pages in PSRAM so print clients can disconnect early; an SD card for large spools (pinout in `docs/sd_card_pinout.png`).
