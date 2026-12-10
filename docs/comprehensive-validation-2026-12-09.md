# OnePrint 0.3.67 comprehensive validation

Date: 2026-12-09 (Asia/Shanghai). Hardware: ESP32-S3-N16R8 at 192.168.3.151,
Brother MFC-7470D on native USB, Windows PC on the same LAN, production
`oneprint.cloud` server.

This is a real-device and server-integration review. It does **not** include a
physical HP 1018/1020 engine test, a physical cold-boot `.dl` delivery, or a
Windows `usbip-win2`/AirUSB-app print.

## Versions

```text
Device: 0.3.105-proxy / ota_1 / valid
Stable API: 0.3.105-proxy

Windows test page, 2026-12-10: the native OnePrint WSD/IPP queue completed the Windows built-in test page (1 page, 537,528 bytes, 7,015 raster lines, `raster_result=1`, `bytes_out=523,688`, printer idle). The manually created USB/IP virtual-port queues produced `Error, Printing, Retained` for the same GUI/EMF page; use native IPP for full Windows pages.
Package: bacdde8c...espota, 2,216,172 bytes
Server device row: op-7a98fcaa83a459d33165f0ce, seen at 1796831050004
```

## Real-device tests

| Test | Result |
| --- | --- |
| IPP/2.0 Get + Validate + URF Print-Job | `successful-ok`, job-state completed |
| IPP URF page progress | 500/500 lines, 27,154 bytes output |
| Windows Microsoft IPP Class Driver PWG test page | completed, 7015/7015 lines, 558,051 bytes |
| USB/IP DEVLIST/IMPORT/control URB | PASS, busid 1-1, 04f9:0271 |
| USB/IP local handback | PASS, USB/IP ready, Brother connected |
| Cloud registration/telemetry | approved, `cloudLink=ok`, `online=true` |
| Server stable/package | 0.3.67, HEAD 200, exact size |

The Windows PWG job exercises the same IPP 2.0 response and PSRAM raster
fallback path used by the old OnePrint queue. The URF job exercises the same
path AirPrint uses.

## GDI / ZjStream simulation

Using the reviewed fixtures in ignored `build/hp1020-audit/`:

```text
one-a4.prn vs foo-a4.prn         2 pages, pixel differences 0
one-letter.prn vs foo-letter.prn 2 pages, pixel differences 0
qemu-hp1020.prn vs qemu-1020-foo2zjs.prn
                                 2 pages, pixel differences 0
```

Metadata differences that remain:

```text
OnePrint raster_x: 4992/5120, options 0x48, PJL prefix 115 bytes
foo2zjs raster_x:  4961/5100, options 0x5c, PJL prefix 268 bytes
```

The independent `jbgtopbm` decoder returns identical bitmaps despite those
differences. Physical HP acceptance is still unproven.

Prebuilt host checks:

```text
fw-host-hp1020.exe   1680 checks, 0 failures
bjl-host-hp1020.exe  selftest: OK (0 failures)
match 03f0:4117      hp-zjstream
match 03f0:2b17      hp-zjstream
raw9100.exe          7 cases passed
```

QEMU fixture history:

```text
PASS image/urf: two 600 dpi pages, 974 bytes ZjStream
PASS image/pwg-raster: two 600 dpi pages, 974 bytes ZjStream
PASS page 1/2: independent JBIG decode, zero differences
PASS truncated URF: aborted, read-error
PASS RAW 9100: byte count and CRC unchanged
```

## Software regression

```text
21 focused Python tests: OK
GDI harness: 7 tests OK
USB/IP harness: 14 tests OK (mDNS, repeat, PJL timeout, endpoint selection)
zjstream_inspect: 4 tests OK
OnePrint discovery: 5 tests OK
```

New tools:

- `tools/gdi_zjstream_harness.py`
- `tools/test_gdi_zjstream_harness.py`
- `tools/usbip_airusb_harness.py`
- `tools/test_usbip_airusb_harness.py`
- `docs/gdi-zjstream-harness.md`
- `docs/usbip-airusb-harness.md`

## Server-hosted HP `.dl`

The server already has the private device-authorized path
`/api/v1/device/firmware/v1/c14fdf0a....dl` and the reviewed 126,151-byte HP
1020 file with SHA-256 `c14fdf0a...`. The device enrollment ID
`e3086a0b...` was added to `/srv/oneprint-device-api/devices.json` as
`hp1020-live` for model `03f0-2b17`, and the workbench auto-download setting was
enabled:

```text
download_enabled: true
download_state: idle
stored: false
connected_pid: 0x0271 (Brother, not HP)
```

No download started because the connected USB device is the Brother MFC-7470D,
not an HP 1020. When an HP 1020 is attached and reports the HP cold-boot ID,
the device can fetch the private artifact over HTTPS and store it without a
manual `.dl` upload. The server route requires the raw device token and the
model allowlist; the registry stores only its SHA-256 enrollment hash.

## Server integration

The control database contains the enrolled device and reports 0.3.69. The
stable release API serves 0.3.67 and the public package HEAD is 200.

Known state:

- two historical failed OTA tasks (0.3.49 and 0.3.51); no active task;
- no CUPS jobs; CUPS fallback has not been exercised;
- the running control container is `oneprint-control:cloud-ota-0350`
  (0.3.50-era image), not a 0.3.67 control image;
- the CUPS worker is `oneprint-cups:canon` and is up;
- cloud polling is online; a query made during a poll can transiently report
  `waiting`/`unreachable` and then return to `ok`.

## What is still not proven

1. Physical HP 1020/1018 printing and cold-boot `.dl` delivery. The approved
   `sihp1020.dl` is downloaded and hash-checked (126,151 bytes,
   `C14FDF0A...`), but the HP printer has not been attached.
2. Actual Windows GDI driver output. `foo2zjs` is the independent ZjStream
   reference, not a capture from the user's Windows GDI driver.
3. Windows `usbip-win2` or AirUSB-app attach and vendor-driver print/scan.
   The protocol/control path is verified; the client driver is not.
4. CUPS cloud conversion and a physical CUPS job.
5. Physical HP acceptance of the `raster_x` padding and JBIG options
   differences.

## Next acceptance step

Attach the HP LaserJet 1020, upload `sihp1020.dl`, and print one page through
RAW 9100 with the Windows GDI driver. If that fails, capture the `.prn` and run:

```sh
python tools/gdi_zjstream_harness.py capture.prn \
    --reference build/hp1020-audit/foo-a4.prn \
    --jbgtopbm build/hp1020-audit/jbgtopbm.exe
```

Then adjust only the field that differs, rather than changing the whole
encoder.









