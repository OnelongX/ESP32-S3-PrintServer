# Canon LBP3000 offline print verification

## 2026-12-29 verification after the CAPT port

The workbench USB queue and the IPP retry after simulated failures produced identical two-page streams of 44,016 bytes (CRC32 `51081dc4`). Independent decoding with captdriver `175f8ff4464591feb67728c7752ac752c7b48d43` matched every pixel. The current A4 fixture uses 592 bytes per row, 6,776 rows, margins of 96 dots left and 120 dots top, 128-line bands and a separate empty LAST band.

| Synthetic 600 dpi page | Decoded raster SHA-256 |
| --- | --- |
| 1 | `d39db14fd28c7c21ff612253cb56e8171d3bd4008b2e1bd52e518b417f09608e` |
| 2 | `8ad190298519cd25e7bffc1d20a5c98da68490ce5556ca2349d7f63d04cc066e` |

The 300 dpi fit job completed. Short XSTATUS replies triggered acknowledgements for data packets. A missing IDENT response stopped after 4 bytes, a short job ID after 28 bytes and a reservation rejection after one retry and 88 bytes.

### RAW 9100 follow-up after the 0.5.13 release

The released 0.5.13 left the IDENT reply pending. The subsequent source change forwards supported CAPT exchanges on recognized Canon devices with a printer-class protocol 2 bulk IN endpoint. The stream must begin with a four-byte query (`A1A0`, `A1A1`, `E0A0`, `A0A8` or `A0A1`). The relay follows declared frame boundaries, skips raster payloads and falls back to one-way forwarding on unknown commands. It waits for data acknowledgements only after a short extended status. Each response is limited to 512 bytes, with a 15-second USB read budget and a short disambiguation read for packed-decimal IDENT lengths.

In QEMU the TCP client received a 14-byte IDENT before closing its write side. Two queries sent together returned the 6-byte basic and 42-byte extended replies in order. A synchronous client replayed the two-page synthetic CAPT stream and checked the job ID, both FIRE replies and JOB_END. No replies remained pending. The next IPP job retained the same CRC. The simulated backend exercises the firmware TCP session and bypasses physical USB. Windows port monitor behavior, Canon driver interoperability, hardware timing and paper output remain unverified.

Use the build command below with a fresh profile-specific sdkconfig, then run the decoder command in the independent decode section. The Windows test used Espressif QEMU 9.2.2 with 8 MiB quad PSRAM. Hardware continues to use octal PSRAM.

## Historical results from 2026-12-07

The observations below describe the earlier driver. The reproduction commands have been updated for the current profile.

### Original scope

The changes in this report are still offline-only. The USB/IP production path was hardened locally, but no board was flashed and no Windows guest or physical LBP3000 was used.

## What was verified

- The injected USB identity `04a9:266a` selects `canon-capt-lbp3000`. This is registry matching, not physical enumeration. QEMU has no USB OTG controller. Its bounded synthetic peer handles command framing, split replies, `E0A6`, and page progress with a nonzero initial counter; it does not decode the raster or simulate USB transactions.
- Posting a synthetic two-page 600 dpi gray URF job to the workbench's HTTP `/ipp/queues/1` path completes two pages, including two `FIRE`s and an acknowledged job end. It produces 45,032 CAPT bytes with CRC32 `1132cb3a`. A subsequent network IPP job on `/ipp/print` produces the same bytes/CRC. This exercises the firmware's raster/IPP route, not browser PDF rendering or printer hardware.
- Sending 300 dpi to this 600-dpi-only profile aborts before CAPT output. Current workbench queue capability selection already disables 300 dpi for the profile; this test exercises clients that bypass that selection.
- Removing the first `A1A1` (IDENT) reply gives `aborted`, `driver-error`, zero pages and four output bytes. Returning a short `A0A8` (XSTATUS) reply aborts before `FIRE` as `backend-finalize-error`. Use terminal state and output count; HTTP 200 or backend-close `ok` alone does not prove a page printed.
- RAW 9100 does not invoke the CAPT encoder. An IDENT probe reaches the synthetic peer; the peer has 14 bytes pending, the RAW session does zero reads, and the TCP client gets no reply. The RAW session can still log success on client EOF, meaning the forward stream was delivered to the backend, not that any page was printed. This demonstrates a limitation for bidirectional CAPT exchanges, not the response of a particular Windows driver or port monitor.
- CAPT host regression: 1,940 checks, zero failures under UBSan in the current focused fixture. RAW host: seven cases passed. CAPT evidence ledger: six tests passed. The regular ESP32-S3 build, USB/IP-enabled ESP32-S3 build, and non-CAPT QEMU bridge smoke also pass. If a USB/IP import fails before export, the bridge now releases its claims without power-cycling the root port when rollback succeeds. If a release fails, the existing teardown still runs. The guest hub `PORT_RESET` rejection and RAW behavior are unchanged.

## External protocol cross-check

Reference: `agalakhov/captdriver` commit `175f8ff4464591feb67728c7752ac752c7b48d43`, notably `SPECS`, `src/prn_lbp2900.c`, and `src/hiscoa-compress.c`. The reverse-engineered implementation documents a bidirectional exchange and uses the LBP3000-specific `E0A6` setup with a two-zero-byte payload, as OnePrint does. Its LBP3000 profile is experimental. It also waits after IDENT and uses different transport pacing; the synthetic peer cannot establish whether those differences matter. This is not a Canon specification or original Windows driver test.

The optional comparison supplies the same five raster patterns at both A4 and Letter strides, with 1-70 rows, to the two Hi-SCoA encoders. 673 of 700 bands are identical. For 27 the reference adds one four-byte padding word after an already aligned end marker; the rest is byte-identical. The test does not establish whether that padding difference matters on a physical LBP3000. There is no full vendor-job reference capture or physical USB validation. No external code is included in the firmware.

## Reproduce

Create a dedicated QEMU configuration from the three defaults files.

```sh
idf.py -B build-qemu-lbp3000 -D "SDKCONFIG=$PWD/build-qemu-lbp3000/sdkconfig.capt-quad" -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.qemu;sdkconfig.defaults.qemu.lbp3000' -D IDF_TARGET=esp32s3 -D COMPONENTS=src -D PRINTSERVER_QEMU_SELFTEST=ON -D PRINTSERVER_QEMU_LBP3000=ON build
python tools/qemu_bridge_smoke.py "$QEMU_EXE" --build build-qemu-lbp3000 --lbp3000
```

After checking out the pinned reference separately under the ignored `build/` directory, run the optional host comparison (on Windows the equivalent was `zig cc -target x86_64-windows-gnu`):

```sh
cc -O2 -fsanitize=undefined -fno-sanitize-recover=all -Icomponents/airprint/include \
  -Ibuild/capt-upstream/src host/capt_reference_compare.c \
  build/capt-upstream/src/hiscoa-compress.c build/capt-upstream/src/hiscoa-common.c \
  components/airprint/printer_driver.c -o build/capt-reference
build/capt-reference
```

## Independent decode of the complete workbench raster

The LBP3000 QEMU smoke now arms a one-shot serial capture for each of the two successful synthetic jobs (web USB queue and IPP retry). A 128-byte staging buffer avoids retaining a full job in the constrained emulator heap. The host reconstructs the stream and checks its length and CRC, then compares the retry byte for byte. This capture is compiled only in the LBP3000 self-test profile, not production firmware. It is not a physical USB capture.

The optional host adapter, linked **only for the test** against `tests/hiscoa-decompress.c` from the pinned captdriver checkout above, decodes the `C0A0` payloads for each page. These payloads are joined across CAPT packets before decoding. It checks band ends, exact output rows, and lack of leftover data. Both 600 dpi A4 pages had the expected CAPT raster geometry: 592 bytes per row by 6,780 rows after margins. Each decoded page matched all 4,013,760 expected raster bytes, including exactly 44,800 black pixels in a rectangle at a different location on the two pages. Neither page was blank, blackened, or a repeat in this fixture.

| Page | Decoded raster SHA-256 |
| --- | --- |
| 1 | `fe398265a7a7b470549fa0e064e1f40d51716e0eb2c445a0ea270fb8e6c6b5a8` |
| 2 | `894fd7aff9b28b32ab1438369a6ab68e2460c5efc84315dd0f78c599af49c661` |

```sh
cc -O2 -fno-strict-aliasing -fsanitize=undefined -fno-sanitize-recover=all \
  -Ibuild/capt-upstream/tests host/lbp3000_raster_decode.c \
  build/capt-upstream/tests/hiscoa-decompress.c build/capt-upstream/src/hiscoa-common.c \
  -o build/lbp3000-raster-decode
python tools/qemu_bridge_smoke.py "$QEMU_EXE" --build build-qemu-lbp3000 --lbp3000 \
  --lbp3000-output build/qemu-lbp3000.prn --lbp3000-decoder build/lbp3000-raster-decode
python tools/test_lbp3000_raster_verify.py
```

This narrows the diagnosis: the tested web raster path does not produce corrupt content for this two-page fixture. It does not establish browser PDF conversion, proprietary driver interoperability, real USB timing, reply-length encoding, or paper output. No production driver change was made on the strength of this result.

## Control sequence and reply framing follow-up

- `verify_controls()` checks the cold-start serial capture against the LBP3000 milestones in the pinned reference: IDENT, job start and model-specific `E0A6` setup (two zero bytes), cold-engine initialization, page parameters/raster/end, and job-setup flags `1,2,6,2,6,4`. The two `FIRE` page numbers are 8 and 9, and setup/end reuse the synthetic printer-assigned job ID `0x1234`. Altering the page index, job ID, or removing a required step fails the checker. Status polls are excluded from this comparison. It does not validate physical timing, the reference's one-second IDENT delay, or USB OUT framing/pacing.
- Native synthetic `A0A8` replies of 88 total bytes pass with binary header length `0x58` or packed BCD `0x88`, both intact and split `6+64+18`. That is not a full solution to lengths that collide with an intermediate read size: for example a binary 88-byte packet whose read stops first at 58 bytes also matches the BCD candidate. Without observed USB transfer boundaries/model evidence the production length heuristic is unchanged.
- Fixed a separate, reproducible job-start issue: a 6-byte `A2A0` reply is frame-valid but has only two payload bytes and no job ID. The previous shared CAPT code continued with the dry-run ID `1`; it now logs `A2A0 reply missing job ID` on ESP32 and aborts before setup or raster output. The failing old-code fixture fails two new checks; the fixed QEMU test aborts after 24 OUT bytes with zero pages and no `FIRE`. Valid web/IPP output is still 45,032 bytes, CRC `1132cb3a`, and both raster hashes are unchanged. RAW forwarding was not changed.
- A separate complete eight-byte `A2A0` reply can report rejection even when bytes 3-4 of its payload carry an ID. [The LBP3000 reporter's notes](https://github.com/mounaiban/captdriver/discussions/52) label the first payload byte as an error flag; [the matching reverse-engineered driver](https://github.com/ValdikSS/captdriver/blob/892f320c019974a5b737e000fcc2c8582264a131/src/prn_lbp2900.c) checks bit `0x80`. OnePrint now checks that bit on LBP3000 before accepting the ID. No automatic offline, clear or retry commands were added. With the synthetic reply `a0 a2 08 00 80 00 34 12`, the previous code failed both new host checks. The corrected QEMU job logs `A2A0 reservation rejected (status 0x80)`, aborts after 24 OUT bytes, reports zero pages and sends no setup, raster, `FIRE` or job end. The next valid IPP job is byte-identical to the original. This does not establish that the user's physical job hit a reservation rejection.
- The same fork uses buffer-level pacing and can fire a page before its entire raster has been sent. OnePrint currently sends the page before firing it; the small synthetic page here does not validate large-page FIFO pacing. No change without more transport evidence.
- Focused native UBSan regressions: 1,940 checks, zero failures in both normal and NDEBUG builds (host-only no-op poll sleep to avoid Windows timer granularity; no timing claims). The normal S3 build and both LBP3000 and regular (PIXMA) QEMU bridge tests pass via ESP-IDF. The full shell suites stop at missing GNU make and PlatformIO on this Windows machine.

## Windows vendor package and virtual USB (no physical printer)

[Canon package 0100274001](https://asia.canon/en/support/0100274001), last updated February 14, 2017, is the **x64** CAPT R1.50 V3.30 download. Its listed OSes include Windows 10 x64, not Windows 11 (this does not prove it cannot run on Windows 11). Downloaded to ignored `build/lbp3000-audit/` and unpacked with `tar -xf`, without running its extractor or `Setup.exe`. The EXE SHA256 is `0510c097146674faf75b741ade6834ff55cbaaa696753a8b16d0e339abb20ed1`. Local Authenticode verification returned `Valid` for the EXE and `Setup.exe` (Canon Inc.) and `x64/Driver/cnab3std.cat` (Microsoft Windows Hardware Compatibility Publisher). Signature verification is not driver installation or a Windows 11 compatibility test. No vendor payload is included in source control.

- `x64/Driver/CNAB3STD.INF`: driver `3.30.0.0` (October 31, 2012), name `Canon LBP3000`, target `USBPRINT\CanonLBP3000172A`. `LanguageMonitor` references `CNAB3 Monitor,CNAB3LMD.DLL`; this is a print **language monitor**, not evidence for a CAPT-native TCP port monitor. `x64/MISC/INSDRV.INI` declares `PDL=CAPT`, `USB=1`, and lists LBP3000 under USB printers.
- [Microsoft USB printer enumeration](https://learn.microsoft.com/en-us/windows-hardware/drivers/print/printer-connected-to-a-usb-port): a Printer Class interface lets Windows load `usbprint.sys`, which reads the IEEE 1284 Device ID to derive a `USBPRINT\…` ID. A correct VID/PID by itself does not establish the INF match. The probe's interface, endpoints and IEEE 1284 string are synthetic candidates; whether they yield `USBPRINT\CanonLBP3000172A` has not been observed.
- [Microsoft Standard TCP/IP Port Monitor](https://learn.microsoft.com/en-us/troubleshoot/windows-server/printing/standard-port-monitor-for-tcpip) is a separate route from USB PnP; its default RAW destination port is 9100. Selecting the Canon driver does not give OnePrint's forward-only RAW service a USB return path. Exactly what the Canon monitor emits or expects on that queue remains unmeasured.

`tools/lbp3000_usbip_probe.py` serves a **loopback-only**, time-limited virtual Printer Class device over USB/IP. It responds to list/import, device/config/string descriptors, Printer Class ID/status/reset and read-only CAPT startup queries. `A1A0` returns the candidate IEEE 1284 ID. [The pinned CC0 studycapt database](https://github.com/mounaiban/studycapt/blob/422fa8423c3595e5f67f600387eece03497a0494/docs/a1a1.py) includes two contributed 56-byte LBP3000 `A1A1` replies that differ in two bytes; the probe returns ValdikSS's entry in a synthetic 6+50 split. Basic (`E0A0`, 12 bytes), extended (`A0A8`, 56 bytes) and input (`A0A1`, 22 bytes) statuses model a synthetic idle printer based on the reporter's packet shapes, not additional physical USB captures. The firmware QEMU peer is separate and still uses a synthetic 14-byte IDENT.

The probe logs setup fields, URB lengths, and CAPT opcodes. It does not write job payloads to disk. It stalls the first job-start, job-reservation, raster or other unsupported command, fails pending reads and closes the connection rather than acknowledging a job. It is not the firmware's USB/IP implementation. The [USB/IP kernel wire documentation](https://docs.kernel.org/usb/usbip_protocol.html) and [USB Printer Class 1.1](https://www.usb.org/sites/default/files/usbprint11a021811.pdf) describe framing and class requests. Six synthetic TCP tests pass, covering list/import, descriptors/Device ID, split CAPT I/O (including IN before OUT), polling, reservation stop, pending-read cancellation, both reset forms, and reattach. This is not Windows enumeration or a CAPT driver runtime trace.

```powershell
python tools/test_lbp3000_usbip_probe.py -v
python tools/lbp3000_usbip_probe.py --seconds 180 --verbose
```

The [usbip-win2 v.0.9.8.1 port-reset sender](https://github.com/vadimgrn/usbip-win2/blob/55e1fa7f0c2157017b02dc1f3236e98169a535e4/drivers/ude/device_ioctl.cpp#L609) forwards hub-class `SET_FEATURE(PORT_RESET)` to endpoint zero, distinct from Printer Class `SOFT_RESET`. [Linux USB/IP v6.12](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/usbip/stub_rx.c#L46) recognizes the same request. The loopback probe accepts just that request with a nonzero guest port, clears queued CAPT data, and cancels pending reads while preserving the synthetic configuration. A wire regression reproduces the old stall, verifies IDENT works after reset, and verifies a different hub feature still stalls. Production ESP32 USB/IP does **not** pretend to perform this reset: it returns `EOPNOTSUPP`, because the bundled USB Host public API has no in-session device reset; cycling root-port power detaches downstream devices and invalidates the imported handle. The native session test checks that rejection leaves a pending bulk transfer untouched and that Printer Class `SOFT_RESET` and `CLEAR_FEATURE(ENDPOINT_HALT)` remain distinct. It also checks second-interface claim failure, cancellation before export, successful retry, and teardown after rollback failure. It does not establish that the Canon driver actually issues a reset. No physical reset, firmware deployment or board test.

For the next offline runtime check, use a disposable x64 Windows test system (run the Python probe **inside** that system, not on the LAN). Install the Canon driver and an approved signed [USB/IP client](https://github.com/vadimgrn/usbip-win2) there without weakening security settings. The client package reviewed locally was v.0.9.8.1 x64; its installer signature verified, but neither its virtual-controller installation nor its kernel catalog was exercised. Current Win11 shell is not elevated, has no matching Canon or USB/IP driver, and no ready test VM was found; there was no system-driver installation in this phase.

```powershell
usbip.exe list -r 127.0.0.1
usbip.exe attach -r 127.0.0.1 -b 1-1
Get-PnpDevice -PresentOnly | Where-Object InstanceId -Match 'VID_04A9&PID_266A|^USBPRINT\\CANON'
Get-Printer | Where-Object DriverName -Match 'LBP3000' | Select-Object Name, DriverName, PortName
```

Record the actual hardware ID (via the PnP HardwareIds property), whether `usbprint.sys` and the dedicated Canon queue bind, and which request first differs from the probe. If enumeration and binding succeed, use a synthetic one-page test and check whether the driver opens bulk endpoints and reaches CAPT; an unsupported command here measures what to model next, not a real print failure. Detach with `usbip.exe detach -p <port>` and stop the probe. Separately test a standard RAW queue against an instrumented loopback receiver in that same isolated system before inferring Canon's specific 9100 runtime behavior. No physical printer is needed for either virtual test. Physical USB timing and paper output remain unverified. No host driver was installed and no firmware was deployed to a board.
## Win11 RAW 9100 observation without a physical printer

The [AXIS 1650 manual](https://www.axis.com/dam/public/ac/5d/23/axis-1650--users-manual-en-US-33944.pdf) recommends the separate AXIS CAPT Print Monitor on p. 16; the Standard TCP/IP setup in pp. 23-25 specifies an LPR queue. The specifications on p. 66 list Raw TCP and CAPT over TCP/IP separately. This does not prove or disprove LBP3000 compatibility with the Win11 standard RAW port. Do not install the legacy AXIS monitor merely to test that port.

Run this **inside a disposable x64 Win11 guest**, using a fresh test queue. Do not change installed drivers, ports or security settings on the host. There is no configured guest on the current machine; the steps below are a procedure, not a vendor-driver result.

1. Complete the virtual USB binding check above and record the actual `USBPRINT` ID, driver/port, and first bulk command. Close the virtual status monitor and detach the emulated printer before testing RAW so it cannot satisfy the network queue's requests.
2. In another guest terminal start the receiver: `python tools/lbp3000_raw_probe.py --seconds 180 --idle 30 --mode observe`. It only listens on `127.0.0.1`, defaults to TCP 9100, and neither writes packet/document bodies to disk nor acknowledges printing. The JSON lines record connection count, first-byte timing, total byte count, close reason and up to eight recognized packet headers at the beginning of each stream. No reply is sent in this baseline.
3. In guest Print Management create a new Standard TCP/IP Port, `127.0.0.1`, **Custom / RAW / 9100**, with **SNMP Status Enabled unchecked**; don't let the wizard select LPR/WSD or an existing USB port. First use a separate control queue with an already installed, non-CAPT driver on that same port and submit a harmless synthetic test page. Verify the receiver sees bytes after the control submission. If it doesn't, fix the port or spooler setup first. Record the actual driver, port settings and queue status, not just the wizard result.
4. Use the already installed signed `Canon LBP3000` driver for a second test queue on that port. Submit the same small synthetic page. Keep the driver's bidirectional support setting fixed and record it. Record the per-connection output, the print-job state and any driver/status-monitor messages. Stop the probe and cancel the test job before re-running so a retry is not mistaken for a new submission.
5. Only if `observe` repeatedly stops after a lone `A1A1`, repeat with `--mode ident`, same queue and settings. This sends one 56-byte reference response over TCP only when the initial received stream is exactly the four-byte IDENT query. It does not simulate USB packet boundaries, deliver status replies, or confirm job acceptance. Repeat the A/B from clean jobs; bytes read after the reply could already have been queued, so timing alone is not proof of dependence. Remove the two temporary queues and port when finished or restore the guest snapshot.

| Receiver outcome | What to investigate |
| --- | --- |
| Control succeeds, Canon never connects | Canon queue/port binding, driver rendering or status checks before TCP; a missing return path cannot explain the absence of a connection by itself. |
| Canon connects but sends zero bytes | Check the Canon queue and repeat with an idle window long enough to observe whether it sends anything. Do not label it a CAPT exchange yet. |
| Lone `A1A1` with no progress in `observe`, but repeatable new commands in `ident` | Evidence that a return path matters for this specific queue. Still not proof that a generic USB-to-9100 relay will satisfy the remaining exchange. |
| Job data arrives unsolicited, or the prefix is unrecognized | Inspect the named driver and queue format before changing firmware. A non-matching prefix means only that this limited classifier did not recognize it; it is not proof of non-CAPT. |

Six local tests exercise a synthetic client waiting after IDENT, a synthetic response-dependent client, no-data, opaque and fragmented traffic, byte limits, and the listener deadline. They validate the observation harness, not the Windows spooler, Canon's driver or a real printer. No change to RAW 9100 firmware in this phase.
