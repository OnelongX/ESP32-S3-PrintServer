# HP cold-boot safety candidate: validation record

Date: 2026-12-05 (Asia/Shanghai). Branch: `fix/hp-coldboot-safety`, based on `main` at `7d52a9d`. This record covers the uncommitted candidate, not a released build.

Later opt-in online acquisition is recorded separately in [HP online validation](hp-online-validation.md). The counts and QEMU outcomes below remain the earlier safety-only history.

## Verdict and scope

The bounded HP firmware admission/storage/USB-lifecycle changes pass their focused software regressions, web checks and both firmware builds. **The general native integration suite and the QEMU regression are NOT accepted.** Their failures are recorded below rather than waived by the focused results. There is no physical HP, CAPT, AirPrint or customer OTA acceptance in this work.

Only the two exact 1018/1020 payload profiles in `hp-coldboot-safety.md` are admitted. They are not two newly hardware-qualified printers. Hash pinning does not establish vendor authenticity or redistribution permission. P1007/P1008 remain blocked. PPDs remain offline reference inputs, not runtime drivers or an expanded supported-printer count.

## Isolation and reproducibility

- Actual `.env` and `src/local_config.h` were not read. Firmware builds used `.pio/hp-coldboot-src`, populated from tracked sources plus this change's new sources, with secrets excluded and synthetic defaults derived from `.env.example`.
- Native runs used the existing Linux Docker diagnostic container `esp32-print-diagnostic`; no device, serial port or host workspace was mounted into it. Source copies were `/tmp/hp-fw` (focused harness) and `/tmp/hp-native` (integration).
- The native harness compiles the real `src/printer_fw_store.c` with a synthetic HTTP/partition/task/USB platform. Its critical-section macros are no-ops: callback injection tests deterministic interleavings, not arbitrary threaded execution or real FreeRTOS scheduling.
- Firmware uses ESP-IDF mbedTLS; native tests use an OpenSSL SHA-256 adapter. Standard SHA-256 `abc` and CRC32 `123456789` vectors exercise that host adapter. These are not a runtime test of ESP-IDF mbedTLS on a physical S3.
- Synthetic accepted-path tests explicitly substitute a reviewed digest after real hashing. They test policy/storage/USB control flow, not authenticity. Invalid-body checks use actual hashing. Separate optional tests below use the genuine local files without digest substitution.
- General native integration required an ignored Linux fixture adapter at `/tmp/oneprint-validation/bin`: the installed CUPS PDF is not gzipped, and its missing `color.jpg` is replaced with a synthetic JPEG. This is not an exact reproduction of another platform's CUPS samples.
- The isolated Gutenprint build cache was reused after checking that `gp_ref.c` matched. The copied `build_ref.sh` needed an executable permission fix in the container only. No tracked production workaround was added.
- Local evidence under ignored `build/` is not committed. No vendor payload, extracted PPD, archive, binary build output or credentials were added to source or web assets.

## Red-to-green evidence

| Regression | Observed red result | Fixed result |
| --- | --- | --- |
| Missing/wildcard PID and unsafe stored binding | Original harness: 72 checks, 5 failures | Expanded focused harness: 576 checks, 0 failures |
| Web runtime rejection of omitted/invalid PID before fetch | 23 pass, 1 fail | Final web unit suite: 25 pass, 0 fail |
| Disconnect during partition read; failed write/flush cancellation | Expanded harness: 577 checks, 4 failures | 576 checks, 0 failures |
| Localized firmware status/error mapping | 24 pass, 1 fail | 25 pass, 0 fail |
| Busy status must not look empty or disable recovery permanently | Mocked workbench timed out looking for busy notice | Mobile and desktop workbench pass |

The USB race check count decreased by one because the unsafe USB write (which itself contained a check) is correctly no longer reached. The red run's unused-cancel warning is also consistent with cancellation being absent then.

Evidence: `build/hp-fw-native-red.log`, `hp-fw-web-red.log`, `hp-fw-usb-race-red.log`, `hp-fw-usb-race-green.log`, `hp-fw-status-message-red.log`, `hp-fw-status-ui-red.log` and the final web logs below.

## Focused native verification

Strict C11 builds with `-Wall -Wextra -Werror` (OpenSSL deprecation warnings disabled), ASAN/UBSAN and leak detection:

- Normal: **576 checks, 0 failures**.
- `-DNDEBUG`: **576 checks, 0 failures**. Always-on `CHECK` keeps both setup and assertions active.
- Covered: malformed/duplicate/decoded/oversized PID and name; exact model/length/digest; legacy wildcard retained but blocked; upload receive/hash/allocation failure preserves flash; timeout; header-last commit; write/readback failure; pending-worker POST/DELETE overlap; worker creation failure; same-model reconnect and different-model replacement; identity recheck after raw acquisition, partition reads and flush; cancellation on transfer failure; owner cleanup.
- The worker cancels before `usb_printer_job_end` on error, avoiding an end-of-job flush of buffered data. Production USB review confirmed that an active job pins the device, teardown waits for it to finish, and `job_check` rejects a gone/disconnected device. No USB-driver changes were required. Synthetic checks do not independently emulate all those driver guarantees.

Example from the isolated focused source directory:

```sh
cc -std=c11 -Wall -Wextra -Werror -Wno-deprecated-declarations -Ihost \
  -fsanitize=address,undefined -g host/printer_fw_host.c src/printer_fw_policy.c \
  -lcrypto -o host/test
ASAN_OPTIONS=detect_leaks=1 host/test
# Repeat the compile/run with -DNDEBUG and a different output filename.
```

Optional genuine-file tests run the same regressions, then POST the external file into synthetic flash using the real host digest. They verify readback and reject a one-byte mutation without erasing the saved record:

| External local file | Total checks | Failures |
| --- | ---: | ---: |
| Reviewed 1018 image, PID 4117 | 624 | 0 |
| Reviewed 1020 image, PID 2b17 | 623 | 0 |

No USB device is connected in these optional tests and no worker is scheduled by them. Test data remains external to Git. Evidence: `build/hp-fw-reviewed-files.log`.

## Web verification

- `npm.cmd --prefix web test`: **25 pass, 0 fail**.
- `npm.cmd --prefix web run check`: **0 errors, 0 warnings**.
- `npm.cmd --prefix web run build`: pass.
- `web/tests/workbench.mjs`, headless browser, entirely mocked origin: **mobile and desktop pass**. Tests cover explicit model selection, legacy blocked status, rejected upload preserving displayed cache, accepted upload, visible errors, busy status and manual refresh recovery.
- Firmware-file input and print-file input are separately selected in tests. No board or LAN endpoint is contacted by the mocked workbench.

Evidence: `build/hp-fw-web-unit-final.log`, `hp-fw-web-check-final.log`, `hp-fw-web-build-final.log`, `hp-fw-workbench-final.log`.

## Firmware build and symbol verification

Fresh isolated source and generated web assets were synchronized after the final UI edits. Production store/policy and web helper/view were compared byte-for-byte with their isolated copies; all 7 web dist files matched.

| Environment | RAM bytes | Flash bytes | Checked function symbols | Result |
| --- | ---: | ---: | ---: | --- |
| esp32s3 | 75620 | 1926787 | 7330 | build and symbols pass |
| qemu | 55556 | 1439803 | 4832 | build and symbols pass |

`tools/gen_symbols.py check` was run explicitly for each final ELF/image pair. A successful build is not an installed or signed customer OTA package. These builds used synthetic configuration, not customer credentials. Evidence: `build/hp-fw-firmware-final.log`.

## General native integration: FAIL (exit 1)

Command in the isolated container source:

```sh
PATH=/tmp/oneprint-validation/bin:$PATH BROWSER_EXE=/usr/bin/chromium \
  ASAN_OPTIONS=detect_leaks=1 GUTENPRINT=1 AIRPRINT=1 WEB=1 \
  bash tools/run_tests.sh
```

Final run evidence: `build/hp-fw-native-integration-final.log`. Do not substitute counts from an earlier run.

- HP harness **576/0**; CAPT **1924/0**; CAPT evidence ledger **6/6**; web unit tests **25/0**.
- **28 Gutenprint comparisons** match with the already documented extra blank padding. Direct test-page CRCs unchanged: 300 dpi `ff7b1f0b`, 600 dpi `b10887b8`.
- IPP 1.1 **24 pass / 0 fail**, IPP 2.0 **25 / 0**, IPP Everywhere **25 / 1** (missing JPEG capability).
- URF/PWG comparison reports **DIFFER**; not excused as equivalent output.
- Final scanner cleanup diagnostics: three sessions report **0 / 1 / 1 violations** (total **2**), including 3786 and 7307 unread reply bytes. The previous integration run reported 1/1/1; earlier CAPT records have different counts. Those are separate runs.
- Both `host/out/airprint.log` and `airprint-cancel.log` contain a UBSAN null-argument diagnostic at `components/airprint/ipp.c:189:5`. Do not call the full suite sanitizer-clean.
- General browser e2e completes its listed print/scan/files/phone operations, then fails its final **no page errors** assertion. An unfiltered rerun, after clearing generated native job fixtures, reaches the same final assertion with 11 console 404 errors (`build/hp-fw-e2e-raw-final.log`). Direct local probes confirm `/update/status`, `/api/printer-fw` and `/api/settings/printer-queues` return 404. This supports a missing-host-adapter explanation, but the console messages do not individually identify their request URLs. An initial diagnostic rerun without clearing generated jobs stopped earlier on its job-file count assertion; it is not counted as an independent firmware failure. This is not a focused firmware-API acceptance test. The native HTTP host does not implement the ESP printer-firmware storage endpoint.
- The fixture/cache adaptations above and these failures remain explicit limitations; no unrelated production endpoint or print encoder was changed to make the suite green.

## Fresh QEMU regression: FAIL (exit 1)

The ignored adapter `build/hp-fw-qemu-selftest-adapter.sh` was generated from the current `tools/qemu_selftest.sh` for Linux library paths and the fresh prebuilt flash. It runs the print/web/scan subset, **not the emulator OTA/crash portion**. It requires a fresh completed job/IPP result rather than trusting a stale prior CRC. The tracked script was not edited for the adapter.

Flash SHA-256: `98632f14af8d7caef886f255ea649467baf211caef83494efdff115cd48152ef`. Retained emulator output: `/tmp/tmp.fVwGrtCluY` in the container. Copies: `build/hp-fw-qemu-final.log`, `hp-fw-qemu-final-serial.log`, `hp-fw-qemu-final-esp.log`.

- Direct 300/600 dpi test-page CRCs match `ff7b1f0b` / `b10887b8`.
- IPP 300 dpi passes: **623541 bytes**, CRC `4e1055b4`.
- IPP 600 dpi fails: job **14** aborts with **driver-error**, **2040 received bytes**, **0 output bytes**, CRC `00000000`, heap minimum **5140**. Print-Job returns `server-error-internal-error`. The `QEMU_JOB ok=1` transport callback does **not** mean the IPP job completed successfully.
- Web page/assets/ETag/scan redirect and live state/events pass.
- Streamed A4/150 dpi scan is **158071 bytes**, identical to host reference.
- Letter/300 dpi scan fails **out of memory**, produces no JPEG file (reference is 367685 bytes).
- Kept scan larger than the buffer is refused; scanner diagnostics report **0 / 0 / 1** violations, the last with **954 unread reply bytes**.
- IPP Everywhere still reports **25 / 1**.

QEMU has no USB OTG device in this profile, and its HTTP handler does not expose the ESP printer-firmware store. Therefore it cannot validate the HP flash/upload/USB path, even where general web/print checks pass. It also lacks the board's PSRAM behavior. No HP emulator or physical acceptance is claimed.

## Remaining gates / operational boundary

- General native browser/integration and QEMU failures above remain open. No merge/release recommendation based on this run.
- Real HP cold-power-cycle, exact identity, firmware download, reconnect and end-to-end print validation are still required with separately authorized hardware access.
- Vendor provenance/licensing and independent P1007/P1008 evidence remain unresolved.
- Single-slot erase/write remains vulnerable to power loss after admission; the header-last policy is not dual-slot atomic replacement.
- No real print, scan, serial access, flash, OTA, reboot, commit or push occurred. Existing partition layout, PFW1 64-byte header, NVS, internal OTA/auth identity and print encoders were preserved.

## Final source audit

`git diff --check` passed; Git separately warned about the existing CRLF conversion policy for `tools/run_tests.sh`. The changed-path audit found no actual secret configuration, archives, vendor payloads or generated binary paths. The final build copy and all 7 web dist files matched the working source. Production fingerprints:

| File | SHA-256 |
| --- | --- |
| `src/printer_fw_store.c` | `748fc8014a78979e3e980a907d93aa1bc6bd985db8666e0c97513c2ac2a9804e` |
| `src/printer_fw_policy.c` | `1eb9bcbf782210ab1c108ccf321b6c134068e350f4a0fce4794816b6dce5bfb6` |
| `src/printer_fw_policy.h` | `c799685e210e54d3bf3c431543a349deabefc00f8264446d018f3b43c4a726bb` |
| `web/src/lib/target.ts` | `749161495b4a7d12a701947184fa1e5e0ae122e1190d81255d776727b6fd8ae9` |
| `web/src/views/PrinterView.svelte` | `2fdb654439017fae85c1773402acaa7f971a3a2c070b71d85d6323564efec4c4` |
